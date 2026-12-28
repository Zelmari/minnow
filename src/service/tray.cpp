#include "service/tray.hpp"

#include "base/picture.hpp"
#include "service/menu.hpp"
#include "service/module.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>
#include <unistd.h>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr const char *watcher_name = "org.kde.StatusNotifierWatcher";
constexpr const char *watcher_path = "/StatusNotifierWatcher";
constexpr const char *item_interface = "org.kde.StatusNotifierItem";
// Pictures are kept at about this size, in pixels. Bars show them smaller.
constexpr int good_side = 64;
constexpr int max_side = 128;
// Programs announce each part of a change on its own, and some animate.
constexpr auto collect_time = 10ms;
constexpr auto refresh_interval = 50ms;

// Where an icon is: the program's name on the bus and the path of the object.
struct Address {
    std::string service;
    std::string path;
    std::string text() const { return service + path; }
};

// Programs and watchers write "name/path", only the name, or only the path.
std::optional<Address> parse_address(std::string_view text, std::string_view sender) {
    const auto slash = text.find('/');
    Address address{std::string(text.substr(0, slash)), slash == std::string_view::npos
                                                            ? "/StatusNotifierItem"
                                                            : std::string(text.substr(slash))};
    if (address.service.empty()) {
        address.service = sender;
    }
    if (sd_bus_service_name_is_valid(address.service.c_str()) <= 0 ||
        sd_bus_object_path_is_valid(address.path.c_str()) <= 0) {
        return std::nullopt;
    }
    return address;
}

struct Pixmap {
    int width = 0;
    int height = 0;
    std::span<const std::uint8_t> bytes;
};

// Averages squares of pixels until the picture is small enough.
Pixels convert(const Pixmap &source) {
    const int factor = (std::max(source.width, source.height) + max_side - 1) / max_side;
    Pixels result{(source.width + factor - 1) / factor, (source.height + factor - 1) / factor, {}};
    result.data.reserve(static_cast<std::size_t>(result.width) *
                        static_cast<std::size_t>(result.height));
    for (int top = 0; top < source.height; top += factor) {
        for (int left = 0; left < source.width; left += factor) {
            std::array<std::uint32_t, 4> sum{};
            std::uint32_t count = 0;
            for (int y = top; y < std::min(top + factor, source.height); ++y) {
                for (int x = left; x < std::min(left + factor, source.width); ++x) {
                    const auto *pixel = &source.bytes[(static_cast<std::size_t>(y) *
                                                           static_cast<std::size_t>(source.width) +
                                                       static_cast<std::size_t>(x)) *
                                                      4];
                    const std::uint32_t alpha = pixel[0];
                    sum[0] += alpha;
                    for (std::size_t i = 1; i < 4; ++i) {
                        sum[i] += (pixel[i] * alpha + 127) / 255;
                    }
                    ++count;
                }
            }
            std::uint32_t pixel = 0;
            for (const auto value : sum) {
                pixel = pixel << 8 | (value + count / 2) / count;
            }
            result.data.push_back(pixel);
        }
    }
    return result;
}

struct Raw {
    std::string category;
    std::string id;
    std::string title;
    std::string status;
    std::string icon;
    std::string icon_folder;
    std::string attention_icon;
    std::string overlay_icon;
    std::string label;
    std::string menu;
    std::string tooltip_title;
    std::string tooltip_text;
    bool item_is_menu = false;
    std::shared_ptr<const Pixels> pixels;
    std::shared_ptr<const Pixels> attention_pixels;
    std::shared_ptr<const Pixels> overlay_pixels;
};

template <auto Member> bool read_pixels(Reader *value, void *object) {
    std::optional<Pixmap> best;
    if (value) {
        value->array([&](Reader &) {
            value->inside([&](Reader &) {
                Pixmap next;
                constexpr int limit = limits::image_side;
                if (!value->read(next.width) || !value->read(next.height) ||
                    !value->read(next.bytes) || next.width < 1 || next.height < 1 ||
                    next.width > limit || next.height > limit ||
                    next.bytes.size() != static_cast<std::size_t>(next.width) *
                                             static_cast<std::size_t>(next.height) * 4) {
                    return;
                }
                // The smallest that is large enough, or else the largest.
                const auto side = [](const Pixmap &map) { return std::min(map.width, map.height); };
                if (!best || (side(*best) < good_side
                                  ? side(next) > side(*best)
                                  : side(next) >= good_side && side(next) < side(*best))) {
                    best = next;
                }
            });
        });
    }
    auto &pixels = static_cast<Raw *>(object)->*Member;
    auto next = best ? std::optional(convert(*best)) : std::nullopt;
    if (next ? pixels && *pixels == *next : !pixels) {
        return false;
    }
    pixels = next ? std::make_shared<const Pixels>(std::move(*next)) : nullptr;
    return true;
}

