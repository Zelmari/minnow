#include "service/audio.hpp"

#include "base/limits.hpp"
#include "service/pipewire.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <pipewire/extensions/metadata.h>
#include <spa/param/audio/raw.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/utils/json.h>
#include <span>
#include <string_view>
#include <sys/epoll.h>

namespace minnow {
namespace {

using ItemKind = AudioItem::Kind;

constexpr std::size_t max_items = 512;
constexpr std::size_t max_channels = 64;
// How long a new volume is shown before PipeWire's own answer counts again.
// A device may round it, and answers to earlier changes are still on their way.
constexpr auto settle_time = std::chrono::milliseconds(300);
constexpr auto request_time = std::chrono::seconds(5);
constexpr Loop::Duration shortest_retry = std::chrono::milliseconds(200);
constexpr Loop::Duration longest_retry = std::chrono::seconds(10);

constexpr std::array effective_keys{"default.audio.sink", "default.audio.source"};
constexpr std::array configured_keys{"default.configured.audio.sink",
                                     "default.configured.audio.source"};

// Text from a property, or nothing. Long text is cut between two characters.
std::string text(const spa_dict *properties, const char *key) {
    const char *value = properties ? spa_dict_lookup(properties, key) : nullptr;
    std::string_view result(value ? value : "");
    if (result.size() > limits::name) {
        std::size_t end = limits::name;
        while (end > 0 && (static_cast<unsigned char>(result[end]) & 0xc0) == 0x80) {
            --end;
        }
        result = result.substr(0, end);
    }
    return std::string(result);
}

std::optional<std::uint32_t> number(const spa_dict *properties, const char *key) {
    const char *value = properties ? spa_dict_lookup(properties, key) : nullptr;
    std::uint32_t result = 0;
    if (!value || std::from_chars(value, value + std::strlen(value), result).ec != std::errc{}) {
        return std::nullopt;
    }
    return result;
}

std::optional<ItemKind> kind_of(const spa_dict *properties) {
    const char *value = properties ? spa_dict_lookup(properties, PW_KEY_MEDIA_CLASS) : nullptr;
    const std::string_view name(value ? value : "");
    if (name == "Audio/Sink" || name == "Audio/Sink/Virtual") {
        return ItemKind::output;
    }
    if (name == "Audio/Source" || name == "Audio/Source/Virtual") {
        return ItemKind::input;
    }
    if (name == "Stream/Output/Audio") {
        return ItemKind::playback;
    }
    if (name == "Stream/Input/Audio") {
        // Level meters of other programs listen, too, but record nothing.
        const auto category = text(properties, PW_KEY_MEDIA_CATEGORY);
        return category == "Monitor" || category == "Manager" ? std::nullopt
                                                              : std::optional(ItemKind::recording);
    }
    return std::nullopt;
}

bool is_device(ItemKind kind) {
    return kind == ItemKind::output || kind == ItemKind::input;
}

// The volume of all channels: the loudest one, and the others compared to it.
// The proportions survive a volume of zero, and with them the balance.
struct Volume {
    std::vector<float> channels;
    float level = 0;
    bool muted = false;

    void set(std::span<const float> values) {
        const auto clean = [](float value) {
            return std::isfinite(value) ? std::clamp(value, 0.F, 100.F) : 0.F;
        };
        level = 0;
        for (const float value : values) {
            level = std::max(level, clean(value));
        }
        if (level > 0) {
            channels.assign(values.begin(), values.end());
            for (float &channel : channels) {
                channel = clean(channel) / level;
            }
        } else if (channels.size() != values.size()) {
            channels.assign(values.size(), 1);
        }
    }

