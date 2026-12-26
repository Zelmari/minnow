#include "service/notifications.hpp"

#include "base/picture.hpp"
#include "base/utf8.hpp"
#include "image/raw.hpp"
#include "service/log_problem.hpp"
#include "service/markup.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <malloc.h>
#include <ranges>
#include <tuple>
#include <utility>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr const char *server_name = "org.freedesktop.Notifications";
constexpr const char *server_path = "/org/freedesktop/Notifications";
constexpr const char *unknown_id = "org.freedesktop.Notifications.Error.UnknownId";
constexpr const char *default_action = "default";
constexpr const char *reply_action = "inline-reply";

constexpr std::size_t max_actions = 16;
constexpr std::size_t max_hint_bytes = 4096;
constexpr std::size_t max_reply = std::size_t{64} << 10;
constexpr std::size_t large_message = std::size_t{128} << 10;
constexpr auto slack = 50ms;

// The numbers of the specification for why a notification was closed.
enum Code : std::uint32_t {
    code_expired = 1,
    code_dismissed = 2,
    code_withdrawn = 3,
    code_other = 4
};

Loop::Duration to_duration(double seconds) {
    return std::chrono::duration_cast<Loop::Duration>(std::chrono::duration<double>(seconds));
}

// The name of an icon or sound, or the path of a file. Anything else becomes
// empty, also the names of pictures that other programs have sent us.
std::string resource(std::string_view text) {
    if (text.size() > limits::text || text.starts_with('-') || text.starts_with("memory:") ||
        (text.contains('/') && !text.starts_with('/') && !text.starts_with("file:///"))) {
        return {};
    }
    return clean_line(text, limits::text);
}

// Some programs write a whole path, or the name of the file.
std::string app_of(std::string_view entry) {
    entry.remove_prefix(entry.rfind('/') + 1);
    if (entry.ends_with(".desktop")) {
        entry.remove_suffix(std::string_view(".desktop").size());
    }
    return entry.size() > limits::app_id ? std::string() : clean_line(entry, limits::app_id);
}

// Scripts write numbers instead of true and false.
bool read_flag(Reader &value) {
    bool flag = false;
    std::int64_t number = 0;
    return value.read(flag) ? flag : value.read(number) && number != 0;
}

std::optional<image::RawImage> read_pixels(Reader &value) {
    image::RawImage raw;
    bool alpha = false;
    int bits = 0;
    int channels = 0;
    bool complete = false;
    value.inside([&](Reader &) {
        complete = value.read(raw.width) && value.read(raw.height) && value.read(raw.stride) &&
                   value.read(alpha) && value.read(bits) && value.read(channels) &&
                   value.read(raw.data);
    });
    if (!complete || bits != 8 || channels != (alpha ? 4 : 3)) {
        return std::nullopt;
    }
    raw.format = alpha ? image::RawImage::Format::rgba : image::RawImage::Format::rgb;
    return raw;
}

std::optional<Data> read_data(Reader &value) {
    switch (value.type()) {
    case 'b': {
        bool flag = false;
        return value.read(flag) ? std::optional(Data{flag}) : std::nullopt;
    }
    case 'd': {
        double number = 0;
        return value.read(number) ? std::optional(Data{number}) : std::nullopt;
    }
    case 's': {
        std::string_view text;
        return value.read(text) ? std::optional(Data{clean_text(text, max_hint_bytes)})
                                : std::nullopt;
    }
    default: {
        std::int64_t number = 0;
        return value.read(number) ? std::optional(Data{number}) : std::nullopt;
    }
    }
}

} // namespace

// What a program said, checked and cut.
struct Notifications::Content {
    std::string app_name;
    std::string app_id;
    std::string icon;
    // A path or the name of an icon, or of the picture below.
    std::string image;
    std::shared_ptr<const Picture> picture;
    std::string title;
    MarkedText body;
    std::string category;
    std::string reply_label;
    std::string reply_placeholder;
    std::string sound;
    // A new notification with the same tag replaces the one before.
    std::string tag;
    std::vector<api::NotificationAction> actions;
    Data::Table hints;
    std::optional<double> percent;
    api::Urgency urgency = api::Urgency::normal;
    bool can_activate = false;
    bool can_reply = false;
    bool silent = false;
    bool transient = false;
    bool resident = false;

    // What notifications of one app have in common.
    const std::string &app() const noexcept { return app_id.empty() ? app_name : app_id; }
    bool critical() const noexcept { return urgency == api::Urgency::critical; }
    bool wants_answer() const noexcept { return can_activate || can_reply || !actions.empty(); }

