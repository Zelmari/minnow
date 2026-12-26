#pragma once

#include "api/notifications.hpp"
#include "service/bus_properties.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace minnow {

class Picture;

// The notification server, org.freedesktop.Notifications, version 1.3 of its
// specification. It waits if another program is the server.
//
// A notification exists from its arrival until the user or its program removes
// it, or there are too many. While it is a popup it may have a time limit. After
// that it stays in the list, and its program can still change it and hears of
// clicks. So it is not closed when its time is over, only when it leaves the
// list: we announce "persistence", which promises that notifications are kept
// until the user or the program removes them, and a closed one could not be
// clicked any more. Without a list, or if it is transient, both happen at once.
// "notify-send --wait" without a time ends at the same moment.
// Everything a program sends is limited: see the constants here and in
// the source file.
class Notifications : public api::Notifications {
  public:
    explicit Notifications(Bus &session);
    ~Notifications() override;

    bool available() override { return available_; }
    std::optional<std::string> blocked_by() override { return blocked_by_; }
    std::vector<api::Notification *> popups() override;
    std::vector<api::Notification *> all() override;
    std::vector<api::NotificationGroup> groups() override;

    // Settings stay when the service stops, because a config sets them once.
    bool do_not_disturb() override { return do_not_disturb_; }
    Result<void> set_do_not_disturb(bool value) override;
    bool paused() override { return paused_; }
    Result<void> set_paused(bool value) override;
    std::int64_t popup_limit() override { return popup_limit_; }
    Result<void> set_popup_limit(std::int64_t value) override;
    std::int64_t waiting() override { return waiting_; }
    double timeout() override { return timeout_; }
    Result<void> set_timeout(double value) override;
    double resume_timeout() override { return resume_timeout_; }
    Result<void> set_resume_timeout(double value) override;
    std::int64_t history_limit() override { return history_limit_; }
    Result<void> set_history_limit(std::int64_t value) override;
    std::int64_t image_size() override { return image_size_; }
    Result<void> set_image_size(std::int64_t value) override;
    bool shows_links() override { return shows_links_; }
    Result<void> set_shows_links(bool value) override;
    bool takes_replies() override { return takes_replies_; }
    Result<void> set_takes_replies(bool value) override;
    bool plays_sounds() override { return plays_sounds_; }
    Result<void> set_plays_sounds(bool value) override;

    void dismiss_all() override;

    // Returns a token that lets the program bring its window to the front, or
    // an empty text. Asked for each click.
    std::function<std::string()> activation_token;
    // Hears once when another program is the server.
    std::function<void(const Error &)> on_problem;

    // More popups than this go into the list, with those that wait for room.
    static constexpr std::size_t max_popups = 100; // as in popup_limit
    // Of all pictures that were sent as pixels. The oldest lose theirs first.
    static constexpr std::size_t max_picture_bytes = std::size_t{4} << 20;

  private:
    struct Content;
    struct Images;
    class Item;
    struct Sender;

    void start() override;
    void stop() noexcept override;
    void close_everything() noexcept;
    void owner_changed();
    void receive(const Message &call);
    void notify(const Message &call);
    std::vector<const char *> capabilities() const;
    std::shared_ptr<const Picture> keep_picture(const Images &images) const;
    std::uint32_t free_id() noexcept;
    Item *find(std::uint32_t id) const noexcept;
    Item *find_tag(const Content &content) const noexcept;

    // Makes it a popup. Its time starts from the beginning when there is room.
    void show(Item &item);
    // Takes a popup off the screen. It may be gone after that.
    void hide(Item &item);
    // Decides which popups are on the screen and which wait. Time runs only for
    // the first. Call it after everything that could change this.
    void share_room();
    void close(Item &item, api::NotificationEnd reason, std::uint32_t code);
    // Keeps the lists and pictures within their limits.
    void trim();
    Item *least_important(bool popups) const;
    void trim_pictures();
    void expire();
    // Sets the timer for the next popup whose time ends.
    void rearm();
    // Watches the programs that wait for an answer of the user.
    void watch_senders();
    void clean_up();
    void send(const Item &item, const char *signal, const char *types, const char *text) const;

    Bus &bus_;
    // Oldest first.
    std::vector<std::unique_ptr<Item>> items_;
    // Closed, but maybe still in use further up in the stack.
    std::vector<std::unique_ptr<Item>> closed_;
    bool give_back_memory_ = false;
    std::vector<std::unique_ptr<Sender>> senders_;
    std::uint32_t last_id_ = 0;
    std::string owner_;
    std::optional<std::string> blocked_by_;
    double timeout_ = timeout_default;
    double resume_timeout_ = resume_timeout_default;
    std::int64_t popup_limit_ = popup_limit_default;
    std::int64_t waiting_ = 0;
    std::int64_t history_limit_ = history_limit_default;
    std::int64_t image_size_ = image_size_default;
    bool available_ = false;
    bool do_not_disturb_ = false;
    bool paused_ = paused_default;
    bool shows_links_ = shows_links_default;
    bool takes_replies_ = takes_replies_default;
    bool plays_sounds_ = plays_sounds_default;
    Bus::Handle object_;
    std::optional<NameClaim> name_;
    std::optional<NameWatch> owner_watch_;
    Bus::Handle question_;
    Loop::Timer expiry_;
    Loop::Timer clean_up_;
};

} // namespace minnow