    // Returns whether there was a volume in it.
    bool read(const spa_pod *properties) {
        if (!properties || !spa_pod_is_object_type(properties, SPA_TYPE_OBJECT_Props)) {
            return false;
        }
        bool found = false;
        const spa_pod_prop *property = nullptr;
        SPA_POD_OBJECT_FOREACH(reinterpret_cast<const spa_pod_object *>(properties), property) {
            if (property->key == SPA_PROP_mute) {
                spa_pod_get_bool(&property->value, &muted);
            } else if (property->key == SPA_PROP_channelVolumes) {
                std::array<float, max_channels> values;
                const auto count = spa_pod_copy_array(&property->value, SPA_TYPE_Float,
                                                      values.data(), values.size());
                if (count > 0) {
                    set(std::span(values).first(std::min<std::size_t>(count, max_channels)));
                    found = true;
                }
            }
        }
        return found;
    }
};

double to_percent(float level) {
    return std::cbrt(static_cast<double>(level)) * 100;
}

float to_level(double percent) {
    const double part = percent / 100;
    return static_cast<float>(part * part * part);
}

const char *output_icon(std::string_view form, std::string_view port, bool bluetooth) {
    for (const auto shape : {port, form}) {
        if (shape == "speaker" || shape == "internal" || shape == "portable") {
            return "audio-speakers";
        }
        if (shape == "headset" || shape == "hands-free" || shape == "handset") {
            return "audio-headset";
        }
        if (shape == "headphones" || shape == "headphone") {
            return "audio-headphones";
        }
        if (shape == "hdmi" || shape == "tv" || shape == "monitor") {
            return "video-display";
        }
    }
    return bluetooth ? "audio-headphones" : "audio-speakers";
}

const char *input_icon(std::string_view form, std::string_view port) {
    if (form == "webcam") {
        return "camera-web";
    }
    return form == "headset" || port == "headset" ? "audio-headset" : "audio-input-microphone";
}

} // namespace

// Lives from connecting to losing the connection. PipeWire calls into it only
// from ready(), and nothing in there calls into Lua.
struct Audio::Connection {
    // A sound card. It knows the volume of its outputs and inputs, which
    // PipeWire calls routes.
    struct Device {
        struct Route {
            std::int32_t index;
            std::int32_t profile_device;
            std::string description;
            std::string type;
            Volume volume;
        };

        Connection *connection;
        std::uint32_t global;
        bool bluetooth;
        std::string form{};
        std::vector<Route> routes{};
        pw_proxy *proxy = nullptr;
        spa_hook listener{};
        std::uint32_t flags = 0;
    };

    struct Node {
        Connection *connection;
        std::uint32_t global;
        Id id;
        std::optional<std::uint32_t> device;
        std::int32_t profile_device = -1;
        AudioItem item;
        Volume volume{};
        // What was asked for. It is shown for a while instead of what PipeWire says.
        std::optional<float> wanted_level{};
        std::optional<bool> wanted_mute{};
        bool send_level = false;
        bool send_mute = false;
        // An answer from the server that has to arrive before the item counts as
        // known, or before the next change is sent.
        int waiting_for = 0;
        bool waiting = false;
        bool known = false;
        bool shown = false; // it was added to its list
        pw_proxy *proxy = nullptr;
        spa_hook listener{};
        std::uint32_t flags = 0; // of the volume

        void forget_requests() noexcept {
            wanted_level.reset();
            wanted_mute.reset();
            send_level = send_mute = false;
        }
    };

    Connection(Audio &audio, PipeWireLibrary &library)
        : audio(audio), library(library), settle(audio.loop_, [this] { settled(); }) {}

    ~Connection() {
        watch = {};
        for (const auto &node : nodes) {
            unbind(*node);
        }
        for (const auto &device : devices) {
            unbind(*device);
        }
        release(metadata, metadata_listener);
        release(registry, registry_listener);
        if (core) {
            spa_hook_remove(&core_listener);
            library.core_disconnect(core);
        }
        if (context) {
            library.context_destroy(context);
        }
        if (loop) {
            pw_loop_leave(loop);
            library.loop_destroy(loop);
        }
    }

    template <typename Proxy> void release(Proxy *&proxy, spa_hook &listener) {
        if (proxy) {
            spa_hook_remove(&listener);
            library.proxy_destroy(reinterpret_cast<pw_proxy *>(std::exchange(proxy, nullptr)));
        }
    }

    Result<void> open() {
        const auto failed = [](const char *what) {
            return system_failure(std::string("Could not connect to PipeWire: ") + what, errno);
        };
        loop = library.loop_new(nullptr);
        if (!loop) {
            return failed("no event loop");
        }
        pw_loop_enter(loop);
        // Without these modules PipeWire needs less memory. They are for
        // programs that play or record, and for a thread that does so.
        std::array items{
            SPA_DICT_ITEM_INIT("module.rt", "false"),
            SPA_DICT_ITEM_INIT("module.client-node", "false"),
            SPA_DICT_ITEM_INIT("module.client-device", "false"),
            SPA_DICT_ITEM_INIT("module.adapter", "false"),
            SPA_DICT_ITEM_INIT("module.session-manager", "false"),
            SPA_DICT_ITEM_INIT("context.num-data-loops", "0"),
            SPA_DICT_ITEM_INIT("support.dbus", "false"),
            SPA_DICT_ITEM_INIT(PW_KEY_APP_NAME, "Minnow"),
            SPA_DICT_ITEM_INIT(PW_KEY_MEDIA_CATEGORY, "Manager"),
            SPA_DICT_ITEM_INIT(PW_KEY_REMOTE_NAME, audio.socket_.c_str()),
        };
        const spa_dict settings = SPA_DICT_INIT(
            items.data(), static_cast<std::uint32_t>(items.size() - audio.socket_.empty()));
        context = library.context_new(loop, library.properties_new_dict(&settings), 0);
        if (!context) {
            return failed("no context");
        }
        core = library.context_connect(context, nullptr, 0);
        if (!core) {
            return system_failure("Could not connect to PipeWire", errno);
        }
        static const pw_core_events core_events = [] {
            pw_core_events events{};
            events.version = PW_VERSION_CORE_EVENTS;
            events.done = on_done;
            events.error = on_error;
            return events;
        }();
        pw_core_add_listener(core, &core_listener, &core_events, this);
        registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
        if (!registry) {
            return failed("no registry");
        }
        static const pw_registry_events registry_events = [] {
            pw_registry_events events{};
            events.version = PW_VERSION_REGISTRY_EVENTS;
            events.global = on_global;
            events.global_remove = on_global_remove;
            return events;
        }();
        pw_registry_add_listener(registry, &registry_listener, &registry_events, this);
        ready_after = pw_core_sync(core, PW_ID_CORE, 0);
        auto watched = audio.loop_.watch(pw_loop_get_fd(loop), EPOLLIN, [this](auto) { ready(); });
        if (!watched) {
            return std::unexpected(std::move(watched.error()));
        }
        watch = std::move(*watched);
        return {};
    }