bool read_tooltip(Reader *value, void *object) {
    std::string title;
    std::string text;
    if (value) {
        value->inside([&](Reader &) {
            value->skip();
            value->skip();
            value->read(title);
            value->read(text);
        });
    }
    auto &raw = *static_cast<Raw *>(object);
    const bool changed = title != raw.tooltip_title || text != raw.tooltip_text;
    raw.tooltip_title = std::move(title);
    raw.tooltip_text = std::move(text);
    return changed;
}

constexpr Property item_properties[] = {
    property<&Raw::category>("Category"),
    property<&Raw::id>("Id"),
    property<&Raw::title>("Title"),
    property<&Raw::status>("Status"),
    property<&Raw::icon>("IconName"),
    property<&Raw::icon_folder>("IconThemePath"),
    property<&Raw::attention_icon>("AttentionIconName"),
    property<&Raw::overlay_icon>("OverlayIconName"),
    property<&Raw::label>("XAyatanaLabel"),
    property<&Raw::menu>("Menu"),
    property<&Raw::item_is_menu>("ItemIsMenu"),
    {"ToolTip", read_tooltip},
    {"IconPixmap", read_pixels<&Raw::pixels>},
    {"AttentionIconPixmap", read_pixels<&Raw::attention_pixels>},
    {"OverlayIconPixmap", read_pixels<&Raw::overlay_pixels>},
};

// Tooltips may have simple HTML in them.
std::string plain_text(std::string_view html) {
    constexpr std::array<std::pair<std::string_view, std::string_view>, 6> names = {
        {{"&amp;", "&"},
         {"&lt;", "<"},
         {"&gt;", ">"},
         {"&quot;", "\""},
         {"&apos;", "'"},
         {"&nbsp;", " "}}};
    std::string text;
    while (!html.empty()) {
        if (const auto end = html.find('>'); html.front() == '<' && end != std::string_view::npos) {
            if (html.starts_with("<br") || html.starts_with("</p")) {
                text += '\n';
            }
            html.remove_prefix(end + 1);
            continue;
        }
        const auto name = std::ranges::find_if(
            names, [&](const auto &item) { return html.starts_with(item.first); });
        text += name == names.end() ? html.substr(0, 1) : name->second;
        html.remove_prefix(name == names.end() ? 1 : name->first.size());
    }
    while (!text.empty() && text.back() == '\n') {
        text.pop_back();
    }
    return text;
}

int category_rank(const std::string &category) {
    constexpr std::array<std::string_view, 4> names = {"ApplicationStatus", "Communications",
                                                       "SystemServices", "Hardware"};
    const auto found = std::ranges::find(names, category);
    return found == names.end() ? 0 : static_cast<int>(found - names.begin());
}

// The name of an icon, and the picture behind it if it has one.
class Icon {
  public:
    // Returns whether it changed.
    bool set(std::string name, const std::string &folder,
             const std::shared_ptr<const Pixels> &pixels) {
        const bool file = name.starts_with('/');
        if ((!file && name.contains('/')) || name.starts_with("memory:")) {
            name.clear();
        }
        const bool simple = !pixels && (file || name.empty() || !folder.starts_with('/'));
        if (simple) {
            const bool changed = picture_ || name != name_;
            picture_ = nullptr;
            name_ = std::move(name);
            return changed;
        }
        if (picture_ && picture_->content().icon == name && picture_->content().folder == folder &&
            picture_->content().pixels == pixels) {
            return false;
        }
        picture_ = Picture::create(
            {.icon = std::move(name), .folder = folder, .pixels = pixels, .file = {}});
        name_ = picture_->name();
        return true;
    }
    const std::string &name() const noexcept { return name_; }

  private:
    std::string name_;
    std::shared_ptr<const Picture> picture_;
};

} // namespace