    void read_actions(Reader &reader);
    void read_hint(std::string_view name, Reader &value, Images &images);

  private:
    std::size_t hint_bytes_ = 0;
};

// Pictures in a message, best first. They are not decoded yet.
struct Notifications::Images {
    std::optional<image::RawImage> data;
    std::string path;
    std::optional<image::RawImage> old_data;

    std::size_t bytes() const noexcept {
        return (data ? data->data.size() : 0) + (old_data ? old_data->data.size() : 0);
    }
};

void Notifications::Content::read_actions(Reader &reader) {
    reader.array([&](Reader &) {
        std::string_view id;
        std::string_view label;
        if (!reader.read(id) || !reader.read(label)) {
            return;
        }
        if (id == default_action) {
            can_activate = true;
        } else if (id == reply_action) {
            can_reply = true;
            reply_label = clean_line(label, limits::name);
        } else if (actions.size() < max_actions && !id.empty() && id.size() <= limits::name &&
                   !std::ranges::contains(actions, id, &api::NotificationAction::id)) {
            actions.push_back({std::string(id), clean_line(label, limits::name), {}});
        }
    });
}

void Notifications::Content::read_hint(std::string_view name, Reader &value, Images &images) {
    std::string_view text;
    if (name == "urgency") {
        int level = 1;
        value.read(level);
        urgency = level == 0   ? api::Urgency::low
                  : level == 2 ? api::Urgency::critical
                               : api::Urgency::normal;
    } else if (name == "image-data" || (name == "image_data" && !images.data)) {
        images.data = read_pixels(value);
    } else if (name == "image-path" || (name == "image_path" && images.path.empty())) {
        value.read(text);
        images.path = resource(text);
    } else if (name == "icon_data") {
        images.old_data = read_pixels(value);
    } else if (name == "desktop-entry") {
        value.read(text);
        app_id = app_of(text);
    } else if (name == "category") {
        value.read(text);
        category = clean_line(text, limits::name);
    } else if (name == "value") {
        if (double number = 0; value.read(number)) {
            percent = std::clamp(number, 0.0, 100.0);
        }
    } else if (name == "transient") {
        transient = read_flag(value);
    } else if (name == "resident") {
        resident = read_flag(value);
    } else if (name == "suppress-sound") {
        silent = read_flag(value);
    } else if (name == "sound-file" || (name == "sound-name" && !sound.starts_with('/'))) {
        value.read(text);
        if (auto found = resource(text); !found.empty()) {
            // Programs that play sounds take a path, but no address.
            sound = found.starts_with("file://") ? found.substr(7) : std::move(found);
        }
    } else if (name == "action-icons") {
        if (read_flag(value)) {
            for (auto &action : actions) {
                action.icon = resource(action.id);
            }
        }
    } else if (name == "x-kde-reply-placeholder-text") {
        value.read(text);
        reply_placeholder = clean_line(text, limits::name);
    } else if (name == "x-canonical-private-synchronous" || name == "x-dunst-stack-tag") {
        value.read(text);
        tag = clean_line(text, limits::name);
    } else if (hint_bytes_ < max_hint_bytes && name.size() <= limits::name) {
        if (auto data = read_data(value)) {
            const auto *string = std::get_if<std::string>(&data->value);
            hint_bytes_ += sizeof(Data::Entry) + name.size() + (string ? string->size() : 0);
            if (hint_bytes_ <= max_hint_bytes) {
                hints.push_back({std::string(name), std::move(*data)});
            }
        }
    }
}

class Notifications::Item final : public api::Notification {
  public:
    Item(Notifications &server, std::uint32_t id) : number(id), server_(server) {}

    std::int64_t id() override { return number; }
    std::string app_name() override { return content.app_name; }
    std::string app_id() override { return content.app_id; }
    std::string icon() override { return content.icon; }
    std::string image() override { return content.image; }
    std::string title() override { return content.title; }
    std::string body() override { return content.body.text; }
    std::vector<api::NotificationText> body_parts() override;
    std::vector<std::string> links() override { return content.body.links; }
    api::Urgency urgency() override { return content.urgency; }
    std::string category() override { return content.category; }
    std::optional<double> percent() override { return content.percent; }
    std::int64_t time() override { return time_; }
    std::optional<double> timeout() override {
        return limit_ == Loop::Duration()
                   ? std::nullopt
                   : std::optional(std::chrono::duration<double>(limit_).count());
    }
    bool popup() override { return shown; }
    bool paused() override { return paused_; }
    std::vector<api::NotificationAction> actions() override { return content.actions; }
    bool can_activate() override { return content.can_activate; }
    bool can_reply() override { return content.can_reply; }
    std::string reply_label() override { return content.reply_label; }
    std::string reply_placeholder() override { return content.reply_placeholder; }
    std::optional<std::string> sound() override {
        return content.silent || content.sound.empty() ? std::nullopt
                                                       : std::optional(content.sound);
    }
    bool silent() override { return content.silent; }
    bool transient() override { return content.transient; }
    bool resident() override { return content.resident; }
    Data hints() override { return {content.hints}; }