    void ready() {
        const int result = pw_loop_iterate(loop, 0);
        if (broken || (result < 0 && result != -EINTR)) {
            audio.lost();
            return;
        }
        follow_up();
    }

    static void on_done(void *data, std::uint32_t id, int sequence) noexcept {
        auto &self = *static_cast<Connection *>(data);
        if (id != PW_ID_CORE) {
            return;
        }
        if (!self.complete && sequence == self.ready_after) {
            // The first answer comes after all objects, the second after what
            // was asked about them.
            if (std::exchange(self.listed, true)) {
                self.complete = true;
            } else {
                self.ready_after = pw_core_sync(self.core, PW_ID_CORE, 0);
            }
        }
        for (const auto &node : self.nodes) {
            if (node->waiting && node->waiting_for == sequence) {
                node->waiting = false;
                node->known = true;
                self.send(*node);
                self.refresh(*node);
            }
        }
    }

    static void on_error(void *data, std::uint32_t id, int, int result, const char *) noexcept {
        // Other errors are about objects that vanished while we asked about them.
        if (id == PW_ID_CORE && result == -EPIPE) {
            static_cast<Connection *>(data)->broken = true;
        }
    }

    static void on_global(void *data, std::uint32_t id, std::uint32_t, const char *type,
                          std::uint32_t, const spa_dict *properties) noexcept {
        auto &self = *static_cast<Connection *>(data);
        const std::string_view name(type);
        if (name == PW_TYPE_INTERFACE_Node) {
            if (const auto kind = kind_of(properties);
                kind && self.nodes.size() < max_items && !self.find_global(id)) {
                auto &node = *self.nodes.emplace_back(std::make_unique<Node>(Node{
                    .connection = &self,
                    .global = id,
                    .id = ++self.audio.last_id_,
                    .device = number(properties, PW_KEY_DEVICE_ID),
                    .item = {.kind = *kind, .name = text(properties, PW_KEY_NODE_NAME)},
                }));
                self.describe(node, properties);
                self.changed = true;
            }
        } else if (name == PW_TYPE_INTERFACE_Device) {
            const char *media = spa_dict_lookup(properties, PW_KEY_MEDIA_CLASS);
            if (media && std::string_view(media) == "Audio/Device" &&
                self.devices.size() < max_items && !self.find_device(id)) {
                self.devices.push_back(std::make_unique<Device>(
                    Device{.connection = &self,
                           .global = id,
                           .bluetooth = text(properties, PW_KEY_DEVICE_API) == "bluez5"}));
            }
        } else if (name == PW_TYPE_INTERFACE_Metadata && !self.metadata &&
                   text(properties, PW_KEY_METADATA_NAME) == "default") {
            self.metadata_global = id;
            self.metadata = static_cast<pw_metadata *>(
                pw_registry_bind(self.registry, id, type, PW_VERSION_METADATA, 0));
            if (self.metadata) {
                static const pw_metadata_events events{PW_VERSION_METADATA_EVENTS, on_metadata};
                pw_metadata_add_listener(self.metadata, &self.metadata_listener, &events, &self);
            }
        }
    }

    static void on_global_remove(void *data, std::uint32_t id) noexcept {
        auto &self = *static_cast<Connection *>(data);
        if (id == self.metadata_global && self.metadata) {
            self.release(self.metadata, self.metadata_listener);
            self.default_names = {};
            self.changed = true;
        }
        std::erase_if(self.nodes, [&](const auto &node) {
            if (node->global != id) {
                return false;
            }
            self.unbind(*node);
            self.changed = true;
            self.audio.changed(item_field(node->id));
            self.audio.changed(list_fields + static_cast<Field>(node->item.kind));
            return true;
        });
        std::erase_if(self.devices, [&](const auto &device) {
            if (device->global != id) {
                return false;
            }
            self.unbind(*device);
            return true;
        });
    }

