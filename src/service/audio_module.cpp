#include "api/audio.hpp"
#include "service/audio.hpp"
#include "service/log_problem.hpp"
#include "service/module.hpp"

#include <array>

namespace minnow {
namespace {

using ItemKind = AudioItem::Kind;

// A device or program, or whatever device is in use.
class Sound final : public api::Sound {
  public:
    struct Value {
        Audio::Id id = 0;
    };
    Sound(Audio &audio, Value first) : value(first), audio_(audio) {}
    void set(const Value &) {}

    std::int64_t id() override { return current(); }
    std::string name() override { return text(&AudioItem::description); }
    std::string detail() override { return text(&AudioItem::detail); }
    std::string icon() override { return text(&AudioItem::icon); }
    std::string app_id() override { return text(&AudioItem::app_id); }
    bool bluetooth() override {
        const auto *item = get();
        return item && item->bluetooth;
    }
    bool active() override {
        const auto *item = get();
        return item && ((item->kind == ItemKind::output && audio_.current_output() == current()) ||
                        (item->kind == ItemKind::input && audio_.current_input() == current()));
    }
    std::optional<double> percent() override {
        const auto *item = get();
        return item ? std::optional<double>(item->percent) : std::nullopt;
    }
    Result<void> set_percent(double percent) override {
        return audio_.set_volume(value.id, percent);
    }
    bool muted() override {
        const auto *item = get();
        return item && item->muted;
    }
    Result<void> set_muted(bool muted) override { return audio_.set_muted(value.id, muted); }
    Result<void> change(double percent, double most) override {
        return audio_.change_volume(value.id, percent, most);
    }
    Result<void> activate() override { return audio_.set_default(value.id); }

    Value value;

  private:
    Audio::Id current() {
        return value.id == Audio::default_output  ? audio_.current_output()
               : value.id == Audio::default_input ? audio_.current_input()
                                                  : value.id;
    }
    const AudioItem *get() {
        const auto id = current();
        return id == 0 ? nullptr : audio_.get(id);
    }
    std::string text(std::string AudioItem::*member) {
        const auto *item = get();
        return item ? item->*member : std::string();
    }

    Audio &audio_;
};

class AudioModule final : public api::Audio {
  public:
    explicit AudioModule(Loop &loop)
        : watcher_(loop), audio_(loop, watcher_), output_(audio_, {minnow::Audio::default_output}),
          input_(audio_, {minnow::Audio::default_input}),
          lists_{List(audio_, ItemKind::output), List(audio_, ItemKind::input),
                 List(audio_, ItemKind::playback), List(audio_, ItemKind::recording)} {
        audio_.on_problem = log_problem;
    }

    bool available() override { return audio_.available(); }
    api::Sound *output() override { return &output_; }
    api::Sound *input() override { return &input_; }
    std::vector<api::Sound *> outputs() override { return all(ItemKind::output); }
    std::vector<api::Sound *> inputs() override { return all(ItemKind::input); }
    std::vector<api::Sound *> playing() override { return all(ItemKind::playback); }
    std::vector<api::Sound *> recording() override { return all(ItemKind::recording); }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    struct List {
        List(minnow::Audio &audio, ItemKind kind)
            : sounds(
                  [this, &audio, kind]() -> const auto & {
                      values.clear();
                      for (const auto id : audio.all(kind)) {
                          values.push_back({id});
                      }
                      return values;
                  },
                  [&audio](const auto &value) { return std::make_unique<Sound>(audio, value); }) {}
        std::vector<Sound::Value> values;
        Objects<Sound, Sound::Value> sounds;
    };
    std::vector<api::Sound *> all(ItemKind kind) {
        return lists_.at(static_cast<std::size_t>(kind)).sounds.all<api::Sound>();
    }

    FileWatcher watcher_;
    minnow::Audio audio_;
    Sound output_;
    Sound input_;
    std::array<List, 4> lists_;
};

} // namespace

std::unique_ptr<api::Audio> api::Audio::create(Loop &loop) {
    return std::make_unique<AudioModule>(loop);
}

} // namespace minnow
