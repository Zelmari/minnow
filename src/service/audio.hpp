#pragma once

#include "base/files.hpp"
#include "base/reactive.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace minnow {

class PipeWireLibrary;

// One thing with a volume: an output, an input, or a program that plays or records.
struct AudioItem {
    enum class Kind : std::uint8_t { output, input, playback, recording };

    Kind kind;
    // The fixed name of a device, such as "alsa_output.pci-0000_00_1f.3.analog-stereo".
    // It is the same after a restart.
    std::string name{};
    // What to show: "Built-in Audio" for a device, "Firefox" for a program.
    std::string description{};
    // What is plugged in, such as "Headphones", or what a program plays.
    std::string detail{};
    // The name of an icon. For a program it can be empty.
    std::string icon{};
    // The desktop ID of a program, if it tells.
    std::string app_id{};
    bool bluetooth = false;
    bool muted = false;
    // As shown by wpctl and pavucontrol: 100 is the normal maximum, up to 150
    // is possible. With several channels it is the loudest one.
    int percent = 0;
};

// Sound devices and the programs that use them, from PipeWire. The library is
// loaded when the first reader comes and unloaded after the last one. If
// PipeWire restarts, everything disappears and returns with new IDs.
class Audio : public Service {
  public:
    // Never used twice while Minnow runs, unlike PipeWire's own IDs. 0 is nothing.
    using Id = std::uint32_t;
    // Stand for the current default device in the functions below.
    static constexpr Id default_output = 0xffffffff;
    static constexpr Id default_input = 0xfffffffe;
    static constexpr double loudest = 150;

    // The watcher must outlive this. The socket is for tests.
    Audio(Loop &loop, FileWatcher &watcher, std::string socket = {});
    ~Audio() override;

    // Whether PipeWire answers. The rest is empty until it does.
    bool available();
    // In the order in which they appeared. Programs are followed only while
    // something reads their list, so the first call returns none of them, and
    // readers run again when they are known.
    std::vector<Id> all(AudioItem::Kind kind);
    // The device in use, or 0.
    Id current_output();
    Id current_input();
    // Empty if it is gone. Valid until the loop turns.
    const AudioItem *get(Id id);

    // These also work when nobody reads: the service starts, does it and stops.
    // They fail if the ID is gone. The new value can be read at once.
    Result<void> set_volume(Id id, double percent);
    // Adds to the volume. It does not get louder than most, unless it was before.
    Result<void> change_volume(Id id, double percent, double most = 100);
    Result<void> set_muted(Id id, bool muted);
    Result<void> toggle_muted(Id id);
    // Makes a device the default. PipeWire remembers it.
    Result<void> set_default(Id id);

    // Hears why sound does not work, for example a missing library.
    std::function<void(const Error &)> on_problem;

  protected:
    void start() override;
    void stop() noexcept override;

  private:
    struct Connection;
    struct Request {
        enum class Action : std::uint8_t { volume, change, mute, toggle, make_default };
        Id id;
        Action action;
        double value;
        double most;
    };
    enum : Field {
        available_field,
        list_fields,
        default_fields = list_fields + 4,
        item_fields = 16
    };
    static Field item_field(Id id) noexcept { return item_fields + (id & 0x3fffffff); }

    Result<void> request(const Request &request);
    void run_requests();
    void connect();
    void lost();

    Loop &loop_;
    FileWatcher &watcher_;
    std::string socket_;
    std::unique_ptr<PipeWireLibrary> library_;
    std::unique_ptr<Connection> connection_;
    Id last_id_ = 0;
    FileWatcher::Watch socket_watch_;
    Loop::Timer retry_;
    Loop::Duration retry_delay_{};
    Loop::Clock::time_point connected_at_{};
    std::vector<Request> requests_; // for a device that is not known yet
    Loop::Timer give_up_;
    Hold hold_;
};

} // namespace minnow
