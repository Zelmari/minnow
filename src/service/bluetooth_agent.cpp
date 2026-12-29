#include "service/bluetooth_agent.hpp"

#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "service/log_problem.hpp"

#include <algorithm>
#include <charconv>
#include <utility>

namespace minnow {
namespace {

constexpr const char *manager_path = "/org/bluez";
constexpr const char *manager = "org.bluez.AgentManager1";
constexpr const char *our_path = "/org/minnow/BluetoothAgent";
constexpr const char *rejected = "org.bluez.Error.Rejected";
constexpr const char *canceled = "org.bluez.Error.Canceled";
constexpr std::uint32_t max_passkey = 999999;
constexpr std::size_t passkey_digits = 6;
constexpr std::size_t max_pin = 16;

using enum BluetoothQuestion;

std::string six_digits(std::uint32_t passkey) {
    auto text = std::to_string(passkey);
    return text.insert(0, passkey_digits - text.size(), '0');
}

bool shows_code(BluetoothQuestion question) {
    return question == show_pin || question == show_passkey;
}

} // namespace

BluetoothAgent::BluetoothAgent(Bus &system, Bluetooth &bluetooth)
    : bus_(system), bluetooth_(bluetooth), expiry_(system.loop(), [this] { expire(); }) {}

BluetoothAgent::~BluetoothAgent() {
    stop();
}

const std::vector<BluetoothPrompt> &BluetoothAgent::prompts() {
    Service::read(0);
    return shown_;
}

void BluetoothAgent::start() {
    static const sd_bus_vtable table[] = {Bus::Table::start(),
                                          Bus::Table::method("Release", "", ""),
                                          Bus::Table::method("RequestPinCode", "o", "s"),
                                          Bus::Table::method("DisplayPinCode", "os", ""),
                                          Bus::Table::method("RequestPasskey", "o", "u"),
                                          Bus::Table::method("DisplayPasskey", "ouq", ""),
                                          Bus::Table::method("RequestConfirmation", "ou", ""),
                                          Bus::Table::method("RequestAuthorization", "o", ""),
                                          Bus::Table::method("AuthorizeService", "os", ""),
                                          Bus::Table::method("Cancel", "", ""),
                                          Bus::Table::end()};
    object_ = bus_.serve(our_path, "org.bluez.Agent1",
                         {.table = table,
                          .call = [this](const Message &call) { receive(call); },
                          .property = nullptr});
    hold_ = Hold(bluetooth_);
    bluetooth_.on_update = [this] { follow(); };
    follow();
}

void BluetoothAgent::stop() noexcept {
    bluetooth_.on_update = nullptr;
    turn_down_all("Minnow shows no prompts anymore");
    sign_off();
    owner_.clear();
    object_.reset();
    hold_ = {};
}

void BluetoothAgent::follow() {
    if (const auto &owner = bluetooth_.ready_owner(); owner != owner_) {
        // What another BlueZ has asked is worth nothing.
        requests_.clear();
        registration_.reset();
        owner_ = owner;
        sign_up();
        update();
        return;
    }
    const auto over = [this](const Request &request) {
        const auto device = bluetooth_.device_at(request.path);
        if (!device) {
            return true;
        }
        // BlueZ does not say when a code is no longer needed.
        return request.prompt.question != allow_service &&
               (device->paired || (request.ours && device->state != BluetoothState::pairing));
    };
    bool changed = false;
    for (auto &request : requests_) {
        if (over(request)) {
            if (request.call) {
                bus_.refuse(request.call, canceled, "The pairing is over");
            }
            request.prompt.id.clear();
            changed = true;
        }
    }
    if (changed) {
        std::erase_if(requests_, [](const Request &it) { return it.prompt.id.empty(); });
        update();
    }
}

void BluetoothAgent::sign_up() {
    if (owner_.empty()) {
        return;
    }
    registration_ =
        bus_.call(bus_.method(owner_, manager_path, manager, "RegisterAgent")
                      .add("os", our_path, "KeyboardDisplay"),
                  Bus::patient, [this](const Bus::Reply &reply) {
                      registration_.reset();
                      if (!reply) {
                          log_problem({"BlueZ does not let Minnow answer its questions: " +
                                           reply.error().message,
                                       0});
                      }
                  });
    if (default_) {
        bus_.send(
            bus_.method(owner_, manager_path, manager, "RequestDefaultAgent").add("o", our_path));
    }
}

void BluetoothAgent::sign_off() {
    registration_.reset();
    if (!owner_.empty()) {
        bus_.send(bus_.method(owner_, manager_path, manager, "UnregisterAgent").add("o", our_path));
    }
}

void BluetoothAgent::set_default(bool on) {
    if (default_ == on) {
        return;
    }
    default_ = on;
    // There is no way back but to begin again.
    turn_down_all("Minnow answers no such questions anymore");
    sign_off();
    sign_up();
}

void BluetoothAgent::receive(const Message &call) {
    if (owner_.empty() || call.sender() != owner_) {
        bus_.refuse(call, SD_BUS_ERROR_ACCESS_DENIED, "Only BlueZ may ask");
        return;
    }
    if (call.member() != "Cancel" && call.member() != "Release") {
        add(call);
        return;
    }
    // BlueZ waits for one answer at a time, and Cancel is about that one. A code that
    // is shown has been answered already, so only Release ends it.
    const bool all = call.member() == "Release";
    std::erase_if(requests_, [&](const Request &request) {
        if (request.call) {
            bus_.refuse(request.call, canceled, "BlueZ does not need it anymore");
        }
        return all || request.call;
    });
    bus_.send(Bus::answer(call));
    update();
}

// Reads the question. False if it makes no sense.
bool BluetoothAgent::read(const Message &call, Request &request) {
    auto &prompt = request.prompt;
    auto reader = call.read();
    if (!reader.read(request.path)) {
        return false;
    }
    const auto member = call.member();
    const auto read_passkey = [&] {
        std::uint32_t passkey = 0;
        if (!reader.read(passkey) || passkey > max_passkey) {
            return false;
        }
        prompt.code = six_digits(passkey);
        return true;
    };
    std::string_view text;
    if (member == "RequestPinCode") {
        prompt.question = enter_pin;
    } else if (member == "RequestPasskey") {
        prompt.question = enter_passkey;
    } else if (member == "RequestAuthorization") {
        prompt.question = allow_pairing;
    } else if (member == "RequestConfirmation") {
        prompt.question = confirm;
        return read_passkey();
    } else if (member == "DisplayPasskey") {
        prompt.question = show_passkey;
        std::uint16_t entered = 0;
        if (!read_passkey() || !reader.read(entered)) {
            return false;
        }
        prompt.entered = std::min<int>(entered, passkey_digits);
    } else if (member == "DisplayPinCode") {
        prompt.question = show_pin;
        if (!reader.read(text)) {
            return false;
        }
        // A code that looks different from what it is helps nobody.
        prompt.code = clean_honest_line(text, max_pin);
        return !text.empty() && prompt.code == text;
    } else if (member == "AuthorizeService") {
        prompt.question = allow_service;
        if (!reader.read(text)) {
            return false;
        }
        prompt.service = clean_honest_line(text, limits::name);
    } else {
        return false;
    }
    return true;
}

void BluetoothAgent::add(const Message &call) {
    Request request{.call = {}, .path = {}, .prompt = {}, .deadline = Loop::Clock::now() + limit_};
    auto &prompt = request.prompt;
    if (!read(call, request)) {
        bus_.refuse(call, rejected, "Minnow does not understand the question");
        return;
    }
    const auto device = bluetooth_.device_at(request.path);
    if (!device || device->id.empty()) {
        bus_.refuse(call, rejected, "Minnow does not know the device");
        return;
    }
    prompt.device = device->id;
    prompt.name = device->name;
    prompt.icon = device->icon;
    request.ours = device->state == BluetoothState::pairing;

    const bool shows = shows_code(prompt.question);
    // BlueZ makes the first agent its default by itself. Without one, it would
    // refuse such questions as well.
    if (!request.ours && !default_) {
        if (prompt.question != show_passkey) {
            bus_.refuse(call, rejected, "Minnow only answers for pairings that it began");
        }
        return;
    }
    if (shows) {
        // The device goes on once BlueZ has our answer, and then the user can type.
        bus_.send(Bus::answer(call));
        const auto same = std::ranges::find_if(requests_, [&](const Request &other) {
            return other.path == request.path && shows_code(other.prompt.question);
        });
        if (same != requests_.end()) {
            const bool progress =
                same->prompt.question == prompt.question && same->prompt.code == prompt.code;
            prompt.id = progress ? same->prompt.id : std::to_string(++last_id_);
            *same = std::move(request);
            update();
            return;
        }
    }
    if (requests_.size() >= max_requests) {
        if (shows) {
            turn_down(request, rejected, "");
        } else {
            bus_.refuse(call, rejected, "Too many devices ask at once");
        }
        return;
    }
    if (!shows) {
        request.call = call;
    }
    prompt.id = std::to_string(++last_id_);
    requests_.push_back(std::move(request));
    update();
}

void BluetoothAgent::turn_down(const Request &request, const char *error, const char *text) {
    if (request.call) {
        bus_.refuse(request.call, error, text);
    } else {
        bluetooth_.cancel_pairing(request.prompt.device);
    }
}

void BluetoothAgent::turn_down_all(const char *text) {
    for (const auto &request : requests_) {
        turn_down(request, canceled, text);
    }
    requests_.clear();
    update();
}

void BluetoothAgent::expire() {
    const auto now = Loop::Clock::now();
    std::erase_if(requests_, [&](const Request &request) {
        if (request.deadline > now) {
            return false;
        }
        turn_down(request, canceled, "Nobody answered in time");
        return true;
    });
    update();
}

BluetoothAgent::Request *BluetoothAgent::find(const std::string &id) {
    const auto found =
        std::ranges::find_if(requests_, [&](const Request &it) { return it.prompt.id == id; });
    return found == requests_.end() ? nullptr : &*found;
}

void BluetoothAgent::remove(const std::string &id) {
    std::erase_if(requests_, [&](const Request &it) { return it.prompt.id == id; });
    update();
}

Result<bool> BluetoothAgent::answer(const std::string &id, std::string_view code) {
    const auto *request = find(id);
    if (!request) {
        return true;
    }
    Message reply;
    if (request->prompt.question == enter_pin) {
        if (code.empty() || code.size() > max_pin || clean_line(code, max_pin) != code) {
            return false;
        }
        reply = Bus::answer(request->call);
        reply.secret().add("s", std::string(code).c_str());
    } else if (request->prompt.question == enter_passkey) {
        if (code.empty() || code.size() > passkey_digits ||
            code.find_first_not_of("0123456789") != std::string_view::npos) {
            return false;
        }
        std::uint32_t passkey = 0;
        std::from_chars(code.data(), code.data() + code.size(), passkey);
        reply = Bus::answer(request->call);
        reply.secret().add("u", passkey);
    } else {
        return failure("This prompt does not ask for a code. Use accept() or refuse()");
    }
    bus_.send(std::move(reply));
    remove(id);
    return true;
}

Result<void> BluetoothAgent::accept(const std::string &id) {
    const auto *request = find(id);
    if (!request) {
        return {};
    }
    switch (request->prompt.question) {
    case enter_pin:
    case enter_passkey:
        return failure("This prompt asks for a code. Give it to answer()");
    case show_pin:
    case show_passkey:
        return failure("This code has to be typed on the device. There is nothing to accept here");
    case confirm:
    case allow_pairing:
    case allow_service:
        break;
    }
    bus_.send(Bus::answer(request->call));
    remove(id);
    return {};
}

void BluetoothAgent::refuse(const std::string &id) {
    if (const auto *request = find(id)) {
        turn_down(*request, rejected, "The user refused");
        remove(id);
    }
}

void BluetoothAgent::update() {
    shown_.clear();
    expiry_.stop();
    if (!requests_.empty()) {
        shown_.push_back(requests_.front().prompt);
        const auto next = std::ranges::min(requests_, {}, &Request::deadline).deadline;
        expiry_.start(std::max(next - Loop::Clock::now(), Loop::Duration()));
    }
    changed(0);
}

} // namespace minnow
