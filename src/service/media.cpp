#include "service/media.hpp"

#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <tuple>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr const char *prefix = "org.mpris.MediaPlayer2";
constexpr const char *path = "/org/mpris/MediaPlayer2";
constexpr const char *root_interface = "org.mpris.MediaPlayer2";
constexpr const char *player_interface = "org.mpris.MediaPlayer2.Player";
constexpr std::size_t max_players = 32;
// Players correct their position a moment after they say that it changed.
constexpr auto settle_time = 150ms;
constexpr auto collect_time = 40ms;
// No track is longer than a year.
constexpr double max_length = 366.0 * 24 * 3600;
// What players can do. Other rates are mistakes and count as 1.
constexpr double min_rate = 0.01;
constexpr double max_rate = 100;

using Clock = Loop::Clock;

struct RawRoot {
    std::string identity;
    std::string desktop_entry;
};
constexpr Property root_properties[] = {
    property<&RawRoot::identity>("Identity"),
    property<&RawRoot::desktop_entry>("DesktopEntry"),
};

struct Metadata {
    std::string track_id;
    std::string url;
    std::string title;
    std::string artist;
    std::string album;
    std::string art_url;
    std::optional<double> length;
    bool operator==(const Metadata &) const = default;
};

std::optional<double> seconds(double microseconds) {
    const double result = microseconds / 1e6;
    return result > 0 && result < max_length ? std::optional(result) : std::nullopt;
}

// Players disagree about types: numbers of any kind, and even text.
std::optional<double> read_length(Reader &value) {
    double number = 0;
    if (value.read(number)) {
        return seconds(number);
    }
    std::string_view text;
    std::int64_t whole = 0;
    if (value.read(text) &&
        std::from_chars(text.data(), text.data() + text.size(), whole).ec == std::errc()) {
        return seconds(static_cast<double>(whole));
    }
    return std::nullopt;
}

std::string read_artists(Reader &value) {
    std::vector<std::string> artists;
    std::string text;
    if (!value.read(artists)) {
        value.read(text);
    }
    for (const auto &artist : artists) {
        if (!artist.empty() && text.size() < limits::text) {
            text += (text.empty() ? "" : ", ") + artist;
        }
    }
    return text;
}

struct RawPlayer {
    std::string status;
    std::string loop;
    Metadata metadata;
    double rate = 1;
    std::optional<double> volume;
    std::optional<bool> shuffle;
    bool can_play = false;
    bool can_pause = false;
    bool can_next = false;
    bool can_previous = false;
    bool can_seek = false;
    bool can_control = true;
};

bool read_metadata(Reader *value, void *object) {
    Metadata next;
    if (value) {
        value->dictionary([&](std::string_view key, Reader &) {
            std::string text;
            if (key == "mpris:trackid") {
                value->read(next.track_id);
            } else if (key == "mpris:length") {
                next.length = read_length(*value);
            } else if (key == "xesam:artist") {
                next.artist = cut(read_artists(*value), limits::text);
            } else if (key == "xesam:title") {
                value->read(next.title);
            } else if (key == "xesam:album") {
                value->read(next.album);
            } else if (key == "xesam:url") {
                value->read(next.url);
            } else if (key == "mpris:artUrl") {
                // Some send the whole picture. Half an address is useless.
                if (std::string_view url; value->read(url) && url.size() <= limits::text) {
                    next.art_url = url;
                }
            }
        });
    }
    auto &metadata = static_cast<RawPlayer *>(object)->metadata;
    return std::exchange(metadata, next) != next;
}

constexpr Property player_properties[] = {
    property<&RawPlayer::status>("PlaybackStatus"),
    property<&RawPlayer::loop>("LoopStatus"),
    {"Metadata", read_metadata},
    property<&RawPlayer::rate>("Rate"),
    property<&RawPlayer::volume>("Volume"),
    property<&RawPlayer::shuffle>("Shuffle"),
    property<&RawPlayer::can_play>("CanPlay"),
    property<&RawPlayer::can_pause>("CanPause"),
    property<&RawPlayer::can_next>("CanGoNext"),
    property<&RawPlayer::can_previous>("CanGoPrevious"),
    property<&RawPlayer::can_seek>("CanSeek"),
    property<&RawPlayer::can_control>("CanControl"),
};

PlayStatus status_of(const std::string &text) {
    return text == "Playing"  ? PlayStatus::playing
           : text == "Paused" ? PlayStatus::paused
                              : PlayStatus::stopped;
}