    Result<void> set_popup(bool value) override {
        if (closed || value == shown) {
            return {};
        }
        if (value) {
            server_.show(*this);
        } else {
            server_.hide(*this);
        }
        return {};
    }
    Result<void> set_timeout(double value) override {
        set_field(*this, timeout_field, limit_, to_duration(value));
        restart_clock();
        update_clock();
        server_.rearm();
        return {};
    }
    Result<void> set_paused(bool value) override {
        set_field(*this, paused_field, paused_, value);
        server_.share_room();
        return {};
    }

    void activate() override {
        if (closed) {
            return;
        }
        if (content.can_activate) {
            choose(default_action);
        } else {
            done();
        }
    }
    Result<void> invoke(std::string_view id) override {
        if (closed) {
            return failure("The notification is gone");
        }
        const auto action = std::ranges::find(content.actions, id, &api::NotificationAction::id);
        if (action == content.actions.end() && !(id == default_action && content.can_activate)) {
            return failure("The notification has no action '" + cut(id, limits::name) + "'");
        }
        choose(std::string(id));
        return {};
    }
    Result<void> reply(std::string_view text) override {
        if (closed || !content.can_reply) {
            return failure("The notification does not take an answer");
        }
        if (text.size() > max_reply) {
            return failure("The answer is too long");
        }
        // The bus would end our connection for broken text.
        server_.send(*this, "NotificationReplied", "us", clean_text(text, 3 * max_reply).c_str());
        done();
        return {};
    }
    void dismiss() override {
        server_.close(*this, api::NotificationEnd::dismissed, code_dismissed);
    }