// The name on the bus that programs register their icons with.
class Tray::Watcher {
  public:
    Watcher(Tray &tray, std::function<void()> owned)
        : tray_(tray), bus_(tray.bus_),
          // First the object, so nobody finds the name without it.
          object_(bus_.serve(watcher_path, watcher_name,
                             {.table = table,
                              .call = [this](const Message &call) { receive(call); },
                              .property = [this](std::string_view name,
                                                 Message &value) { add_property(name, value); }})),
          name_(bus_, watcher_name, [owned = std::move(owned)](bool ours) {
              if (ours) {
                  owned();
              }
          }) {}

    // program: the unique name of who registers it. False if there is no room.
    bool add(const Address &address, const std::string &program) {
        const auto text = address.text();
        if (std::ranges::contains(items_, text, &Entry::text)) {
            return true;
        }
        if (!make_room(program)) {
            return false;
        }
        auto &entry = items_.emplace_back(text, program);
        entry.name = std::make_unique<NameWatch>(bus_, address.service, false,
                                                 [this, text](const std::string &owner) {
                                                     // At once, because the program may already be
                                                     // registering again.
                                                     if (owner.empty()) {
                                                         remove(text);
                                                     }
                                                 });
        // Some programs register with another connection than the one that has
        // the icon. A name may also belong to somebody else and never vanish.
        if (program != address.service) {
            entry.program_name = std::make_unique<NameWatch>(
                bus_, program, false, [this, text](const std::string &owner) {
                    if (owner.empty() && !tray_.works(text)) {
                        remove(text);
                    }
                });
        }
        announce("StatusNotifierItemRegistered", text);
        return true;
    }

  private:
    struct Entry {
        std::string text;
        std::string program;
        std::unique_ptr<NameWatch> name = nullptr;
        std::unique_ptr<NameWatch> program_name = nullptr;
    };

    // Some programs use a new path for each icon and never say that the old one
    // is gone, so the oldest icon that does not answer goes first.
    bool make_room(const std::string &program) {
        const bool crowded = std::cmp_greater_equal(
            std::ranges::count(items_, program, &Entry::program), max_items_of_one);
        if (!crowded && items_.size() < max_items) {
            return true;
        }
        const auto may_go = [&](const Entry &entry) {
            return !crowded || entry.program == program;
        };
        auto old = std::ranges::find_if(
            items_, [&](const Entry &entry) { return may_go(entry) && !tray_.works(entry.text); });
        if (old == items_.end() && crowded) {
            old = std::ranges::find_if(items_, may_go);
        }
        if (old == items_.end()) {
            return false;
        }
        remove(old->text);
        return true;
    }

    void remove(std::string text) {
        std::erase_if(items_, [&](const Entry &entry) { return entry.text == text; });
        announce("StatusNotifierItemUnregistered", text);
    }

    void announce(const char *signal, const std::string &item) {
        bus_.send(bus_.signal(watcher_path, watcher_name, signal).add("s", item.c_str()));
    }

    void receive(const Message &call) {
        if (call.member() == "RegisterStatusNotifierItem") {
            std::string_view text;
            call.read().read(text);
            const auto address = parse_address(text, call.sender());
            if (!address) {
                bus_.refuse(call, SD_BUS_ERROR_INVALID_ARGS, "This is not a name or path");
                return;
            }
            if (!add(*address, std::string(call.sender()))) {
                bus_.refuse(call, SD_BUS_ERROR_LIMITS_EXCEEDED, "There are too many icons");
                return;
            }
        } else {
            bus_.send(bus_.signal(watcher_path, watcher_name, "StatusNotifierHostRegistered"));
        }
        bus_.send(Bus::answer(call));
    }

    void add_property(std::string_view name, Message &value) const {
        if (name == "RegisteredStatusNotifierItems") {
            value.open('a', "s");
            for (const auto &item : items_) {
                value.add("s", item.text.c_str());
            }
            value.close();
        } else if (name == "IsStatusNotifierHostRegistered") {
            // Some programs show nothing until this is true.
            value.add("b", 1);
        } else {
            value.add("i", 0);
        }
    }

    static const sd_bus_vtable table[];
    Tray &tray_;
    Bus &bus_;
    std::vector<Entry> items_;
    Bus::Handle object_;
    NameClaim name_;
};

const sd_bus_vtable Tray::Watcher::table[] = {
    Bus::Table::start(),
    Bus::Table::method("RegisterStatusNotifierItem", "s", ""),
    Bus::Table::method("RegisterStatusNotifierHost", "s", ""),
    Bus::Table::property("RegisteredStatusNotifierItems", "as"),
    Bus::Table::property("IsStatusNotifierHostRegistered", "b"),
    Bus::Table::property("ProtocolVersion", "i"),
    Bus::Table::signal("StatusNotifierItemRegistered", "s"),
    Bus::Table::signal("StatusNotifierItemUnregistered", "s"),
    Bus::Table::signal("StatusNotifierHostRegistered", ""),
    Bus::Table::signal("StatusNotifierHostUnregistered", ""),
    Bus::Table::end()};

