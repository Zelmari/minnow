#include "service/menu.hpp"

#include "base/picture.hpp"
#include "service/bus_properties.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <ctime>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr const char *menu_interface = "com.canonical.dbusmenu";
// How long a program may take to prepare a menu. After that it is shown anyway.
constexpr auto prepare_time = 500ms;
constexpr std::size_t max_icon = std::size_t{256} << 10;

struct Raw {
    std::string type;
    std::string label;
    std::string icon;
    std::vector<std::uint8_t> icon_file;
    std::string toggle;
    std::int32_t toggle_state = -1;
    std::string children;
    bool enabled = true;
    bool visible = true;
};

bool read_icon_file(Reader *value, void *object) {
    std::vector<std::uint8_t> next;
    if (std::span<const std::uint8_t> bytes;
        value && value->read(bytes) && bytes.size() <= max_icon) {
        next.assign(bytes.begin(), bytes.end());
    }
    auto &file = static_cast<Raw *>(object)->icon_file;
    return std::exchange(file, next) != next;
}

constexpr Property properties[] = {
    property<&Raw::type>("type"),
    property<&Raw::label>("label"),
    property<&Raw::icon>("icon-name"),
    {"icon-data", read_icon_file},
    property<&Raw::toggle>("toggle-type"),
    property<&Raw::toggle_state>("toggle-state"),
    property<&Raw::children>("children-display"),
    property<&Raw::enabled>("enabled"),
    property<&Raw::visible>("visible"),
};

// "_Open" underlines the O, and "__" is a real underscore.
std::string without_mnemonic(const std::string &label) {
    std::string text;
    for (std::size_t i = 0; i < label.size(); ++i) {
        if (label[i] == '_' && ++i == label.size()) {
            break;
        }
        text += label[i];
    }
    return text;
}

} // namespace

struct Menu::Level final : Service {
    Level(Menu &owner, std::int32_t number, Level *above);
    ~Level() override;

    void start() override;
    void stop() noexcept override;
    void load();
    void receive(const Bus::Reply &reply);
    void show();

    Menu &menu;
    std::int32_t id;
    // The level with the entry that opens this one, or null. It stays while this
    // one is open, because the entry would vanish with it.
    Level *parent;
    Hold parent_open = {};
    bool loading = false;
    bool again = false;
    std::vector<std::unique_ptr<Entry>> all;
    std::vector<api::MenuEntry *> shown;
    Bus::Handle request;
};

class Menu::Entry final : public api::MenuEntry {
  public:
    Entry(Level &parent, std::int32_t number)
        : number(number), level_(parent.menu, number, &parent) {}

    std::string id() override { return std::to_string(number); }
    bool separator() override { return separator_; }
    std::string label() override { return label_; }
    std::string icon() override { return picture_ ? picture_->name() : icon_; }
    bool enabled() override { return enabled_; }
    api::MenuToggle toggle() override { return toggle_; }
    bool checked() override { return checked_; }
    bool has_menu() override { return has_menu_; }
    std::vector<api::MenuEntry *> menu() override {
        if (!has_menu_) {
            return {};
        }
        level_.read(0);
        return level_.shown;
    }
    void click() override {
        if (enabled_ && !separator_) {
            if (level_.menu.before_click) {
                level_.menu.before_click();
            }
            level_.menu.tell(number, "clicked");
        }
    }

    // Shows what is in raw.
    void update() {
        set_field(*this, separator_field, separator_, raw.type == "separator");
        set_field(*this, label_field, label_, without_mnemonic(raw.label));
        set_field(*this, enabled_field, enabled_, raw.enabled);
        set_field(*this, toggle_field, toggle_,
                  raw.toggle == "checkmark" ? api::MenuToggle::check
                  : raw.toggle == "radio"   ? api::MenuToggle::radio
                                            : api::MenuToggle::none);
        set_field(*this, checked_field, checked_, raw.toggle_state == 1);
        set_field(*this, has_menu_field, has_menu_, raw.children == "submenu");
        const bool same = raw.icon == icon_ && (picture_ ? picture_->content().file == raw.icon_file
                                                         : raw.icon_file.empty());
        if (!same) {
            icon_ = raw.icon;
            picture_ = raw.icon_file.empty()
                           ? nullptr
                           : Picture::create({.icon = icon_, .file = raw.icon_file});
            changed(icon_field);
        }
    }

    const std::int32_t number;
    Raw raw;

  private:
    bool separator_ = false;
    std::string label_;
    std::string icon_;
    std::shared_ptr<const Picture> picture_;
    bool enabled_ = true;
    api::MenuToggle toggle_ = api::MenuToggle::none;
    bool checked_ = false;
    bool has_menu_ = false;
    Level level_;
};

Menu::Level::Level(Menu &owner, std::int32_t number, Level *above)
    : menu(owner), id(number), parent(above) {}

Menu::Level::~Level() {
    std::erase(menu.open_, this);
}