    // Stores new content and tells the readers of what is different.
    void set(Content next);
    void set_limit(Loop::Duration limit) {
        set_field(*this, timeout_field, limit_, limit);
        set_field(*this, time_field, time_,
                  std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    }
    // The room is shared after this.
    void set_shown(bool value) {
        set_field(*this, popup_field, shown, value);
        if (!value) {
            set_on_screen(false);
        }
        restart_clock();
    }
    void set_on_screen(bool value) {
        if (on_screen != value) {
            on_screen = value;
            server_.changed(Notifications::popups_field);
        }
        update_clock();
    }
    void restart_clock() {
        left_ = limit_;
        due_.reset();
    }
    // Starts or stops the time limit, whichever is right now.
    void update_clock() {
        const bool runs = on_screen && !paused_ && !server_.paused_ && limit_ != Loop::Duration();
        const auto now = Loop::Clock::now();
        if (runs && !due_) {
            due_ = now + left_;
        } else if (!runs && due_) {
            left_ = std::max(*due_ - now, to_duration(server_.resume_timeout_));
            due_.reset();
        }
    }
    // When it leaves the screen, unless that is open.
    const std::optional<Loop::Clock::time_point> &due() const noexcept { return due_; }

    // Nobody would hear of a click any more.
    void sender_gone() {
        if (!content.actions.empty()) {
            content.actions.clear();
            changed(actions_field);
        }
        set_field(*this, can_activate_field, content.can_activate, false);
        set_field(*this, can_reply_field, content.can_reply, false);
    }
    void drop_picture() {
        content.picture = nullptr;
        set_field(*this, image_field, content.image, {});
    }

    const std::uint32_t number;
    Content content;
    std::string sender;
    // Whether it is a popup. It waits if it is not on the screen.
    bool shown = false;
    bool on_screen = false;
    bool closed = false;
    // The user is busy with it.
    bool held() const noexcept { return on_screen && paused_; }

  private:
    void choose(const std::string &action) {
        if (const auto token = server_.activation_token ? server_.activation_token() : "";
            !token.empty()) {
            server_.send(*this, "ActivationToken", "us", token.c_str());
        }
        server_.send(*this, "ActionInvoked", "us", action.c_str());
        done();
    }
    void done() {
        if (!content.resident) {
            dismiss();
        }
    }

    Notifications &server_;
    std::int64_t time_ = 0;
    // Zero if it has none.
    Loop::Duration limit_{};
    // What is left of it while its time stands still.
    Loop::Duration left_{};
    std::optional<Loop::Clock::time_point> due_;
    bool paused_ = false;
};

// A program that waits for the user to choose something.
struct Notifications::Sender {
    std::string name;
    bool needed;
    std::optional<NameWatch> watch;
};

std::vector<api::NotificationText> Notifications::Item::body_parts() {
    const auto &[text, marks, links] = content.body;
    std::vector<api::NotificationText> parts;
    std::size_t end = 0;
    const auto add_plain = [&](std::size_t until) {
        if (end < until) {
            parts.push_back({.text = text.substr(end, until - end)});
        }
    };
    for (const auto &mark : marks) {
        add_plain(mark.begin);
        const auto has = [&](MarkedText::Style style) {
            return (mark.style & style) != 0 ? std::optional(true) : std::nullopt;
        };
        parts.push_back({.text = text.substr(mark.begin, mark.end - std::size_t{mark.begin}),
                         .weight = has(MarkedText::bold) ? std::optional(700) : std::nullopt,
                         .italic = has(MarkedText::italic),
                         .underline = has(MarkedText::underline),
                         .link = mark.link == 0
                                     ? std::nullopt
                                     : std::optional(links[mark.link - std::size_t{1}])});
        end = mark.end;
    }
    add_plain(text.size());
    return parts;
}

void Notifications::Item::set(Content next) {
    const auto update = [&](Source::Field field, auto Content::*member) {
        set_field(*this, field, content.*member, std::move(next.*member));
    };
    if (content.app() != next.app() || content.app_name != next.app_name ||
        content.icon != next.icon) {
        server_.changed(groups_field);
    }
    update(app_name_field, &Content::app_name);
    update(app_id_field, &Content::app_id);
    update(icon_field, &Content::icon);
    update(image_field, &Content::image);
    update(title_field, &Content::title);
    if (content.body != next.body) {
        content.body = std::move(next.body);
        changed(body_field);
        changed(body_parts_field);
        changed(links_field);
    }
    update(urgency_field, &Content::urgency);
    update(category_field, &Content::category);
    update(percent_field, &Content::percent);
    update(can_activate_field, &Content::can_activate);
    update(can_reply_field, &Content::can_reply);
    update(reply_label_field, &Content::reply_label);
    update(reply_placeholder_field, &Content::reply_placeholder);
    if (content.sound != next.sound || content.silent != next.silent) {
        content.sound = std::move(next.sound);
        content.silent = next.silent;
        changed(sound_field);
        changed(silent_field);
    }
    update(transient_field, &Content::transient);
    update(resident_field, &Content::resident);
    if (!std::ranges::equal(content.actions, next.actions, [](const auto &one, const auto &other) {
            return one.id == other.id && one.label == other.label && one.icon == other.icon;
        })) {
        content.actions = std::move(next.actions);
        changed(actions_field);
    }
    update(hints_field, &Content::hints);
    content.picture = std::move(next.picture);
    content.tag = std::move(next.tag);
}

Notifications::Notifications(Bus &session)
    : bus_(session), expiry_(session.loop(), [this] { expire(); }),
      clean_up_(session.loop(), [this] { clean_up(); }) {}

Notifications::~Notifications() {
    close_everything();
}

void Notifications::start() {
    static const sd_bus_vtable table[] = {Bus::Table::start(),
                                          Bus::Table::method("Notify", "susssasa{sv}i", "u"),
                                          Bus::Table::method("CloseNotification", "u", ""),
                                          Bus::Table::method("GetCapabilities", "", "as"),
                                          Bus::Table::method("GetServerInformation", "", "ssss"),
                                          Bus::Table::signal("NotificationClosed", "uu"),
                                          Bus::Table::signal("ActionInvoked", "us"),
                                          Bus::Table::signal("ActivationToken", "us"),
                                          Bus::Table::signal("NotificationReplied", "us"),
                                          Bus::Table::end()};
    // First the object, so nobody finds the name without it.
    object_ = bus_.serve(server_path, server_name,
                         {.table = table,
                          .call = [this](const Message &call) { receive(call); },
                          .property = nullptr});
    name_.emplace(bus_, server_name, [this](bool) { owner_changed(); });
    owner_watch_.emplace(bus_, server_name, false, [this](const std::string &owner) {
        owner_ = owner;
        owner_changed();
    });
}

void Notifications::stop() noexcept {
    close_everything();
    owner_watch_.reset();
    name_.reset();
    object_.reset();
    question_.reset();
    owner_.clear();
    blocked_by_.reset();
    available_ = false;
}

void Notifications::close_everything() noexcept {
    expiry_.stop();
    clean_up_.stop();
    senders_.clear();
    // Programs can only be told as long as we are the server.
    for (const auto &item : items_) {
        if (auto signal = bus_.connected()
                              ? bus_.signal(server_path, server_name, "NotificationClosed")
                              : Message()) {
            sd_bus_message_set_destination(signal.get(), item->sender.c_str());
            bus_.send(signal.add("uu", item->number, code_other));
        }
    }
    items_.clear();
    closed_.clear();
    waiting_ = 0;
}

void Notifications::owner_changed() {
    const bool ours = name_ && name_->owned();
    set_field(*this, available_field, available_, ours);
    question_.reset();
    if (ours || owner_.empty()) {
        set_field(*this, blocked_by_field, blocked_by_, std::nullopt);
        return;
    }
    question_ = bus_.call(
        bus_.method(owner_, server_path, server_name, "GetServerInformation"), Bus::patient,
        [this](const Bus::Reply &reply) {
            std::string_view text;
            if (reply) {
                reply->read().read(text);
            }
            auto name = clean_line(text, limits::name);
            if (blocked_by_ == name) {
                return;
            }
            if (on_problem) {
                on_problem({"Notifications go to " + (name.empty() ? "another program" : name) +
                                ", because it was there first. Minnow takes over when it ends.",
                            0});
            }
            set_field(*this, blocked_by_field, blocked_by_, std::move(name));
        });
}

void Notifications::receive(const Message &call) {
    const auto member = call.member();
    if (member == "Notify") {
        notify(call);
    } else if (member == "CloseNotification") {
        std::uint32_t id = 0;
        call.read().read(id);
        auto *item = find(id);
        if (!item) {
            bus_.refuse(call, unknown_id, "");
            return;
        }
        bus_.send(Bus::answer(call));
        close(*item, api::NotificationEnd::withdrawn, code_withdrawn);
    } else if (member == "GetCapabilities") {
        auto reply = Bus::answer(call);
        reply.open('a', "s");
        for (const char *name : capabilities()) {
            reply.add("s", name);
        }
        bus_.send(reply.close());
    } else {
        bus_.send(Bus::answer(call).add("ssss", "Minnow", "Minnow", MINNOW_VERSION, "1.3"));
    }
}

std::vector<const char *> Notifications::capabilities() const {
    std::vector<const char *> names = {"actions", "action-icons", "body", "body-markup",
                                       "icon-static"};
    if (history_limit_ > 0) {
        names.push_back("persistence");
    }
    if (shows_links_) {
        names.push_back("body-hyperlinks");
    }
    if (takes_replies_) {
        names.push_back(reply_action);
    }
    if (plays_sounds_) {
        names.push_back("sound");
    }
    return names;
}

void Notifications::notify(const Message &call) {
    auto reader = call.read();
    Content content;
    Images images;
    std::string_view app_name;
    std::string_view icon;
    std::string_view title;
    std::string_view body;
    std::uint32_t id = 0;
    std::int32_t milliseconds = -1;
    if (!reader.read(app_name) || !reader.read(id) || !reader.read(icon) || !reader.read(title) ||
        !reader.read(body)) {
        bus_.refuse(call, SD_BUS_ERROR_INVALID_ARGS, "The text is not valid");
        return;
    }
    content.app_name = clean_line(app_name, limits::name);
    content.title = clean_line(title, limits::notification_title);
    content.body = read_markup(body, limits::notification_body);
    content.read_actions(reader);
    reader.dictionary(
        [&](std::string_view name, Reader &value) { content.read_hint(name, value, images); });
    reader.read(milliseconds);
    content.icon = resource(icon);
    if (content.icon.empty()) {
        // Icons usually have the name of the app.
        content.icon = resource(content.app_id);
    }

    auto *item = id != 0 ? find(id) : find_tag(content);
    const bool added = item == nullptr;
    if (added) {
        // The specification wants an unknown number back as it is.
        items_.push_back(std::make_unique<Item>(*this, id != 0 ? id : free_id()));
        item = items_.back().get();
    } else if (!item->shown) {
        // It is news again.
        const auto place = std::ranges::find(items_, item, &std::unique_ptr<Item>::get);
        std::rotate(place, place + 1, items_.end());
    }
    if (added || !item->shown) {
        changed(all_field);
        changed(groups_field);
    }
    bus_.send(Bus::answer(call).add("u", item->number));

    content.picture = keep_picture(images);
    if (content.picture) {
        content.image = content.picture->name();
    } else {
        content.image = std::move(images.path);
    }
    item->sender = call.sender();
    item->set(std::move(content));
    item->set_limit(milliseconds > 0 ? std::chrono::milliseconds(milliseconds)
                    : milliseconds == 0 || item->content.critical() ? Loop::Duration()
                                                                    : to_duration(timeout_));
    const bool popup = !do_not_disturb_ || item->content.critical();
    if (popup) {
        show(*item);
    }
    // Handlers of the config may have closed it, here and below.
    if (!item->closed) {
        (added ? on_added : on_changed).emit(item);
    }
    // Or shown it in spite of everything.
    if (!item->closed && !(popup || item->shown)) {
        hide(*item);
    }
    trim();
    trim_pictures();
    watch_senders();
    if (images.bytes() + title.size() + body.size() > large_message) {
        // The message itself goes away right after this.
        give_back_memory_ = true;
        clean_up_.start({});
    }
}

void Notifications::clean_up() {
    closed_.clear();
    if (std::exchange(give_back_memory_, false)) {
        // The allocator would keep some of it, up to 32 MiB after large pictures.
        malloc_trim(0);
    }
}

std::shared_ptr<const Picture> Notifications::keep_picture(const Images &images) const {
    for (const auto &raw : {images.data, images.path.empty() ? images.old_data : std::nullopt}) {
        if (!raw) {
            continue;
        }
        const int side = static_cast<int>(image_size_);
        const auto decoded = image::from_raw(*raw, {.width = side, .height = side});
        if (!decoded) {
            continue;
        }
        Pixels pixels{decoded->width(),
                      decoded->height(),
                      {decoded->data(), decoded->data() + decoded->size()}};
        // Chat programs send the same face with every message.
        for (const auto &item : items_) {
            if (const auto &known = item->content.picture;
                known && *known->content().pixels == pixels) {
                return known;
            }
        }
        return Picture::create({.pixels = std::make_shared<const Pixels>(std::move(pixels))});
    }
    return nullptr;
}

std::uint32_t Notifications::free_id() noexcept {
    if (last_id_ == 0) {
        // Programs may remember numbers from before a restart, so never begin
        // with the same ones again.
        last_id_ = static_cast<std::uint32_t>(
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    }
    do {
        ++last_id_;
    } while (last_id_ == 0 || find(last_id_));
    return last_id_;
}

Notifications::Item *Notifications::find(std::uint32_t id) const noexcept {
    const auto found =
        std::ranges::find_if(items_, [&](const auto &item) { return item->number == id; });
    return found == items_.end() ? nullptr : found->get();
}

Notifications::Item *Notifications::find_tag(const Content &content) const noexcept {
    const auto found = std::ranges::find_if(items_, [&](const auto &item) {
        return !content.tag.empty() && item->content.tag == content.tag &&
               item->content.app() == content.app();
    });
    return found == items_.end() ? nullptr : found->get();
}

void Notifications::show(Item &item) {
    item.set_shown(true);
    while (std::cmp_greater(std::ranges::count(items_, true, &Item::shown), max_popups)) {
        hide(*least_important(true));
    }
    share_room();
}

void Notifications::hide(Item &item) {
    if (item.shown) {
        item.set_shown(false);
        share_room();
    }
    if (item.content.transient) {
        close(item, api::NotificationEnd::expired, code_expired);
    } else {
        trim();
    }
}

void Notifications::close(Item &item, api::NotificationEnd reason, std::uint32_t code) {
    if (item.closed) {
        return;
    }
    item.closed = true;
    const auto place = std::ranges::find(items_, &item, &std::unique_ptr<Item>::get);
    closed_.push_back(std::move(*place));
    items_.erase(place);
    clean_up_.start({});
    item.set_on_screen(false);
    changed(all_field);
    changed(groups_field);
    if (auto signal = bus_.signal(server_path, server_name, "NotificationClosed")) {
        sd_bus_message_set_destination(signal.get(), item.sender.c_str());
        bus_.send(signal.add("uu", item.number, code));
    }
    watch_senders();
    share_room();
    on_closed.emit(&item, reason);
}

void Notifications::share_room() {
    std::vector<Item *> popups;
    for (const auto &item : items_) {
        if (item->shown) {
            popups.push_back(item.get());
        }
    }
    const auto room = std::min(popups.size(), static_cast<std::size_t>(popup_limit_));
    // Of those that are equal, the oldest comes first.
    std::ranges::stable_sort(popups, {}, [](const Item *item) {
        return std::tuple(!item->held(), !item->content.critical(), !item->on_screen);
    });
    for (std::size_t i = 0; i < popups.size(); ++i) {
        popups[i]->set_on_screen(i < room);
    }
    set_field(*this, waiting_field, waiting_, static_cast<std::int64_t>(popups.size() - room));
    rearm();
}

Notifications::Item *Notifications::least_important(bool popups) const {
    const auto each = [&](const auto &use) {
        for (const auto &item : items_) {
            if (item->shown == popups) {
                use(*item);
            }
        }
    };
    // What more than half of them have in common, if anything.
    const auto majority = [&](const auto &key) {
        const std::string *candidate = nullptr;
        std::size_t votes = 0;
        std::size_t count = 0;
        each([&](const Item &item) {
            if (votes == 0) {
                candidate = &key(item);
            }
            votes = *candidate == key(item) ? votes + 1 : votes - 1;
            ++count;
        });
        std::size_t same = 0;
        each([&](const Item &item) { same += key(item) == *candidate ? 1 : 0; });
        return same * 2 > count ? candidate : nullptr;
    };
    const auto by_sender = [](const Item &item) -> const std::string & { return item.sender; };
    const auto by_app = [](const Item &item) -> const std::string & { return item.content.app(); };
    // One program that sends far too much must not push out all the others, so
    // then one of its own goes. It may use a new name or a new connection each
    // time, and many apps may share a connection. Two majorities always have
    // something in common.
    const auto *sender = majority(by_sender);
    const auto *app = majority(by_app);
    // Those that wait go before what the user is looking at. If there is room for
    // all of them, only the newest is not on the screen yet.
    const bool some_wait = std::cmp_less(popup_limit_, max_popups);
    const auto rank = [&](const Item &item) {
        return std::tuple(item.held(), item.content.urgency, some_wait && item.on_screen);
    };
    Item *least = nullptr;
    each([&](Item &item) {
        if ((!sender || by_sender(item) == *sender) && (!app || by_app(item) == *app) &&
            (!least || rank(item) < rank(*least))) {
            least = &item;
        }
    });
    return least;
}

void Notifications::trim() {
    while (std::ranges::count(items_, false, &Item::shown) > history_limit_) {
        close(*least_important(false), api::NotificationEnd::expired, code_expired);
    }
}

void Notifications::trim_pictures() {
    for (;;) {
        std::vector<const Picture *> pictures;
        Item *oldest = nullptr;
        for (const auto &item : items_) {
            if (const auto *picture = item->content.picture.get()) {
                if (!std::ranges::contains(pictures, picture)) {
                    pictures.push_back(picture);
                }
                if (!oldest || (oldest->shown && !item->shown)) {
                    oldest = item.get();
                }
            }
        }
        std::size_t bytes = 0;
        for (const auto *picture : pictures) {
            bytes += picture->content().pixels->data.size() * sizeof(std::uint32_t);
        }
        if (bytes <= max_picture_bytes) {
            return;
        }
        oldest->drop_picture();
    }
}

void Notifications::expire() {
    const auto now = Loop::Clock::now();
    const auto is_due = [&](const auto &item) { return item->due() && *item->due() <= now; };
    for (;;) {
        const auto found = std::ranges::find_if(items_, is_due);
        if (found == items_.end()) {
            break;
        }
        hide(**found);
    }
    rearm();
}

void Notifications::rearm() {
    std::optional<Loop::Clock::time_point> next;
    for (const auto &item : items_) {
        if (item->due() && (!next || *item->due() < *next)) {
            next = item->due();
        }
    }
    if (next) {
        expiry_.start(std::max<Loop::Duration>(*next - Loop::Clock::now(), {}), slack);
    } else {
        expiry_.stop();
    }
}

void Notifications::watch_senders() {
    for (const auto &sender : senders_) {
        sender->needed = false;
    }
    for (const auto &item : items_) {
        if (!item->content.wants_answer()) {
            continue;
        }
        const auto found = std::ranges::find_if(
            senders_, [&](const auto &sender) { return sender->name == item->sender; });
        if (found != senders_.end()) {
            (*found)->needed = true;
            continue;
        }
        auto &sender = *senders_.emplace_back(std::make_unique<Sender>(item->sender, true));
        sender.watch.emplace(bus_, sender.name, false,
                             [this, name = sender.name](const std::string &owner) {
                                 if (!owner.empty()) {
                                     return;
                                 }
                                 for (const auto &item : items_) {
                                     if (item->sender == name) {
                                         item->sender_gone();
                                     }
                                 }
                                 watch_senders();
                             });
    }
    std::erase_if(senders_, [](const auto &sender) { return !sender->needed; });
}

void Notifications::send(const Item &item, const char *signal, const char *types,
                         const char *text) const {
    // Only to the program itself, because answers are nobody else's business.
    if (auto message = bus_.signal(server_path, server_name, signal)) {
        sd_bus_message_set_destination(message.get(), item.sender.c_str());
        bus_.send(message.add(types, item.number, text));
    }
}

std::vector<api::Notification *> Notifications::popups() {
    std::vector<api::Notification *> result;
    for (const auto &item : std::views::reverse(items_)) {
        if (item->on_screen) {
            result.push_back(item.get());
        }
    }
    return result;
}

std::vector<api::Notification *> Notifications::all() {
    std::vector<api::Notification *> result;
    for (const auto &item : std::views::reverse(items_)) {
        result.push_back(item.get());
    }
    return result;
}

std::vector<api::NotificationGroup> Notifications::groups() {
    std::vector<api::NotificationGroup> result;
    for (const auto &item : std::views::reverse(items_)) {
        const auto &content = item->content;
        auto group = std::ranges::find(result, content.app(), &api::NotificationGroup::id);
        if (group == result.end()) {
            result.push_back({.id = content.app(), .name = content.app_name, .icon = content.icon});
            group = result.end() - 1;
        }
        group->notifications.push_back(item.get());
    }
    return result;
}

Result<void> Notifications::set_do_not_disturb(bool value) {
    set_field(*this, do_not_disturb_field, do_not_disturb_, value);
    const auto disturbs = [](const auto &item) { return item->shown && !item->content.critical(); };
    while (value) {
        const auto found = std::ranges::find_if(items_, disturbs);
        if (found == items_.end()) {
            break;
        }
        hide(**found);
    }
    return {};
}

Result<void> Notifications::set_paused(bool value) {
    set_field(*this, paused_field, paused_, value);
    share_room();
    return {};
}

Result<void> Notifications::set_popup_limit(std::int64_t value) {
    set_field(*this, popup_limit_field, popup_limit_, value);
    share_room();
    return {};
}

Result<void> Notifications::set_resume_timeout(double value) {
    set_field(*this, resume_timeout_field, resume_timeout_, value);
    return {};
}

Result<void> Notifications::set_timeout(double value) {
    set_field(*this, timeout_field, timeout_, value);
    return {};
}

Result<void> Notifications::set_history_limit(std::int64_t value) {
    set_field(*this, history_limit_field, history_limit_, value);
    trim();
    return {};
}

Result<void> Notifications::set_image_size(std::int64_t value) {
    set_field(*this, image_size_field, image_size_, value);
    return {};
}

Result<void> Notifications::set_shows_links(bool value) {
    set_field(*this, shows_links_field, shows_links_, value);
    return {};
}

Result<void> Notifications::set_takes_replies(bool value) {
    set_field(*this, takes_replies_field, takes_replies_, value);
    return {};
}

Result<void> Notifications::set_plays_sounds(bool value) {
    set_field(*this, plays_sounds_field, plays_sounds_, value);
    return {};
}

void Notifications::dismiss_all() {
    give_back_memory_ |= !items_.empty();
    while (!items_.empty()) {
        close(*items_.back(), api::NotificationEnd::dismissed, code_dismissed);
    }
}

namespace {

struct SharedBus {
    std::shared_ptr<Bus> bus;
};
class NotificationsModule final : SharedBus, public Notifications {
  public:
    explicit NotificationsModule(Loop &loop)
        : SharedBus{Bus::shared(loop, Bus::Kind::session)}, Notifications(*bus) {
        on_problem = log_problem;
    }
};

} // namespace

std::unique_ptr<api::Notifications> api::Notifications::create(Loop &loop) {
    return std::make_unique<NotificationsModule>(loop);
}

} // namespace minnow
