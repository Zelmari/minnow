#pragma once

#include "base/reactive.hpp"
#include "service/bluetooth.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class BluetoothQuestion : std::uint8_t {
    enter_pin,     // the user reads letters on the device and types them here
    enter_passkey, // the same with a number
    show_pin,      // the user types our code on the device
    show_passkey,  // the same with a number, and we hear how far they are
    confirm,       // do both show the same number?
    allow_pairing, // may the device pair without any code?
    allow_service, // may the device use this computer?
};

// Something that BlueZ wants to know, or to show, before devices are paired.
struct BluetoothPrompt {
    std::string id;
    std::string device; // its address
    std::string name;   // the device has picked it
    std::string icon;
    BluetoothQuestion question = BluetoothQuestion::allow_pairing;
    // To show. A number always has six digits.
    std::string code;
    int entered = 0;     // how many digits have been typed on the device
    std::string service; // the UUID that allow_service is about
};

// Is asked by BlueZ while devices are pairing, as an "agent". BlueZ knows us only
// while something reads prompts(). A question that nobody answers is refused.
class BluetoothAgent final : public Service {
  public:
    explicit BluetoothAgent(Bus &system, Bluetooth &bluetooth);
    ~BluetoothAgent() override;

    // The prompt to show, or none. The others wait for their turn.
    const std::vector<BluetoothPrompt> &prompts();

    // Whether to answer questions that Bluetooth::pair() has not caused, such as
    // those of a phone that wants to pair with this computer. Otherwise they are
    // refused, because BlueZ may ask us anyway if no other agent is its default.
    void set_default(bool on);
    // For the prompts that come from now on. BlueZ itself waits for a minute.
    void set_answer_limit(Loop::Duration limit) { limit_ = limit; }

    // These do nothing if the prompt is gone.
    // False if the code cannot be right. Then the user can try again.
    Result<bool> answer(const std::string &id, std::string_view code);
    Result<void> accept(const std::string &id);
    void refuse(const std::string &id);

    static constexpr std::size_t max_requests = 8;

  protected:
    void start() override;
    void stop() noexcept override;

  private:
    struct Request {
        Message call; // empty if BlueZ waits for no answer
        std::string path;
        BluetoothPrompt prompt;
        bool ours = false; // because of Bluetooth::pair()
        Loop::Clock::time_point deadline;
    };

    void follow();
    void sign_up();
    void sign_off();
    void receive(const Message &call);
    void add(const Message &call);
    bool read(const Message &call, Request &request);
    void turn_down(const Request &request, const char *error, const char *text);
    void turn_down_all(const char *text);
    void expire();
    Request *find(const std::string &id);
    void remove(const std::string &id);
    void update();

    Bus &bus_;
    Bluetooth &bluetooth_;
    std::vector<Request> requests_;
    std::vector<BluetoothPrompt> shown_;
    std::uint64_t last_id_ = 0;
    std::string owner_; // the BlueZ that knows us
    bool default_ = false;
    Loop::Duration limit_ = std::chrono::seconds(45);
    Loop::Timer expiry_;
    Bus::Handle object_;
    Bus::Handle registration_;
    Hold hold_;
};

} // namespace minnow
