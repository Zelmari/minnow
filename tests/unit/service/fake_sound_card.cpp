// A sound card for tests, exported to PipeWire like WirePlumber does with real
// ones. It has speakers and headphones, each with a volume in steps of 5%.
// Reads "headphones" or "speakers" from its input to switch between them.
// Prints the ID of the device and every volume that is set.
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <pipewire/pipewire.h>
#include <spa/monitor/device.h>
#include <spa/monitor/utils.h>
#include <spa/param/audio/raw.h>
#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <string_view>
#include <unistd.h>

namespace {

struct Route {
    const char *name;
    const char *description;
    const char *type;
    std::array<float, 2> volumes;
    bool muted;
};

struct Card {
    spa_device device{};
    spa_hook_list hooks{};
    std::array<Route, 2> routes{{{"speaker", "Speakers", "speaker", {0.125F, 0.125F}, false},
                                 {"headphones", "Headphones", "headphones", {1, 0.5F}, true}}};
    int active = 0;
    std::array<spa_param_info, 1> parameters{
        SPA_PARAM_INFO(SPA_PARAM_Route, SPA_PARAM_INFO_READWRITE)};
    pw_main_loop *loop = nullptr;
};

void announce(Card &card, std::uint64_t mask) {
    static const std::array items{
        SPA_DICT_ITEM_INIT(PW_KEY_DEVICE_API, "bluez5"),
        SPA_DICT_ITEM_INIT(PW_KEY_DEVICE_FORM_FACTOR, "speaker"),
    };
    static const spa_dict properties = SPA_DICT_INIT(items.data(), items.size());
    spa_device_info info{};
    info.version = SPA_VERSION_DEVICE_INFO;
    info.change_mask = mask;
    info.props = &properties;
    info.params = card.parameters.data();
    info.n_params = card.parameters.size();
    spa_device_emit_info(&card.hooks, &info);
}

void changed(Card &card) {
    card.parameters[0].flags ^= SPA_PARAM_INFO_SERIAL;
    announce(card, SPA_DEVICE_CHANGE_MASK_PARAMS);
}

int add_listener(void *object, spa_hook *listener, const spa_device_events *events, void *data) {
    auto &card = *static_cast<Card *>(object);
    spa_hook_list saved;
    spa_hook_list_isolate(&card.hooks, &saved, listener, events, data);
    announce(card, SPA_DEVICE_CHANGE_MASK_PROPS | SPA_DEVICE_CHANGE_MASK_PARAMS);
    spa_hook_list_join(&card.hooks, &saved);
    return 0;
}

int sync(void *object, int sequence) {
    spa_device_emit_result(&static_cast<Card *>(object)->hooks, sequence, 0, 0, nullptr);
    return 0;
}

int enumerate(void *object, int sequence, std::uint32_t id, std::uint32_t start, std::uint32_t,
              const spa_pod *) {
    auto &card = *static_cast<Card *>(object);
    if (id != SPA_PARAM_Route || start > 0) {
        return 0;
    }
    const auto &route = card.routes[static_cast<std::size_t>(card.active)];
    std::array<std::uint8_t, 2048> buffer;
    spa_pod_builder b{};
    spa_pod_builder_init(&b, buffer.data(), buffer.size());
    std::array<spa_pod_frame, 2> frame{};
    spa_pod_builder_push_object(&b, &frame[0], SPA_TYPE_OBJECT_ParamRoute, id);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_index, 0);
    spa_pod_builder_int(&b, card.active);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_direction, 0);
    spa_pod_builder_id(&b, SPA_DIRECTION_OUTPUT);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_device, 0);
    spa_pod_builder_int(&b, 7);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_name, 0);
    spa_pod_builder_string(&b, route.name);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_description, 0);
    spa_pod_builder_string(&b, route.description);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_info, 0);
    spa_pod_builder_push_struct(&b, &frame[1]);
    spa_pod_builder_int(&b, 2);
    spa_pod_builder_string(&b, "port.availability-group");
    spa_pod_builder_string(&b, "Legacy 1");
    spa_pod_builder_string(&b, "port.type");
    spa_pod_builder_string(&b, route.type);
    spa_pod_builder_pop(&b, &frame[1]);
    spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_props, 0);
    spa_pod_builder_push_object(&b, &frame[1], SPA_TYPE_OBJECT_Props, id);
    spa_pod_builder_prop(&b, SPA_PROP_mute, 0);
    spa_pod_builder_bool(&b, route.muted);
    spa_pod_builder_prop(&b, SPA_PROP_channelVolumes, 0);
    spa_pod_builder_array(&b, sizeof(float), SPA_TYPE_Float, 2, route.volumes.data());
    spa_pod_builder_pop(&b, &frame[1]);
    spa_result_device_params result{};
    result.id = id;
    result.index = 0;
    result.next = 1;
    result.param = static_cast<spa_pod *>(spa_pod_builder_pop(&b, &frame[0]));
    spa_device_emit_result(&card.hooks, sequence, 0, SPA_RESULT_TYPE_DEVICE_PARAMS, &result);
    return 0;
}