class Tray::Item final : public api::TrayItem {
  public:
    Item(Tray &tray, Address address, unsigned order)
        : order(order), tray_(tray), address_(std::move(address)), id_(address_.text()),
          refresh_(tray.bus_.loop(),
                   [this] {
                       refreshed_ = Loop::Clock::now();
                       if (mirror_) {
                           mirror_->refresh();
                       }
                   }),
          // Last, because it may answer at once.
          name_watch_(tray.bus_, address_.service, false,
                      [this](const std::string &owner) { owner_changed(owner); }) {}

    std::string id() override { return id_; }
    std::string app_id() override { return app_id_; }
    std::string name() override { return name_; }
    std::string title() override { return title_; }
    std::optional<std::string> tooltip() override {
        if (tooltip_title_.empty() && tooltip_text_.empty()) {
            return std::nullopt;
        }
        const bool both = !tooltip_title_.empty() && !tooltip_text_.empty();
        return tooltip_title_ + (both ? "\n" : "") + tooltip_text_;
    }
    std::string tooltip_title() override { return tooltip_title_; }
    std::string tooltip_text() override { return tooltip_text_; }
    std::string icon() override { return icon_.name(); }
    std::string overlay() override { return overlay_.name(); }
    std::string label() override { return label_; }
    api::TrayStatus status() override { return status_; }
    bool has_menu() override { return has_menu_; }
    std::vector<api::MenuEntry *> menu() override {
        return menu_ ? menu_->entries() : std::vector<api::MenuEntry *>();
    }

    void click(api::MouseButton button, std::int64_t x, std::int64_t y) override {
        if (!mirror_) {
            return;
        }
        x_ = static_cast<std::int32_t>(x);
        y_ = static_cast<std::int32_t>(y);
        if (button == api::MouseButton::right ||
            (button == api::MouseButton::left && raw_.item_is_menu)) {
            open_menu();
            return;
        }
        const bool left = button == api::MouseButton::left;
        send_token();
        call_ = tray_.bus_.call(method(left ? "Activate" : "SecondaryActivate").add("ii", x_, y_),
                                Bus::quick, [this, left](const Bus::Reply &reply) {
                                    // Programs that only have a menu say no.
                                    if (!reply && left && reply.error().unsupported()) {
                                        open_menu();
                                    }
                                });
    }

    void scroll(double steps, bool sideways) override {
        // The size of a step and the direction are those of Windows and Qt.
        constexpr double step = -120;
        if (const auto delta = static_cast<std::int32_t>(std::lround(steps * step));
            mirror_ && delta != 0) {
            tray_.bus_.send(
                method("Scroll").add("is", delta, sideways ? "horizontal" : "vertical"));
        }
    }

    // Asks for everything again, a little later.
    void refresh() {
        if (!refresh_.running()) {
            const auto soonest = refreshed_ + refresh_interval - Loop::Clock::now();
            refresh_.start(std::max<Loop::Duration>(
                std::chrono::ceil<std::chrono::milliseconds>(soonest), collect_time));
        }
    }

    const Address &address() const noexcept { return address_; }
    const std::string &owner() const noexcept { return owner_; }
    int category() const { return category_rank(raw_.category); }
    const std::string &sort_name() const noexcept { return raw_.id; }

    // The program ended or took the icon away. It may come back before this is
    // destroyed, and then nobody notices.
    bool gone() const noexcept { return ended_ || !listed; }

    const unsigned order;
    // The watcher has it.
    bool listed = true;
    // It has answered, so it can be shown.
    bool ready = false;

  private:
    Message method(const char *member) const {
        return tray_.bus_.method(owner_, address_.path, item_interface, member);
    }

    void send_token() const {
        if (const auto token = tray_.activation_token ? tray_.activation_token() : "";
            !token.empty()) {
            // The program handles this first, because messages stay in order.
            tray_.bus_.send(method("ProvideXdgActivationToken").add("s", token.c_str()));
        }
    }

    void open_menu() {
        if (has_menu_) {
            wants_menu_ = true;
            tray_.on_menu.emit(this);
        } else {
            send_token();
            tray_.bus_.send(method("ContextMenu").add("ii", x_, y_));
        }
    }

