#include "api/media.hpp"
#include "service/media.hpp"
#include "service/module.hpp"

#include <cmath>

namespace minnow {
namespace {

using Command = Media::Command;

class PlayerItem final : public api::MediaPlayer {
  public:
    PlayerItem(Media &media, MediaClock &clock, minnow::MediaPlayer first)
        : value(std::move(first)), media_(media), clock_(clock) {}
    void set(const minnow::MediaPlayer &next) {
        const auto old = std::exchange(value, next);
        const auto check = [&](Field field, auto member) {
            if (old.*member != value.*member) {
                changed(field);
            }
        };
        using P = minnow::MediaPlayer;
        check(name_field, &P::name);
        check(app_id_field, &P::app_id);
        check(status_field, &P::status);
        check(title_field, &P::title);
        check(artist_field, &P::artist);
        check(album_field, &P::album);
        check(art_field, &P::art_url);
        check(track_field, &P::track);
        check(length_field, &P::length);
        check(volume_field, &P::volume);
        check(shuffle_field, &P::shuffle);
        check(repeat_mode_field, &P::repeat);
        check(can_play_field, &P::can_play);
        check(can_pause_field, &P::can_pause);
        check(can_next_field, &P::can_next);
        check(can_previous_field, &P::can_previous);
        check(can_seek_field, &P::can_seek);
    }

    std::string id() override { return value.id; }
    std::string name() override { return value.name; }
    std::string app_id() override { return value.app_id; }
    api::MediaStatus status() override { return static_cast<api::MediaStatus>(value.status); }
    std::string title() override { return value.title; }
    std::string artist() override { return value.artist; }
    std::string album() override { return value.album; }
    std::optional<std::string> art() override {
        return value.art_url.empty() ? std::nullopt : std::optional(value.art_url);
    }
    std::int64_t track() override { return value.track; }
    std::optional<double> length() override { return value.length; }
    std::optional<double> position() override {
        if (const auto *active = media_.active(); active && active->id == value.id) {
            return clock_.position();
        }
        const auto position = media_.position(value.id);
        return position ? std::optional(std::floor(*position)) : std::nullopt;
    }
    std::optional<double> volume() override { return value.volume; }
    Result<void> set_volume(double percent) override {
        media_.set_volume(value.id, static_cast<int>(std::lround(percent)));
        return {};
    }
    std::optional<bool> shuffle() override { return value.shuffle; }
    Result<void> set_shuffle(bool shuffle) override {
        media_.set_shuffle(value.id, shuffle);
        return {};
    }
    std::optional<api::MediaRepeat> repeat_mode() override {
        return value.repeat ? std::optional(static_cast<api::MediaRepeat>(*value.repeat))
                            : std::nullopt;
    }
    Result<void> set_repeat_mode(api::MediaRepeat repeat) override {
        media_.set_repeat(value.id, static_cast<Repeat>(repeat));
        return {};
    }
    bool can_play() override { return value.can_play; }
    bool can_pause() override { return value.can_pause; }
    bool can_next() override { return value.can_next; }
    bool can_previous() override { return value.can_previous; }
    bool can_seek() override { return value.can_seek; }

    void play() override { media_.run(value.id, Command::play); }
    void pause() override { media_.run(value.id, Command::pause); }
    void toggle() override { media_.run(value.id, Command::toggle); }
    void stop() override { media_.run(value.id, Command::stop); }
    void next() override { media_.run(value.id, Command::next); }
    void previous() override { media_.run(value.id, Command::previous); }
    void seek(double position) override { media_.seek_to(value.id, position); }
    void skip(double time) override { media_.seek_by(value.id, time); }

    minnow::MediaPlayer value;

  private:
    Media &media_;
    MediaClock &clock_;
};

class MediaModule final : OnBus, public api::Media {
  public:
    explicit MediaModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::session)}, media_(*bus), clock_(media_),
          players_([this]() -> const auto & { return media_.players(); },
                   [this](const auto &value) {
                       return std::make_unique<PlayerItem>(media_, clock_, value);
                   }) {}

    std::vector<api::MediaPlayer *> players() override { return players_.all<api::MediaPlayer>(); }
    api::MediaPlayer *active() override {
        const auto all = players();
        return all.empty() ? nullptr : all.front();
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    minnow::Media media_;
    MediaClock clock_;
    Objects<PlayerItem, minnow::MediaPlayer> players_;
};

} // namespace

std::unique_ptr<api::Media> api::Media::create(Loop &loop) {
    return std::make_unique<MediaModule>(loop);
}

} // namespace minnow