int set(void *object, std::uint32_t id, std::uint32_t, const spa_pod *parameter) {
    auto &card = *static_cast<Card *>(object);
    if (id != SPA_PARAM_Route || !parameter) {
        return -ENOENT;
    }
    int index = -1, device = -1;
    bool save = false;
    const spa_pod *properties = nullptr;
    const spa_pod_prop *property = nullptr;
    SPA_POD_OBJECT_FOREACH(reinterpret_cast<const spa_pod_object *>(parameter), property) {
        if (property->key == SPA_PARAM_ROUTE_index) {
            spa_pod_get_int(&property->value, &index);
        } else if (property->key == SPA_PARAM_ROUTE_device) {
            spa_pod_get_int(&property->value, &device);
        } else if (property->key == SPA_PARAM_ROUTE_save) {
            spa_pod_get_bool(&property->value, &save);
        } else if (property->key == SPA_PARAM_ROUTE_props) {
            properties = &property->value;
        }
    }
    if (index != card.active || device != 7 || !properties) {
        std::printf("wrong route %d %d\n", index, device);
        std::fflush(stdout);
        return -EINVAL;
    }
    auto &route = card.routes[static_cast<std::size_t>(index)];
    SPA_POD_OBJECT_FOREACH(reinterpret_cast<const spa_pod_object *>(properties), property) {
        if (property->key == SPA_PROP_mute) {
            spa_pod_get_bool(&property->value, &route.muted);
        } else if (property->key == SPA_PROP_channelVolumes) {
            spa_pod_copy_array(&property->value, SPA_TYPE_Float, route.volumes.data(), 2);
            for (float &volume : route.volumes) {
                volume = std::pow(std::round(std::cbrt(volume) * 20) / 20, 3.0F);
            }
        }
    }
    std::printf("set %s %.0f %.0f %s%s\n", route.name, std::cbrt(route.volumes[0]) * 100,
                std::cbrt(route.volumes[1]) * 100, route.muted ? "muted" : "on",
                save ? " saved" : "");
    std::fflush(stdout);
    changed(card);
    return 0;
}

void on_input(void *data, int fd, std::uint32_t) {
    auto &card = *static_cast<Card *>(data);
    std::array<char, 256> text;
    const auto size = read(fd, text.data(), text.size());
    if (size <= 0) {
        pw_main_loop_quit(card.loop);
        return;
    }
    card.active = std::string_view(text.data(), static_cast<std::size_t>(size)).contains("head");
    changed(card);
}

void on_bound(void *, std::uint32_t id) {
    std::printf("device %u\n", id);
    std::fflush(stdout);
}

} // namespace

int main(int argc, char **argv) {
    pw_init(&argc, &argv);
    Card card;
    spa_hook_list_init(&card.hooks);
    static const spa_device_methods methods{SPA_VERSION_DEVICE_METHODS, add_listener, sync,
                                            enumerate, set};
    card.device.iface =
        SPA_INTERFACE_INIT(SPA_TYPE_INTERFACE_Device, SPA_VERSION_DEVICE, &methods, &card);
    card.loop = pw_main_loop_new(nullptr);
    auto *loop = pw_main_loop_get_loop(card.loop);
    auto *context = pw_context_new(loop, nullptr, 0);
    auto *core = context ? pw_context_connect(context, nullptr, 0) : nullptr;
    if (!core) {
        return 1;
    }
    const std::array items{
        SPA_DICT_ITEM_INIT(PW_KEY_MEDIA_CLASS, "Audio/Device"),
        SPA_DICT_ITEM_INIT(PW_KEY_DEVICE_API, "bluez5"),
        SPA_DICT_ITEM_INIT(PW_KEY_DEVICE_NAME, "card"),
    };
    const spa_dict properties = SPA_DICT_INIT(items.data(), items.size());
    auto *proxy = static_cast<pw_proxy *>(
        pw_core_export(core, SPA_TYPE_INTERFACE_Device, &properties, &card.device, 0));
    spa_hook listener{};
    pw_proxy_events events{};
    events.version = PW_VERSION_PROXY_EVENTS;
    events.bound = on_bound;
    pw_proxy_add_listener(proxy, &listener, &events, nullptr);
    pw_loop_add_io(loop, STDIN_FILENO, SPA_IO_IN | SPA_IO_HUP, false, on_input, &card);
    pw_main_loop_run(card.loop);
}