    void owner_changed(const std::string &owner) {
        owner_ = owner;
        signals_.reset();
        call_.reset();
        mirror_.reset();
        // The next owner has its own menu.
        wants_menu_ = false;
        if (menu_) {
            menu_ = nullptr;
            changed(menu_field);
        }
        ended_ = owner.empty();
        if (ended_) {
            tray_.update_.start({});
            return;
        }
        signals_ =
            tray_.bus_.match({.sender = owner, .path = address_.path, .interface = item_interface},
                             [this](const Message &) { refresh(); });
        mirror_.emplace(tray_.bus_, Mirror::Target{owner, address_.path, item_interface},
                        item_properties, &raw_, [this] { update(); });
    }

    void update() {
        // Some programs remove an icon without saying so.
        const bool now =
            mirror_->loaded() && !(mirror_->error() && mirror_->error()->unsupported());
        if (now != ready) {
            ready = now;
            tray_.update_.start({});
        }
        if (!now) {
            return;
        }
        // Programs put all kinds of things here, even the name of a server.
        set_field(*this, status_field, status_,
                  raw_.status == "Passive"          ? api::TrayStatus::passive
                  : raw_.status == "NeedsAttention" ? api::TrayStatus::attention
                                                    : api::TrayStatus::active);
        set_field(*this, app_id_field, app_id_, cut(raw_.id, limits::app_id));
        set_field(*this, title_field, title_, cut(raw_.title, limits::name));
        const auto title = plain_text(raw_.tooltip_title);
        set_field(*this, name_field, name_,
                  cut(!raw_.title.empty() ? raw_.title
                      : !title.empty()    ? title
                      : !raw_.id.empty()  ? raw_.id
                                          : address_.service,
                      limits::name));
        const auto text = plain_text(raw_.tooltip_text);
        if (title != tooltip_title_ || text != tooltip_text_) {
            changed(tooltip_field);
        }
        set_field(*this, tooltip_title_field, tooltip_title_, title);
        set_field(*this, tooltip_text_field, tooltip_text_, text);
        set_field(*this, label_field, label_, cut(raw_.label, limits::name));

        const bool attention = status_ == api::TrayStatus::attention &&
                               (!raw_.attention_icon.empty() || raw_.attention_pixels);
        if (icon_.set(attention ? raw_.attention_icon : raw_.icon, raw_.icon_folder,
                      attention ? raw_.attention_pixels : raw_.pixels)) {
            changed(icon_field);
        }
        if (overlay_.set(raw_.overlay_icon, raw_.icon_folder, raw_.overlay_pixels)) {
            changed(overlay_field);
        }
        update_menu();
    }

    void update_menu() {
        const bool exists = raw_.menu.size() > 1 && raw_.menu != "/NO_DBUSMENU" &&
                            sd_bus_object_path_is_valid(raw_.menu.c_str()) > 0;
        if (exists ? !menu_ || menu_->path() != raw_.menu : menu_ != nullptr) {
            menu_ = nullptr;
            if (exists) {
                menu_ = std::make_unique<Menu>(tray_.bus_, owner_, raw_.menu,
                                               [this] { menu_failed(); });
                menu_->before_click = [this] { send_token(); };
            }
            changed(menu_field);
            set_field(*this, has_menu_field, has_menu_, exists);
        }
    }

    // It said that it has a menu but does not. Then it draws its own.
    void menu_failed() {
        set_field(*this, has_menu_field, has_menu_, false);
        if (std::exchange(wants_menu_, false)) {
            open_menu();
        }
    }

    Tray &tray_;
    Address address_;
    std::string id_;
    std::string owner_;
    bool ended_ = false;
    Raw raw_;
    std::string app_id_;
    std::string name_;
    std::string title_;
    std::string tooltip_title_;
    std::string tooltip_text_;
    Icon icon_;
    Icon overlay_;
    std::string label_;
    api::TrayStatus status_ = api::TrayStatus::active;
    bool has_menu_ = false;
    bool wants_menu_ = false;
    std::int32_t x_ = 0;
    std::int32_t y_ = 0;
    std::unique_ptr<Menu> menu_;
    std::optional<Mirror> mirror_;
    Bus::Handle signals_;
    Bus::Handle call_;
    Loop::Clock::time_point refreshed_;
    Loop::Timer refresh_;
    NameWatch name_watch_;
};

Tray::Tray(Bus &session) : bus_(session), update_(session.loop(), [this] { update(); }) {}