    static int on_metadata(void *data, std::uint32_t subject, const char *key, const char *,
                           const char *value) noexcept {
        auto &self = *static_cast<Connection *>(data);
        if (subject != PW_ID_CORE) {
            return 0;
        }
        for (std::size_t i = 0; i < effective_keys.size(); ++i) {
            // No key means that everything was cleared.
            if (key && std::string_view(key) != effective_keys[i]) {
                continue;
            }
            std::array<char, limits::name + 1> name{};
            if (!key || !value ||
                spa_json_str_object_find(value, std::strlen(value), "name", name.data(),
                                         name.size()) <= 0) {
                name[0] = '\0';
            }
            self.default_names[i] = name.data();
            self.changed = true;
        }
        return 0;
    }

    Node *find_global(std::uint32_t global) const {
        const auto found =
            std::ranges::find(nodes, global, [](const auto &n) { return n->global; });
        return found == nodes.end() ? nullptr : found->get();
    }
    Node *find(Id id) const {
        const auto found = std::ranges::find(nodes, id, [](const auto &node) { return node->id; });
        return found == nodes.end() ? nullptr : found->get();
    }
    Device *find_device(std::uint32_t global) const {
        const auto found =
            std::ranges::find(devices, global, [](const auto &device) { return device->global; });
        return found == devices.end() ? nullptr : found->get();
    }