void Menu::Level::start() {
    if (parent) {
        parent_open = Hold(*parent);
    }
    if (menu.open_.empty()) {
        menu.signals_ = menu.bus_.match(
            {.sender = menu.owner_, .path = menu.path_, .interface = menu_interface},
            [&menu = menu](const Message &signal) { menu.receive(signal); });
    }
    menu.open_.push_back(this);
    // Programs fill their menus after one of these, and some know only one.
    menu.tell(id, "opened");
    request = menu.bus_.call(menu.method("AboutToShow").add("i", id), prepare_time,
                             [this](const Bus::Reply &) { load(); });
}

void Menu::Level::stop() noexcept {
    std::erase(menu.open_, this);
    request.reset();
    loading = again = false;
    shown.clear();
    all.clear();
    menu.tell(id, "closed");
    if (menu.open_.empty()) {
        menu.signals_.reset();
        menu.reload_.stop();
    }
    parent_open = {};
}

void Menu::Level::load() {
    if (loading) {
        again = true;
        return;
    }
    loading = true;
    request = menu.bus_.call(menu.method("GetLayout").add("iias", id, 1, 0U), Bus::patient,
                             [this](const Bus::Reply &reply) {
                                 loading = false;
                                 if (std::exchange(again, false)) {
                                     load();
                                 }
                                 receive(reply);
                             });
}

void Menu::Level::receive(const Bus::Reply &reply) {
    if (!reply) {
        if (id == 0 && all.empty() && reply.error().unsupported()) {
            // This may destroy the menu.
            const auto failed = menu.failed_;
            failed();
        }
        return;
    }
    auto old = std::exchange(all, {});
    const auto read_entry = [&](Reader &reader) {
        std::int32_t number = 0;
        if (all.size() >= limits::list || !reader.read(number)) {
            return;
        }
        const auto found = std::ranges::find_if(
            old, [&](const auto &entry) { return entry && entry->number == number; });
        auto entry =
            found == old.end() ? std::make_unique<Entry>(*this, number) : std::move(*found);
        read_properties(reader, properties, &entry->raw, true);
        entry->update();
        all.push_back(std::move(entry));
    };
    auto reader = reply->read();
    reader.skip(); // the revision
    reader.inside([&](Reader &) {
        reader.skip();
        reader.skip();
        reader.array([&](Reader &) {
            // A struct in a variant.
            reader.inside([&](Reader &) { reader.inside(read_entry); });
        });
    });
    show();
}

void Menu::Level::show() {
    std::vector<api::MenuEntry *> next;
    for (const auto &entry : all) {
        // Lines around hidden entries would be next to each other.
        if (entry->raw.visible &&
            (!entry->separator() || (!next.empty() && !next.back()->separator()))) {
            next.push_back(entry.get());
        }
    }
    if (!next.empty() && next.back()->separator()) {
        next.pop_back();
    }
    set_field(*this, 0, shown, std::move(next));
}

Menu::Menu(Bus &bus, std::string owner, std::string path, std::function<void()> failed)
    : bus_(bus), owner_(std::move(owner)), path_(std::move(path)), failed_(std::move(failed)),
      reload_(bus.loop(),
              [this] {
                  for (auto *level : open_) {
                      level->load();
                  }
              }),
      root_(std::make_unique<Level>(*this, 0, nullptr)) {}

Menu::~Menu() = default;

std::vector<api::MenuEntry *> Menu::entries() {
    root_->read(0);
    return root_->shown;
}

Message Menu::method(const char *member) {
    return bus_.method(owner_, path_, menu_interface, member);
}

void Menu::tell(std::int32_t id, const char *event) {
    bus_.send(method("Event")
                  .add("is", id, event)
                  .add("v", "i", 0)
                  .add("u", static_cast<std::uint32_t>(std::time(nullptr))));
}

void Menu::receive(const Message &signal) {
    auto reader = signal.read();
    if (signal.member() == "LayoutUpdated") {
        // Often several at once.
        if (!reload_.running()) {
            reload_.start(20ms);
        }
    } else if (signal.member() == "ItemsPropertiesUpdated") {
        change_entries(reader);
    }
}

void Menu::change_entries(Reader &reader) {
    // Only what is mentioned here has changed.
    const auto each = [&](const auto &change) {
        reader.array([&](Reader &) {
            reader.inside([&](Reader &) {
                std::int32_t id = 0;
                if (!reader.read(id)) {
                    return;
                }
                for (auto *level : open_) {
                    const auto found = std::ranges::find_if(
                        level->all, [&](const auto &entry) { return entry->number == id; });
                    if (found != level->all.end()) {
                        change((*found)->raw);
                        (*found)->update();
                        level->show();
                        return;
                    }
                }
            });
        });
    };
    each([&](Raw &raw) { read_properties(reader, properties, &raw, false); });
    each([&](Raw &raw) {
        reader.array([&](Reader &) {
            std::string_view name;
            reader.read(name);
            for (const auto &property : properties) {
                if (property.name == name) {
                    property.update(nullptr, &raw);
                }
            }
        });
    });
}

} // namespace minnow