Tray::~Tray() = default;

void Tray::start() {
    watcher_ = std::make_unique<Watcher>(*this, [this] {
        // The one before us is gone, and programs may not register again.
        for (const auto &item : items_) {
            if (!item->owner().empty()) {
                watcher_->add(item->address(), item->owner());
            }
        }
    });
    static unsigned hosts = 0;
    host_name_ =
        "org.kde.StatusNotifierHost-" + std::to_string(getpid()) + "-" + std::to_string(++hosts);
    host_.emplace(bus_, host_name_, [](bool) {});
    watcher_name_.emplace(bus_, watcher_name, false,
                          [this](const std::string &owner) { watcher_changed(owner); });
}

void Tray::stop() noexcept {
    watcher_name_.reset();
    signals_.reset();
    question_.reset();
    host_.reset();
    watcher_.reset();
    update_.stop();
    shown_.clear();
    items_.clear();
}

void Tray::watcher_changed(const std::string &owner) {
    signals_.reset();
    question_.reset();
    if (owner.empty()) {
        // The icons are still there. Each goes when its program does.
        return;
    }
    signals_ = bus_.match({.sender = owner, .path = watcher_path, .interface = watcher_name},
                          [this](const Message &signal) {
                              std::string address;
                              if (!signal.read().read(address)) {
                                  return;
                              }
                              if (signal.member() == "StatusNotifierItemRegistered") {
                                  add(address);
                              } else if (signal.member() == "StatusNotifierItemUnregistered") {
                                  remove(address);
                              }
                          });
    bus_.run(bus_.method(owner, watcher_path, watcher_name, "RegisterStatusNotifierHost")
                 .add("s", host_name_.c_str()),
             Bus::patient, nullptr);
    question_ = bus_.call(bus_.method(owner, watcher_path, "org.freedesktop.DBus.Properties", "Get")
                              .add("ss", watcher_name, "RegisteredStatusNotifierItems"),
                          Bus::patient, [this](const Bus::Reply &reply) {
                              std::vector<std::string> addresses;
                              if (reply) {
                                  auto reader = reply->read();
                                  reader.inside([&](Reader &) { reader.read(addresses); });
                              }
                              for (const auto &address : addresses) {
                                  add(address);
                              }
                          });
    for (const auto &item : items_) {
        item->refresh();
    }
}

bool Tray::works(const std::string &text) const {
    return std::ranges::any_of(items_,
                               [&](const auto &item) { return item->ready && item->id() == text; });
}

void Tray::add(const std::string &text) {
    const auto address = parse_address(text, "");
    if (!address) {
        return;
    }
    for (const auto &item : items_) {
        if (item->id() == address->text()) {
            item->listed = true;
            item->refresh();
            return;
        }
    }
    if (items_.size() >= max_items) {
        // This forgets the ones that are gone.
        update();
    }
    if (items_.size() >= max_items) {
        const auto old =
            std::ranges::find_if(items_, [](const auto &item) { return !item->ready; });
        if (old == items_.end()) {
            return;
        }
        items_.erase(old);
    }
    items_.push_back(std::make_unique<Item>(*this, *address, ++added_));
}

void Tray::remove(const std::string &text) {
    if (const auto address = parse_address(text, "")) {
        for (const auto &item : items_) {
            if (item->id() == address->text()) {
                item->listed = false;
                update_.start({});
            }
        }
    }
}

void Tray::update() {
    std::vector<Item *> order;
    for (const auto &item : items_) {
        // Some programs register the same icon under two names.
        if (!item->gone() && item->ready && !std::ranges::any_of(order, [&](const Item *other) {
                return other->owner() == item->owner() &&
                       other->address().path == item->address().path;
            })) {
            order.push_back(item.get());
        }
    }
    std::ranges::sort(order, {}, [](const Item *item) {
        return std::tuple(item->category(), std::string_view(item->sort_name()), item->order);
    });
    set_field(*this, items_field, shown_, {order.begin(), order.end()});
    std::erase_if(items_, [](const auto &item) { return item->gone(); });
}

namespace {

class TrayModule final : OnBus, public Tray {
  public:
    explicit TrayModule(Loop &loop) : OnBus{Bus::shared(loop, Bus::Kind::session)}, Tray(*bus) {}
};

} // namespace

std::unique_ptr<api::Tray> api::Tray::create(Loop &loop) {
    return std::make_unique<TrayModule>(loop);
}

} // namespace minnow