    void bind(Node &node) {
        // The device first, so its answers are here when those for the node come.
        if (auto *device = node.device ? find_device(*node.device) : nullptr;
            device && !device->proxy) {
            device->proxy = static_cast<pw_proxy *>(pw_registry_bind(
                registry, device->global, PW_TYPE_INTERFACE_Device, PW_VERSION_DEVICE, 0));
            if (device->proxy) {
                static const pw_device_events events{PW_VERSION_DEVICE_EVENTS, on_device_info,
                                                     on_device_param};
                auto *proxy = reinterpret_cast<pw_device *>(device->proxy);
                pw_device_add_listener(proxy, &device->listener, &events, device);
            }
        }
        node.proxy = static_cast<pw_proxy *>(
            pw_registry_bind(registry, node.global, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
        if (!node.proxy) {
            return;
        }
        static const pw_node_events events{PW_VERSION_NODE_EVENTS, on_node_info, on_node_param};
        auto *proxy = reinterpret_cast<pw_node *>(node.proxy);
        pw_node_add_listener(proxy, &node.listener, &events, &node);
    }

    // Whether a parameter has a new value. Subscribing to parameters would be
    // simpler, but it says nothing about devices that WirePlumber provides.
    static bool is_new(std::uint32_t parameter, const spa_param_info *all, std::uint32_t count,
                       std::uint32_t &flags) {
        for (const auto &info : std::span(all, count)) {
            if (info.id == parameter) {
                return std::exchange(flags, info.flags) != info.flags &&
                       (info.flags & SPA_PARAM_INFO_READ) != 0;
            }
        }
        return false;
    }

    template <typename Object> void unbind(Object &object) {
        release(object.proxy, object.listener);
    }

    static void on_device_info(void *data, const pw_device_info *info) noexcept {
        auto &device = *static_cast<Device *>(data);
        if (info->change_mask & PW_DEVICE_CHANGE_MASK_PROPS) {
            device.form = text(info->props, PW_KEY_DEVICE_FORM_FACTOR);
            device.bluetooth |= text(info->props, PW_KEY_DEVICE_BUS) == "bluetooth";
            device.connection->refresh(device);
        }
        if ((info->change_mask & PW_DEVICE_CHANGE_MASK_PARAMS) != 0 &&
            is_new(SPA_PARAM_Route, info->params, info->n_params, device.flags)) {
            pw_device_enum_params(reinterpret_cast<pw_device *>(device.proxy), 0, SPA_PARAM_Route,
                                  0, max_items, nullptr);
        }
    }

    static void on_device_param(void *data, int, std::uint32_t id, std::uint32_t, std::uint32_t,
                                const spa_pod *parameter) noexcept {
        auto &device = *static_cast<Device *>(data);
        if (id != SPA_PARAM_Route || !parameter ||
            !spa_pod_is_object_type(parameter, SPA_TYPE_OBJECT_ParamRoute)) {
            return;
        }
        std::int32_t index = -1, profile_device = -1;
        const char *description = nullptr;
        const spa_pod *information = nullptr, *properties = nullptr;
        const spa_pod_prop *property = nullptr;
        SPA_POD_OBJECT_FOREACH(reinterpret_cast<const spa_pod_object *>(parameter), property) {
            switch (property->key) {
            case SPA_PARAM_ROUTE_index:
                spa_pod_get_int(&property->value, &index);
                break;
            case SPA_PARAM_ROUTE_device:
                spa_pod_get_int(&property->value, &profile_device);
                break;
            case SPA_PARAM_ROUTE_description:
                spa_pod_get_string(&property->value, &description);
                break;
            case SPA_PARAM_ROUTE_info:
                information = &property->value;
                break;
            case SPA_PARAM_ROUTE_props:
                properties = &property->value;
                break;
            default:
                break;
            }
        }
        if (index < 0 || profile_device < 0) {
            return;
        }
        auto route =
            std::ranges::find(device.routes, profile_device, &Device::Route::profile_device);
        if (route == device.routes.end()) {
            if (device.routes.size() >= max_items) {
                return;
            }
            device.routes.push_back({.index = index,
                                     .profile_device = profile_device,
                                     .description = {},
                                     .type = {},
                                     .volume = {}});
            route = std::prev(device.routes.end());
        }
        if (route->index != index) {
            // Something else was plugged in, with a volume and balance of its own.
            // What was asked for was meant for the one before.
            route->volume = {};
            for (const auto &node : device.connection->nodes) {
                if (node->device == device.global && node->profile_device == profile_device) {
                    node->forget_requests();
                }
            }
        }
        route->index = index;
        const spa_dict_item item{"description", description};
        const spa_dict dictionary = SPA_DICT_INIT(&item, description ? 1U : 0U);
        route->description = text(&dictionary, "description");
        route->type = port_type(information);
        if (!route->volume.read(properties)) {
            route->volume.channels.clear();
        }
        device.connection->refresh(device);
    }

    // Finds "port.type" in a list of alternating names and values.
    static std::string port_type(const spa_pod *information) {
        if (!information || !spa_pod_is_struct(information)) {
            return {};
        }
        const spa_pod *item = nullptr;
        bool wanted = false;
        SPA_POD_STRUCT_FOREACH(information, item) {
            const char *value = nullptr;
            if (spa_pod_get_string(item, &value) < 0 || !value) {
                continue;
            }
            if (wanted) {
                return std::string(value).substr(0, limits::name);
            }
            wanted = std::string_view(value) == "port.type";
        }
        return {};
    }

    static void on_node_info(void *data, const pw_node_info *info) noexcept {
        auto &node = *static_cast<Node *>(data);
        if (info->change_mask & PW_NODE_CHANGE_MASK_PROPS) {
            const auto profile_device = number(info->props, "card.profile.device");
            node.profile_device = profile_device ? static_cast<std::int32_t>(*profile_device) : -1;
            node.connection->describe(node, info->props);
        }
        if ((info->change_mask & PW_NODE_CHANGE_MASK_PARAMS) != 0 &&
            is_new(SPA_PARAM_Props, info->params, info->n_params, node.flags)) {
            pw_node_enum_params(reinterpret_cast<pw_node *>(node.proxy), 0, SPA_PARAM_Props, 0, 1,
                                nullptr);
        }
        auto &self = *node.connection;
        if (!node.known && !node.waiting) {
            node.waiting = true;
            node.waiting_for = pw_core_sync(self.core, PW_ID_CORE, 0);
        }
        self.refresh(node);
        self.changed = true;
    }

    static void on_node_param(void *data, int, std::uint32_t id, std::uint32_t, std::uint32_t,
                              const spa_pod *parameter) noexcept {
        auto &node = *static_cast<Node *>(data);
        if (id == SPA_PARAM_Props && node.volume.read(parameter)) {
            node.connection->refresh(node);
        }
    }

    // Takes over what the properties say.
    void describe(Node &node, const spa_dict *properties) {
        auto &item = node.item;
        std::string description;
        const auto first = [&](std::initializer_list<const char *> keys) {
            for (const char *key : keys) {
                if (auto value = text(properties, key); !value.empty()) {
                    return value;
                }
            }
            return std::string();
        };
        if (is_device(item.kind)) {
            description = first({PW_KEY_NODE_DESCRIPTION, PW_KEY_NODE_NICK, PW_KEY_NODE_NAME});
        } else {
            description = first({PW_KEY_APP_NAME, PW_KEY_NODE_DESCRIPTION, PW_KEY_NODE_NAME});
            update(node, item.detail, first({PW_KEY_MEDIA_NAME}));
            update(node, item.icon, first({PW_KEY_APP_ICON_NAME, PW_KEY_MEDIA_ICON_NAME}));
            update(node, item.app_id, first({"pipewire.access.portal.app_id", PW_KEY_APP_ID}));
        }
        update(node, item.description, std::move(description));
    }

    template <typename Value> void update(Node &node, Value &old, Value value) {
        if (old != value) {
            old = std::move(value);
            if (node.known) {
                audio.changed(item_field(node.id));
            }
        }
    }

    Device::Route *route_of(const Node &node) const {
        auto *device = node.device ? find_device(*node.device) : nullptr;
        if (!device || node.profile_device < 0) {
            return nullptr;
        }
        const auto route =
            std::ranges::find(device->routes, node.profile_device, &Device::Route::profile_device);
        return route == device->routes.end() ? nullptr : &*route;
    }

    // The volume of a sound card belongs to the card, where WirePlumber saves
    // it. Everything else has its own.
    Volume &volume_of(Node &node) const {
        auto *route = route_of(node);
        return route && !route->volume.channels.empty() ? route->volume : node.volume;
    }

    float level_of(Node &node) const { return node.wanted_level.value_or(volume_of(node).level); }
    bool muted(Node &node) const { return node.wanted_mute.value_or(volume_of(node).muted); }

    void refresh(const Device &device) {
        for (const auto &node : nodes) {
            if (node->device == device.global) {
                refresh(*node);
            }
        }
    }

    // Works out what readers see.
    void refresh(Node &node) {
        if (!node.known) {
            return;
        }
        auto &item = node.item;
        update(node, item.percent, static_cast<int>(std::lround(to_percent(level_of(node)))));
        update(node, item.muted, muted(node));
        if (is_device(item.kind)) {
            const auto *device = node.device ? find_device(*node.device) : nullptr;
            const auto *route = route_of(node);
            const std::string_view form(device ? std::string_view(device->form) : "");
            const std::string_view type(route ? std::string_view(route->type) : "");
            update(node, item.bluetooth, device && device->bluetooth);
            update(node, item.detail, route ? route->description : std::string());
            update(node, item.icon,
                   std::string(item.kind == ItemKind::output
                                   ? output_icon(form, type, item.bluetooth)
                                   : input_icon(form, type)));
        }
    }

    // Decides what to follow after PipeWire told something new.
    void follow_up() {
        if (complete && !announced) {
            announced = true;
            audio.changed(available_field);
        }
        if (listed && std::exchange(changed, false)) {
            for (const auto &node : nodes) {
                const bool needed = is_device(node->item.kind) ||
                                    audio.used(list_fields + static_cast<Field>(node->item.kind)) ||
                                    audio.used(item_field(node->id));
                if (needed && !node->proxy) {
                    bind(*node);
                } else if (!needed && node->proxy) {
                    unbind(*node);
                    node->known = node->shown = node->waiting = false;
                    node->flags = 0;
                }
            }
        }
        for (const auto &node : nodes) {
            if (node->known && !std::exchange(node->shown, true)) {
                audio.changed(list_fields + static_cast<Field>(node->item.kind));
            }
        }
        for (std::size_t i = 0; i < current.size(); ++i) {
            const auto kind = i == 0 ? ItemKind::output : ItemKind::input;
            const auto found = std::ranges::find_if(nodes, [&](const auto &node) {
                return node->item.kind == kind && node->item.name == default_names[i];
            });
            // While the details of a new default are on their way, the old one stays.
            const Id next = found == nodes.end()                   ? 0
                            : (*found)->known || !find(current[i]) ? (*found)->id
                                                                   : current[i];
            if (std::exchange(current[i], next) != next) {
                audio.changed(default_fields + static_cast<Field>(i));
            }
        }
        audio.run_requests();
    }

    void apply(Node &node, const Request &request) {
        switch (request.action) {
        case Request::Action::volume:
            node.wanted_level = to_level(std::clamp(request.value, 0.0, loudest));
            node.send_level = true;
            break;
        case Request::Action::change: {
            const double now = to_percent(level_of(node));
            const double most = std::max(now, std::clamp(request.most, 0.0, loudest));
            node.wanted_level = to_level(std::clamp(now + request.value, 0.0, most));
            node.send_level = true;
            break;
        }
        case Request::Action::mute:
        case Request::Action::toggle:
            node.wanted_mute =
                request.action == Request::Action::mute ? request.value != 0 : !muted(node);
            node.send_mute = true;
            break;
        case Request::Action::make_default:
            make_default(node);
            return;
        }
        send(node);
        refresh(node);
        settle.start(settle_time);
    }

    // Sends one change at a time. While the server works on it, newer values
    // replace each other here.
    void send(Node &node) {
        if (node.waiting || (!node.send_level && !node.send_mute)) {
            return;
        }
        const auto &volume = volume_of(node);
        std::array<std::uint8_t, 1024> buffer;
        spa_pod_builder builder{};
        spa_pod_builder_init(&builder, buffer.data(), buffer.size());
        const auto add_properties = [&](std::uint32_t id) {
            spa_pod_frame frame{};
            spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Props, id);
            if (std::exchange(node.send_mute, false)) {
                spa_pod_builder_prop(&builder, SPA_PROP_mute, 0);
                spa_pod_builder_bool(&builder, muted(node));
            }
            if (std::exchange(node.send_level, false) && !volume.channels.empty()) {
                std::array<float, max_channels> values;
                std::ranges::transform(volume.channels, values.begin(),
                                       [&](float channel) { return channel * level_of(node); });
                spa_pod_builder_prop(&builder, SPA_PROP_channelVolumes, 0);
                spa_pod_builder_array(&builder, sizeof(float), SPA_TYPE_Float,
                                      static_cast<std::uint32_t>(volume.channels.size()),
                                      values.data());
            }
            return static_cast<spa_pod *>(spa_pod_builder_pop(&builder, &frame));
        };
        const auto *route = route_of(node);
        if (route && &route->volume == &volume) {
            spa_pod_frame frame{};
            spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_ParamRoute,
                                        SPA_PARAM_Route);
            spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_index, 0);
            spa_pod_builder_int(&builder, route->index);
            spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_device, 0);
            spa_pod_builder_int(&builder, route->profile_device);
            spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_props, 0);
            add_properties(SPA_PARAM_Route);
            spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_save, 0);
            spa_pod_builder_bool(&builder, true);
            const auto *pod = static_cast<spa_pod *>(spa_pod_builder_pop(&builder, &frame));
            pw_device_set_param(reinterpret_cast<pw_device *>(find_device(*node.device)->proxy),
                                SPA_PARAM_Route, 0, pod);
        } else {
            pw_node_set_param(reinterpret_cast<pw_node *>(node.proxy), SPA_PARAM_Props, 0,
                              add_properties(SPA_PARAM_Props));
        }
        node.waiting = true;
        node.waiting_for = pw_core_sync(core, PW_ID_CORE, 0);
    }

    // What PipeWire says counts again.
    void settled() {
        for (const auto &node : nodes) {
            if (node->waiting) {
                settle.start(settle_time);
                continue;
            }
            node->wanted_level.reset();
            node->wanted_mute.reset();
            refresh(*node);
        }
    }

    void make_default(const Node &node) {
        std::array<char, limits::name * 6 + 3> name;
        if (!metadata || spa_json_encode_string(name.data(), name.size(), node.item.name.c_str()) >=
                             static_cast<int>(name.size())) {
            return;
        }
        const auto value = std::string("{\"name\":") + name.data() + '}';
        pw_metadata_set_property(metadata, PW_ID_CORE,
                                 configured_keys[node.item.kind == ItemKind::output ? 0 : 1],
                                 "Spa:String:JSON", value.c_str());
    }

    Audio &audio;
    PipeWireLibrary &library;
    pw_loop *loop = nullptr;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    pw_registry *registry = nullptr;
    pw_metadata *metadata = nullptr;
    std::uint32_t metadata_global = SPA_ID_INVALID;
    spa_hook core_listener{};
    spa_hook registry_listener{};
    spa_hook metadata_listener{};
    Loop::Watch watch;
    Loop::Timer settle;
    std::vector<std::unique_ptr<Node>> nodes;
    std::vector<std::unique_ptr<Device>> devices;
    std::array<std::string, 2> default_names;
    std::array<Id, 2> current{};
    int ready_after = 0;
    bool listed = false;    // all objects have been announced
    bool complete = false;  // and their details have arrived
    bool announced = false; // and readers know
    bool changed = true;
    bool broken = false;
};