std::optional<Repeat> repeat_of(const std::string &text) {
    return text == "None"       ? std::optional(Repeat::none)
           : text == "Track"    ? std::optional(Repeat::track)
           : text == "Playlist" ? std::optional(Repeat::all)
                                : std::nullopt;
}

std::int64_t microseconds(double seconds) {
    return std::llround(std::clamp(seconds, -max_length, max_length) * 1e6);
}

} // namespace

std::string_view to_string(PlayStatus status) noexcept {
    constexpr std::array<std::string_view, 3> names = {"stopped", "paused", "playing"};
    return names.at(static_cast<std::size_t>(status));
}

std::string_view to_string(Repeat repeat) noexcept {
    constexpr std::array<std::string_view, 3> names = {"none", "track", "all"};
    return names.at(static_cast<std::size_t>(repeat));
}

struct Media::Player {
    Player(Media &owner, std::string_view bus_name, std::string_view unique_name)
        : media(owner), name(bus_name), again(owner.bus_.loop(), [this] { ask_position(); }),
          root(owner.bus_, {std::string(unique_name), path, root_interface}, root_properties,
               &raw_root, [this] { media.update_soon(); }),
          player(owner.bus_, {std::string(unique_name), path, player_interface}, player_properties,
                 &raw, [this] { changed(); }),
          seeked(owner.bus_.match({.sender = std::string(unique_name),
                                   .path = path,
                                   .interface = player_interface,
                                   .member = "Seeked"},
                                  [this](const Message &signal) {
                                      if (double value = 0; signal.read().read(value)) {
                                          move_to(value / 1e6);
                                      }
                                  })) {}
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    double position() const {
        double now = base;
        if (shown.status == PlayStatus::playing) {
            now += std::chrono::duration<double>(Clock::now() - since).count() * shown.rate;
        }
        return std::clamp(now, 0.0, shown.length.value_or(max_length));
    }

    void move_to(double seconds) {
        base = std::clamp(seconds, 0.0, max_length);
        since = Clock::now();
        if (media.on_position) {
            media.on_position();
        }
    }

    void ask_position() {
        const auto track = shown.track;
        question = media.bus_.call(
            media.bus_.method(player.target().owner, path, "org.freedesktop.DBus.Properties", "Get")
                .add("ss", player_interface, "Position"),
            Bus::patient, [this, track](const Bus::Reply &reply) {
                std::optional<double> value;
                if (reply) {
                    auto reader = reply->read();
                    reader.inside([&](Reader &) { reader.read(value); });
                }
                // Some players always say 0. Ours is better then.
                constexpr double plausible = 2;
                if (value && track == shown.track &&
                    (*value != 0 || seeking || position() < plausible)) {
                    move_to(*value / 1e6);
                }
                seeking = false;
            });
    }

    // Values of the player interface have arrived.
    void changed() {
        if (!player.loaded()) {
            return;
        }
        // What has passed until now happened under the old status and rate.
        const double now = position();
        const auto status = status_of(raw.status);
        const bool first = !ready;
        const bool new_track = first || raw.metadata.track_id != track_id ||
                               raw.metadata.url != url || raw.metadata.title != shown.title;
        const bool moved = first || new_track || status != shown.status || raw.rate != shown.rate;
        const bool only_track = !first && status == shown.status;
        if (first || new_track || status != shown.status) {
            active_at = ++media.activity_;
        }
        ready = true;
        if (new_track) {
            ++shown.track;
            track_id = raw.metadata.track_id;
            url = raw.metadata.url;
        }
        base = new_track ? 0 : now;
        since = Clock::now();
        shown.status = status;
        shown.title = raw.metadata.title;
        shown.artist = raw.metadata.artist;
        shown.album = raw.metadata.album;
        shown.art_url = raw.metadata.art_url;
        shown.length = raw.metadata.length;
        shown.rate = raw.rate >= min_rate && raw.rate <= max_rate ? raw.rate : 1;
        shown.volume = raw.volume ? std::optional(static_cast<int>(
                                        std::lround(std::clamp(*raw.volume, 0.0, 10.0) * 100)))
                                  : std::nullopt;
        shown.shuffle = raw.shuffle;
        shown.repeat = repeat_of(raw.loop);
        shown.can_play = raw.can_control && raw.can_play;
        shown.can_pause = raw.can_control && raw.can_pause;
        shown.can_next = raw.can_control && raw.can_next;
        shown.can_previous = raw.can_control && raw.can_previous;
        shown.can_seek = raw.can_control && raw.can_seek;
        if (moved) {
            ask_position();
            again.start(settle_time);
        }
        if (only_track) {
            media.update_soon();
        } else {
            media.update();
        }
        if (moved && media.on_position) {
            media.on_position();
        }
    }

