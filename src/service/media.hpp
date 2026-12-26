#pragma once

#include "base/reactive.hpp"
#include "service/bus_properties.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class PlayStatus : std::uint8_t { stopped, paused, playing };
enum class Repeat : std::uint8_t { none, track, all };
std::string_view to_string(PlayStatus status) noexcept;
std::string_view to_string(Repeat repeat) noexcept;

// What a media player says about itself. Texts are empty when it says nothing.
struct MediaPlayer {
    // Stays the same while the player runs, such as "spotify".
    std::string id;
    // "Spotify", and the name of its desktop file.
    std::string name;
    std::string app_id;
    PlayStatus status = PlayStatus::stopped;
    std::string title;
    std::string artist;
    std::string album;
    // Usually file: or https:. Browsers delete the file when the track changes.
    std::string art_url;
    // Counts tracks, also when the title stays the same.
    unsigned track = 0;
    // Seconds.
    std::optional<double> length;
    // Percent, and nothing if the player has no volume.
    std::optional<int> volume;
    std::optional<bool> shuffle;
    std::optional<Repeat> repeat;
    double rate = 1;
    bool can_play = false;
    bool can_pause = false;
    bool can_next = false;
    bool can_previous = false;
    bool can_seek = false;
    bool operator==(const MediaPlayer &) const = default;
};

// Media players that offer MPRIS on the session bus.
class Media final : public Service {
  public:
    explicit Media(Bus &session);
    ~Media() override;

    enum : Field { players_field, active_field };
    // The most relevant first: playing ones, then the one used last.
    const std::vector<MediaPlayer> &players();
    // The first of them, or null.
    const MediaPlayer *active();

    // Seconds from the start of the track, worked out without asking the player.
    // It moves all the time, so it is not a field. See MediaClock.
    std::optional<double> position(std::string_view id) const;

    enum class Command : std::uint8_t { play, pause, toggle, stop, next, previous };
    // Actions on a player that is gone do nothing.
    void run(std::string_view id, Command command);
    void seek_to(std::string_view id, double seconds);
    void seek_by(std::string_view id, double seconds);
    void set_volume(std::string_view id, int percent);
    void set_shuffle(std::string_view id, bool shuffle);
    void set_repeat(std::string_view id, Repeat repeat);

    // Runs when a position jumped or started or stopped moving.
    std::function<void()> on_position;
    Loop &loop() const noexcept { return bus_.loop(); }

  private:
    struct Player;

    void start() override;
    void stop() noexcept override;
    void clear() noexcept;
    void add(std::string_view name, std::string_view owner);
    void update();
    void update_soon();
    Player *find(std::string_view id) const;

    Bus &bus_;
    std::vector<MediaPlayer> list_;
    std::vector<std::unique_ptr<Player>> players_;
    unsigned activity_ = 0;
    Bus::Handle connection_;
    Bus::Handle names_;
    Bus::Handle question_;
    std::vector<Bus::Handle> owners_;
    // Browsers send a new track in several pieces.
    Loop::Timer update_;
};

// The position of the active player in whole seconds. It wakes up once per
// second while something plays, and not at all otherwise.
class MediaClock final : public Service {
  public:
    explicit MediaClock(Media &media);

    enum : Field { position_field };
    std::optional<int> position();

  private:
    void start() override;
    void stop() noexcept override;
    void update();

    Media &media_;
    Source::Hold hold_;
    std::optional<int> position_;
    Loop::Timer timer_;
};

} // namespace minnow