Audio::Audio(Loop &loop, FileWatcher &watcher, std::string socket)
    : loop_(loop), watcher_(watcher), socket_(std::move(socket)),
      retry_(loop, [this] { connect(); }), give_up_(loop, [this] {
          requests_.clear();
          hold_ = {};
      }) {}

Audio::~Audio() = default;

void Audio::start() {
    auto library = PipeWireLibrary::load();
    if (!library) {
        if (on_problem) {
            on_problem(library.error());
        }
        return;
    }
    library_ = std::move(*library);
    retry_delay_ = shortest_retry;
    connect();
}

void Audio::stop() noexcept {
    retry_.stop();
    socket_watch_ = {};
    connection_.reset();
    library_.reset();
}

void Audio::connect() {
    // Watch first, so that a PipeWire that starts right now is not missed.
    if (!socket_watch_) {
        const auto variable = [](const char *name) {
            const char *value = std::getenv(name);
            return std::string(value ? value : "");
        };
        auto path = socket_.empty() ? variable("PIPEWIRE_REMOTE") : socket_;
        if (path.empty()) {
            path = "pipewire-0";
        }
        if (!path.starts_with('/')) {
            const auto folder = variable("PIPEWIRE_RUNTIME_DIR");
            path = (folder.empty() ? variable("XDG_RUNTIME_DIR") : folder) + '/' + path;
        }
        if (auto watch = watcher_.file(path, [this] {
                if (!connection_) {
                    connect();
                }
            })) {
            socket_watch_ = std::move(*watch);
        }
    }
    auto connection = std::make_unique<Connection>(*this, *library_);
    if (const auto opened = connection->open(); !opened) {
        // Nobody listens there. It is tried again when the socket changes.
        return;
    }
    connection_ = std::move(connection);
    // The socket may have changed before the time for another attempt had come.
    retry_.stop();
    connected_at_ = Loop::Clock::now();
}