    Message method(const char *member) const {
        return media.bus_.method(player.target().owner, path, player_interface, member);
    }
    Message set(const char *property_name) const {
        return set_property(media.bus_, player.target(), property_name);
    }
    // Not every player reports the new position by itself.
    void seek(Message message) {
        send(std::move(message));
        seeking = true;
        again.start(settle_time);
    }
    // Sends a command. The player reports what came of it.
    void send(Message message) const { media.bus_.run(std::move(message), Bus::quick, nullptr); }

    Media &media;
    std::string name;
    MediaPlayer shown;
    std::string track_id;
    std::string url;
    bool ready = false;
    bool seeking = false;
    unsigned active_at = 0;
    // The position at a point in time.
    double base = 0;
    Clock::time_point since = Clock::now();
    RawRoot raw_root;
    RawPlayer raw;
    Loop::Timer again;
    Mirror root;
    Mirror player;
    Bus::Handle seeked;
    Bus::Handle question;
};

Media::Media(Bus &session) : bus_(session), update_(session.loop(), [this] { update(); }) {}

Media::~Media() = default;

const std::vector<MediaPlayer> &Media::players() {
    read(players_field);
    return list_;
}

const MediaPlayer *Media::active() {
    read(active_field);
    return list_.empty() ? nullptr : &list_.front();
}

void Media::start() {
    names_ = bus_.match({.sender = "org.freedesktop.DBus",
                         .interface = "org.freedesktop.DBus",
                         .member = "NameOwnerChanged",
                         .argument = prefix,
                         .names_below = true},
                        [this](const Message &signal) {
                            auto reader = signal.read();
                            std::string_view name;
                            std::string_view before;
                            std::string_view owner;
                            if (reader.read(name) && reader.read(before) && reader.read(owner)) {
                                add(name, owner);
                            }
                        });
    connection_ = bus_.on_connection([this](bool connected) {
        clear();
        update();
        if (!connected) {
            return;
        }
        const auto ask = [this](const char *member) {
            return bus_.method("org.freedesktop.DBus", "/org/freedesktop/DBus",
                               "org.freedesktop.DBus", member);
        };
        question_ = bus_.call(ask("ListNames"), Bus::patient, [this, ask](const Bus::Reply &reply) {
            if (!reply) {
                return;
            }
            auto reader = reply->read();
            reader.array([&](Reader &) {
                std::string_view name;
                if (!reader.read(name) || !name.starts_with(prefix) ||
                    owners_.size() >= max_players) {
                    return;
                }
                owners_.push_back(
                    bus_.call(ask("GetNameOwner").add("s", name.data()), Bus::patient,
                              [this, name = std::string(name)](const Bus::Reply &answer) {
                                  std::string_view owner;
                                  if (answer && answer->read().read(owner)) {
                                      add(name, owner);
                                  }
                              }));
            });
        });
    });
}

void Media::stop() noexcept {
    connection_.reset();
    names_.reset();
    clear();
    update();
}

void Media::clear() noexcept {
    question_.reset();
    owners_.clear();
    players_.clear();
    update_.stop();
}

void Media::add(std::string_view name, std::string_view owner) {
    // playerctld repeats what another player says.
    if (!name.starts_with(prefix) || name.size() <= std::string_view(prefix).size() + 1 ||
        name == "org.mpris.MediaPlayer2.playerctld") {
        return;
    }
    const auto found = std::ranges::find(players_, name, &Player::name);
    if (found != players_.end()) {
        if ((*found)->player.target().owner == owner) {
            return;
        }
        players_.erase(found);
        update();
    }
    if (!owner.empty() && players_.size() < max_players) {
        players_.push_back(std::make_unique<Player>(*this, name, owner));
    }
}

Media::Player *Media::find(std::string_view id) const {
    const auto found = std::ranges::find(players_, id, [](const auto &player) -> std::string_view {
        return std::string_view(player->name).substr(std::string_view(prefix).size() + 1);
    });
    return found == players_.end() ? nullptr : found->get();
}

void Media::update_soon() {
    // More changes do not push it back, or a busy player could do that forever.
    if (!update_.running()) {
        update_.start(collect_time);
    }
}