void Audio::lost() {
    connection_.reset();
    all_changed();
    // A service that crashes again and again must not take us along.
    if (Loop::Clock::now() - connected_at_ > longest_retry) {
        retry_delay_ = shortest_retry;
    }
    retry_.start(retry_delay_);
    retry_delay_ = std::min(retry_delay_ * 2, longest_retry);
}

bool Audio::available() {
    read(available_field);
    return connection_ && connection_->complete;
}

std::vector<Audio::Id> Audio::all(AudioItem::Kind kind) {
    const auto field = list_fields + static_cast<Field>(kind);
    read(field);
    std::vector<Id> result;
    if (!connection_) {
        return result;
    }
    bool missing = false;
    for (const auto &node : connection_->nodes) {
        if (node->item.kind == kind) {
            if (node->known) {
                result.push_back(node->id);
            } else {
                missing |= !node->proxy;
            }
        }
    }
    if (missing && used(field)) {
        connection_->changed = true;
        connection_->follow_up();
    }
    return result;
}

Audio::Id Audio::current_output() {
    read(default_fields);
    return connection_ ? connection_->current[0] : 0;
}

Audio::Id Audio::current_input() {
    read(default_fields + 1);
    return connection_ ? connection_->current[1] : 0;
}

const AudioItem *Audio::get(Id id) {
    read(item_field(id));
    const auto *node = connection_ ? connection_->find(id) : nullptr;
    return node && node->known ? &node->item : nullptr;
}

Result<void> Audio::set_volume(Id id, double percent) {
    if (!std::isfinite(percent)) {
        return failure("The volume has to be a number from 0 to 150", EINVAL);
    }
    return request({id, Request::Action::volume, percent, 0});
}

Result<void> Audio::change_volume(Id id, double percent, double most) {
    if (!std::isfinite(percent) || !std::isfinite(most)) {
        return failure("The volume has to be a number from 0 to 150", EINVAL);
    }
    return request({id, Request::Action::change, percent, most});
}

Result<void> Audio::set_muted(Id id, bool muted) {
    return request({id, Request::Action::mute, muted ? 1.0 : 0.0, 0});
}

Result<void> Audio::toggle_muted(Id id) {
    return request({id, Request::Action::toggle, 0, 0});
}

Result<void> Audio::set_default(Id id) {
    const auto *node = connection_ ? connection_->find(id) : nullptr;
    if (node && !is_device(node->item.kind)) {
        return failure("Only an output or an input can be the default", EINVAL);
    }
    return request({id, Request::Action::make_default, 0, 0});
}

Result<void> Audio::request(const Request &request) {
    const bool is_default = request.id == default_output || request.id == default_input;
    if (!is_default) {
        auto *node = connection_ ? connection_->find(request.id) : nullptr;
        if (!node || !node->known) {
            return failure("This audio device or program is gone", ENOENT);
        }
        connection_->apply(*node, request);
        return {};
    }
    if (requests_.size() >= 100) {
        return failure("PipeWire does not answer", EAGAIN);
    }
    requests_.push_back(request);
    if (requests_.size() == 1) {
        hold_ = Hold(*this);
        give_up_.start(request_time);
    }
    if (!library_) {
        requests_.clear();
        hold_ = {};
        return failure("There is no sound control without PipeWire", ENOENT);
    }
    run_requests();
    return {};
}

void Audio::run_requests() {
    if (requests_.empty() || !connection_ || !connection_->complete) {
        return;
    }
    std::erase_if(requests_, [&](const Request &request) {
        auto *node = connection_->find(connection_->current[request.id == default_output ? 0 : 1]);
        if (!node || !node->known) {
            return false;
        }
        connection_->apply(*node, request);
        return true;
    });
    if (requests_.empty()) {
        give_up_.stop();
        hold_ = {};
    }
}

} // namespace minnow