void Media::update() {
    update_.stop();
    std::vector<const Player *> order;
    for (const auto &player : players_) {
        if (player->ready) {
            order.push_back(player.get());
        }
    }
    std::ranges::sort(order, {}, [](const Player *player) {
        return std::tuple(player->shown.status != PlayStatus::playing, ~player->active_at,
                          std::string_view(player->name));
    });
    std::vector<MediaPlayer> next;
    for (const auto *player : order) {
        auto &shown = next.emplace_back(player->shown);
        shown.id = player->name.substr(std::string_view(prefix).size() + 1);
        shown.name = cut(player->raw_root.identity, limits::name);
        if (shown.name.empty()) {
            shown.name = shown.id;
        }
        shown.app_id = cut(player->raw_root.desktop_entry, limits::app_id);
    }
    const bool same_active =
        next.empty() == list_.empty() && (next.empty() || next.front() == list_.front());
    set_field(*this, players_field, list_, std::move(next));
    if (!same_active) {
        changed(active_field);
        if (on_position) {
            on_position();
        }
    }
}

std::optional<double> Media::position(std::string_view id) const {
    const auto *player = find(id);
    return player && player->ready && player->shown.status != PlayStatus::stopped
               ? std::optional(player->position())
               : std::nullopt;
}

void Media::run(std::string_view id, Command command) {
    const auto *player = find(id);
    if (!player) {
        return;
    }
    constexpr std::array<const char *, 6> names = {"Play", "Pause", "Play",
                                                   "Stop", "Next",  "Previous"};
    const char *name = names.at(static_cast<std::size_t>(command));
    if (command == Command::toggle && player->shown.status == PlayStatus::playing) {
        // Radio players can only stop.
        name = player->shown.can_pause ? "Pause" : "Stop";
    }
    player->send(player->method(name));
}

void Media::seek_to(std::string_view id, double seconds) {
    auto *player = find(id);
    if (!player || !std::isfinite(seconds)) {
        return;
    }
    const auto &track = player->track_id;
    // Some ids are only text, and there is one that means no track.
    if (track.size() > 1 && sd_bus_object_path_is_valid(track.c_str()) > 0 &&
        !track.ends_with("/NoTrack")) {
        player->seek(player->method("SetPosition")
                         .add("ox", track.c_str(), microseconds(std::max(seconds, 0.0))));
    } else {
        seek_by(id, seconds - player->position());
    }
}

void Media::seek_by(std::string_view id, double seconds) {
    auto *player = find(id);
    if (player && std::isfinite(seconds)) {
        player->seek(player->method("Seek").add("x", microseconds(seconds)));
    }
}

void Media::set_volume(std::string_view id, int percent) {
    if (const auto *player = find(id)) {
        player->send(player->set("Volume").add("v", "d", std::clamp(percent, 0, 100) / 100.0));
    }
}

void Media::set_shuffle(std::string_view id, bool shuffle) {
    if (const auto *player = find(id)) {
        player->send(player->set("Shuffle").add("v", "b", shuffle ? 1 : 0));
    }
}

void Media::set_repeat(std::string_view id, Repeat repeat) {
    constexpr std::array<const char *, 3> names = {"None", "Track", "Playlist"};
    if (const auto *player = find(id)) {
        player->send(
            player->set("LoopStatus").add("v", "s", names.at(static_cast<std::size_t>(repeat))));
    }
}

MediaClock::MediaClock(Media &media) : media_(media), timer_(media.loop(), [this] { update(); }) {}

std::optional<int> MediaClock::position() {
    read(position_field);
    return position_;
}

void MediaClock::start() {
    hold_ = Source::Hold(media_);
    media_.on_position = [this] { update(); };
    update();
}

void MediaClock::stop() noexcept {
    media_.on_position = nullptr;
    hold_ = {};
    timer_.stop();
    position_.reset();
}

void MediaClock::update() {
    const Untracked untracked;
    const auto *player = media_.active();
    const auto now = player ? media_.position(player->id) : std::nullopt;
    set_field(*this, position_field, position_,
              now ? std::optional(static_cast<int>(*now)) : std::nullopt);
    if (now && player->status == PlayStatus::playing &&
        (!player->length || *now < *player->length)) {
        // When the player will reach its next whole second, and not a moment before.
        const double wait = (std::floor(*now) + 1 - *now) / player->rate;
        timer_.start(
            std::chrono::ceil<std::chrono::milliseconds>(std::chrono::duration<double>(wait)));
    } else {
        timer_.stop();
    }
}

} // namespace minnow
