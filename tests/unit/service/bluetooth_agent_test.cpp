#include "service/bluetooth_agent.hpp"

#include "fake_bus.hpp"

#include <gtest/gtest.h>

namespace minnow {
namespace {

using namespace test;

constexpr const char *adapter = "org.bluez.Adapter1";
constexpr const char *device = "org.bluez.Device1";
constexpr const char *manager = "org.bluez.AgentManager1";
constexpr const char *agent_path = "/org/minnow/BluetoothAgent";
constexpr const char *agent_interface = "org.bluez.Agent1";
const std::string radio = "/org/bluez/hci0";
const std::string phone = radio + "/dev_1";
const std::string keyboard = radio + "/dev_2";

// An answer of the agent: the error name, or "ok" and what it returned.
struct Answer {
    bool arrived = false;
    std::string text;
};

class BluetoothAgentTest : public BusTest {
  protected:
    static Properties nearby(const char *address, const std::string &name) {
        return {{"Adapter", value("o", radio)}, {"Address", value("s", address)},
                {"Alias", value("s", name)},    {"Icon", value("s", "phone")},
                {"Paired", value("b", 0)},      {"Connected", value("b", 0)}};
    }
    void start_bluez() {
        peer =
            std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{"org.bluez"});
        peer->objects[radio][adapter] = {{"Powered", value("b", 1)}};
        peer->objects[phone][device] = nearby("00:00:5E:00:53:01", "Phone");
        peer->objects[keyboard][device] = nearby("00:00:5E:00:53:02", "Keyboard");
        peer->on_call = [this](const Message &call) {
            if (call.interface() == manager) {
                agent = std::string(call.sender());
                registered.push_back(std::string(call.member()));
                peer->answer(call);
                return true;
            }
            if (call.interface() == device) {
                pairing.push_back(call);
                return true;
            }
            return false;
        };
    }
    // Reads the prompts as a config does, so that the agent is known to BlueZ.
    void show() {
        const auto before = std::ranges::count(registered, "RegisterAgent");
        effects.add<Watch>(runs, [this] { agents.prompts(); });
        until([&] { return std::ranges::count(registered, "RegisterAgent") > before; });
    }
    // Pairs with a device, so that its questions are ours.
    void pair(const char *address) {
        bluetooth.pair(address, [this](const std::expected<void, BluetoothError> &result) {
            paired = result ? "ok" : result.error().message;
        });
        const auto before = pairing.size();
        until([&] { return pairing.size() > before; });
    }
    Message question(const char *member, const std::string &path = phone) {
        return peer->method(agent, agent_path, agent_interface, member).add("o", path.c_str());
    }
    // Asks the agent and keeps its answer.
    std::shared_ptr<Answer> ask(const Message &call, Peer *from = nullptr) {
        auto answer = std::make_shared<Answer>();
        (from ? from : peer.get())->call(call, [answer](const Message &reply) {
            answer->arrived = true;
            if (const auto *error = sd_bus_message_get_error(reply.get()); error && error->name) {
                answer->text = error->name;
                return;
            }
            answer->text = "ok";
            auto reader = reply.read();
            if (std::string text; reader.type() == 's' && reader.read(text)) {
                answer->text += " " + text;
            } else if (std::uint32_t number = 0; reader.type() == 'u' && reader.read(number)) {
                answer->text += " " + std::to_string(number);
            }
        });
        return answer;
    }
    // BlueZ sends some without waiting for an answer.
    void tell(Message call) {
        sd_bus_message_set_expect_reply(call.get(), 0);
        peer->send(call);
    }
    std::string wait(const std::shared_ptr<Answer> &answer) {
        until([&] { return answer->arrived; });
        return answer->text;
    }
    const BluetoothPrompt *prompt() {
        const auto &all = agents.prompts();
        return all.empty() ? nullptr : &all.front();
    }
    void until_prompt(BluetoothQuestion question) {
        until([&] { return prompt() && prompt()->question == question; });
    }

    std::unique_ptr<Peer> peer;
    std::string agent; // our unique name
    std::vector<std::string> registered;
    std::vector<Message> pairing;
    std::string paired;
    int runs = 0;
    Bluetooth bluetooth{bus};
    BluetoothAgent agents{bus, bluetooth};
};

TEST_F(BluetoothAgentTest, IsKnownToBluezOnlyWhilePromptsAreRead) {
    start_bluez();
    const Source::Hold hold(bluetooth);
    until([&] { return bluetooth.available(); });
    settle();
    EXPECT_TRUE(registered.empty());
    show();
    EXPECT_EQ(peer->count("org.bluez.AgentManager1.RequestDefaultAgent"), 0U);
    effects.clear();
    until([&] { return registered.size() == 2; });
    EXPECT_EQ(registered[1], "UnregisterAgent");

    // Being the default is a choice of the config.
    agents.set_default(true);
    show();
    until([&] { return registered.size() == 4; });
    EXPECT_EQ(registered[3], "RequestDefaultAgent");
    agents.set_default(false);
    until([&] { return registered.size() == 6; });
    EXPECT_EQ(registered[4], "UnregisterAgent");
    EXPECT_EQ(registered[5], "RegisterAgent");
    settle();
    EXPECT_EQ(registered.size(), 6U);
}

TEST_F(BluetoothAgentTest, AsksForCodes) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    EXPECT_EQ(pairing[0].member(), "Pair");

    auto pin = ask(question("RequestPinCode"));
    until_prompt(BluetoothQuestion::enter_pin);
    EXPECT_EQ(prompt()->device, "00:00:5E:00:53:01");
    EXPECT_EQ(prompt()->name, "Phone");
    EXPECT_EQ(prompt()->icon, "phone");
    EXPECT_EQ(prompt()->code, "");
    const auto id = prompt()->id;
    EXPECT_FALSE(*agents.answer(id, ""));
    EXPECT_FALSE(*agents.answer(id, "12345678901234567"));
    EXPECT_FALSE(*agents.answer(id, "12\n34"));
    EXPECT_FALSE(agents.accept(id));
    EXPECT_TRUE(prompt());
    EXPECT_TRUE(*agents.answer(id, "00ab"));
    EXPECT_EQ(wait(pin), "ok 00ab");
    EXPECT_FALSE(prompt());

    auto passkey = ask(question("RequestPasskey"));
    until_prompt(BluetoothQuestion::enter_passkey);
    EXPECT_NE(prompt()->id, id);
    for (const char *wrong : {"", "1234567", "12a4", "-1", " 12"}) {
        EXPECT_FALSE(*agents.answer(prompt()->id, wrong)) << wrong;
    }
    EXPECT_TRUE(*agents.answer(prompt()->id, "004217"));
    EXPECT_EQ(wait(passkey), "ok 4217");

    // An answer that comes too late does nothing.
    EXPECT_TRUE(*agents.answer(id, "1234"));
    EXPECT_TRUE(agents.accept(id));
    agents.refuse(id);
    settle();
    EXPECT_EQ(peer->count("org.bluez.Device1.CancelPairing"), 0U);
}

TEST_F(BluetoothAgentTest, ShowsCodesAndHowFarTheUserIs) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:02");

    tell(question("DisplayPasskey", keyboard).add("uq", 4217U, 0));
    until_prompt(BluetoothQuestion::show_passkey);
    EXPECT_EQ(prompt()->code, "004217");
    EXPECT_EQ(prompt()->entered, 0);
    EXPECT_FALSE(agents.accept(prompt()->id));
    const auto id = prompt()->id;
    tell(question("DisplayPasskey", keyboard).add("uq", 4217U, 3));
    until([&] { return prompt() && prompt()->entered == 3; });
    EXPECT_EQ(prompt()->id, id);
    // Some count past the end.
    tell(question("DisplayPasskey", keyboard).add("uq", 4217U, 65535));
    until([&] { return prompt() && prompt()->entered == 6; });
    // The user cancels on our side.
    agents.refuse(id);
    EXPECT_FALSE(prompt());
    until([&] { return peer->count("org.bluez.Device1.CancelPairing") == 1; });

    // BlueZ needs the answer before the keyboard can take the code.
    auto shown = ask(question("DisplayPinCode", keyboard).add("s", "093721"));
    EXPECT_EQ(wait(shown), "ok");
    until_prompt(BluetoothQuestion::show_pin);
    EXPECT_EQ(prompt()->code, "093721");
    // The pairing is over, so the code is not needed anymore.
    peer->change(keyboard, device, {{"Paired", value("b", 1)}});
    until([&] { return !prompt(); });
}

TEST_F(BluetoothAgentTest, ConfirmsOnlyWhenTheUserSaysSo) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    auto confirm = ask(question("RequestConfirmation").add("u", 999999U));
    until_prompt(BluetoothQuestion::confirm);
    EXPECT_EQ(prompt()->code, "999999");
    EXPECT_FALSE(agents.answer(prompt()->id, "999999"));
    settle();
    EXPECT_FALSE(confirm->arrived);
    EXPECT_TRUE(agents.accept(prompt()->id));
    EXPECT_EQ(wait(confirm), "ok");

    confirm = ask(question("RequestConfirmation").add("u", 1U));
    until_prompt(BluetoothQuestion::confirm);
    EXPECT_EQ(prompt()->code, "000001");
    agents.refuse(prompt()->id);
    EXPECT_EQ(wait(confirm), "org.bluez.Error.Rejected");
}

TEST_F(BluetoothAgentTest, RefusesNonsense) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    // No passkey has more than six digits.
    EXPECT_EQ(wait(ask(question("RequestConfirmation").add("u", 1000000U))),
              "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(question("RequestConfirmation").add("u", 4294967295U))),
              "org.bluez.Error.Rejected");
    tell(question("DisplayPasskey").add("uq", 4294967295U, 1));
    // A code that is not what it looks like.
    for (const char *code : {"", "12\u202e34", "12\u2069", "1\n2", "12345678901234567"}) {
        EXPECT_EQ(wait(ask(question("DisplayPinCode").add("s", code))), "org.bluez.Error.Rejected")
            << code;
    }
    EXPECT_EQ(wait(ask(question("RequestPinCode", radio + "/dev_9"))), "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(question("RequestPinCode", "/"))), "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(peer->method(agent, agent_path, agent_interface, "RequestPinCode")
                           .add("s", phone.c_str()))),
              "org.freedesktop.DBus.Error.InvalidArgs");
    EXPECT_EQ(wait(ask(peer->method(agent, agent_path, agent_interface, "Open"))),
              "org.freedesktop.DBus.Error.UnknownMethod");
    settle();
    EXPECT_FALSE(prompt());

    // Only BlueZ may ask.
    Peer stranger(*loop, daemon.address());
    EXPECT_EQ(wait(ask(stranger.method(agent, agent_path, agent_interface, "RequestPinCode")
                           .add("o", phone.c_str()),
                       &stranger)),
              "org.freedesktop.DBus.Error.AccessDenied");
    auto pin = ask(question("RequestPinCode"));
    until_prompt(BluetoothQuestion::enter_pin);
    EXPECT_EQ(wait(ask(stranger.method(agent, agent_path, agent_interface, "Cancel"), &stranger)),
              "org.freedesktop.DBus.Error.AccessDenied");
    settle();
    EXPECT_TRUE(prompt());
    agents.refuse(prompt()->id);
    EXPECT_EQ(wait(pin), "org.bluez.Error.Rejected");
}

TEST_F(BluetoothAgentTest, ShowsWhatTheDeviceIsCalledHonestly) {
    start_bluez();
    show();
    // Characters that turn the rest around, and a line break. D-Bus itself refuses
    // broken UTF-8, so that is tested with clean_honest_line().
    peer->change(phone, device,
                 {{"Alias", value("s", "Head\u2067phones\n\u202eevil" + std::string(400, 'x'))}});
    until([&] {
        return !bluetooth.nearby().empty() && bluetooth.nearby()[0].name.starts_with("Head");
    });
    pair("00:00:5E:00:53:01");
    auto pin = ask(question("RequestPinCode"));
    until_prompt(BluetoothQuestion::enter_pin);
    EXPECT_TRUE(prompt()->name.starts_with("Head\ufffdphones \ufffdevilxx")) << prompt()->name;
    EXPECT_LE(prompt()->name.size(), limits::name);
    agents.refuse(prompt()->id);
    EXPECT_EQ(wait(pin), "org.bluez.Error.Rejected");
}

TEST_F(BluetoothAgentTest, ShowsDirectionMarksInNamesAndCodes) {
    start_bluez();
    show();
    peer->change(phone, device, {{"Alias", value("s", "Ph\u200eone\u200f x\u061c")}});
    until([&] {
        return !bluetooth.nearby().empty() && bluetooth.nearby()[0].name.starts_with("Ph\ufffd");
    });
    pair("00:00:5E:00:53:01");
    auto confirm = ask(question("RequestConfirmation").add("u", 5U));
    until_prompt(BluetoothQuestion::confirm);
    EXPECT_EQ(prompt()->name, "Ph\ufffdone\ufffd x\ufffd");
    agents.refuse(prompt()->id);
    EXPECT_EQ(wait(confirm), "org.bluez.Error.Rejected");
    // A code to type that looks different from what it is.
    for (const char *code : {"12\u200e34", "\u200f1234", "1234\u061c"}) {
        EXPECT_EQ(wait(ask(question("DisplayPinCode").add("s", code))), "org.bluez.Error.Rejected")
            << code;
    }
    settle();
    EXPECT_FALSE(prompt());
}

TEST_F(BluetoothAgentTest, AnswersOnlyForItsOwnPairingsUnlessItIsTheDefault) {
    start_bluez();
    show();
    // A phone nearby wants to pair, and nobody here has asked for it.
    EXPECT_EQ(wait(ask(question("RequestAuthorization"))), "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(question("RequestConfirmation").add("u", 5U))), "org.bluez.Error.Rejected");
    EXPECT_EQ(
        wait(ask(question("AuthorizeService").add("s", "0000110d-0000-1000-8000-00805f9b34fb"))),
        "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(question("DisplayPinCode").add("s", "123456"))), "org.bluez.Error.Rejected");
    tell(question("DisplayPasskey").add("uq", 5U, 0));
    settle();
    EXPECT_FALSE(prompt());

    agents.set_default(true);
    until([&] { return std::ranges::count(registered, "RequestDefaultAgent") == 1; });
    auto allow = ask(question("RequestAuthorization"));
    until_prompt(BluetoothQuestion::allow_pairing);
    EXPECT_FALSE(agents.answer(prompt()->id, "1"));
    EXPECT_TRUE(agents.accept(prompt()->id));
    EXPECT_EQ(wait(allow), "ok");

    // A paired device that is not trusted wants to play sound.
    peer->change(phone, device, {{"Paired", value("b", 1)}});
    until([&] { return !bluetooth.devices().empty(); });
    auto service =
        ask(question("AuthorizeService").add("s", "0000110d-0000-1000-8000-00805f9b34fb"));
    until_prompt(BluetoothQuestion::allow_service);
    EXPECT_EQ(prompt()->service, "0000110d-0000-1000-8000-00805f9b34fb");
    agents.refuse(prompt()->id);
    EXPECT_EQ(wait(service), "org.bluez.Error.Rejected");
}

TEST_F(BluetoothAgentTest, RefusesWhatNobodyAnswers) {
    start_bluez();
    show();
    agents.set_answer_limit(300ms);
    pair("00:00:5E:00:53:01");
    const auto begin = Loop::Clock::now();
    auto confirm = ask(question("RequestConfirmation").add("u", 5U));
    EXPECT_EQ(wait(confirm), "org.bluez.Error.Canceled");
    EXPECT_GE(Loop::Clock::now() - begin, 300ms);
    EXPECT_FALSE(prompt());

    // A shown code waits again with each digit, and then ends the pairing.
    pair("00:00:5E:00:53:02");
    tell(question("DisplayPasskey", keyboard).add("uq", 7U, 0));
    until_prompt(BluetoothQuestion::show_passkey);
    const auto shown = Loop::Clock::now();
    tell(question("DisplayPasskey", keyboard).add("uq", 7U, 1));
    until([&] { return prompt() && prompt()->entered == 1; });
    const auto typed = Loop::Clock::now();
    until([&] { return !prompt(); });
    EXPECT_GE(Loop::Clock::now() - typed, 300ms);
    EXPECT_GE(Loop::Clock::now() - shown, 300ms);
    until([&] { return peer->count("org.bluez.Device1.CancelPairing") == 1; });
}

TEST_F(BluetoothAgentTest, TakesQuestionsInTurns) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    pair("00:00:5E:00:53:02");
    auto first = ask(question("RequestConfirmation").add("u", 1U));
    until_prompt(BluetoothQuestion::confirm);
    auto second = ask(question("RequestPinCode", keyboard));
    settle();
    EXPECT_EQ(prompt()->question, BluetoothQuestion::confirm);
    EXPECT_EQ(agents.prompts().size(), 1U);
    agents.refuse(prompt()->id);
    EXPECT_EQ(wait(first), "org.bluez.Error.Rejected");
    until_prompt(BluetoothQuestion::enter_pin);
    EXPECT_EQ(prompt()->device, "00:00:5E:00:53:02");

    // Too many at once.
    std::vector<std::shared_ptr<Answer>> more;
    for (int i = 0; i < 20; ++i) {
        more.push_back(ask(question("RequestConfirmation").add("u", 1U)));
    }
    until([&] {
        return std::ranges::count_if(more, [](const auto &it) { return it->arrived; }) ==
               20 - static_cast<int>(BluetoothAgent::max_requests) + 1;
    });
    for (const auto &answer : more) {
        EXPECT_TRUE(!answer->arrived || answer->text == "org.bluez.Error.Rejected");
    }
    // Stopping refuses the others.
    effects.clear();
    for (const auto &answer : more) {
        const auto text = wait(answer);
        EXPECT_TRUE(text == "org.bluez.Error.Rejected" || text == "org.bluez.Error.Canceled");
    }
    EXPECT_EQ(wait(second), "org.bluez.Error.Canceled");
}

TEST_F(BluetoothAgentTest, ForgetsWhatBluezCancels) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    pair("00:00:5E:00:53:02");
    auto pin = ask(question("RequestPinCode"));
    until_prompt(BluetoothQuestion::enter_pin);
    const auto asked = prompt()->id;
    tell(question("DisplayPasskey", keyboard).add("uq", 7U, 0));
    tell(peer->method(agent, agent_path, agent_interface, "Cancel"));
    EXPECT_EQ(wait(pin), "org.bluez.Error.Canceled");
    // The user answers just after BlueZ gave up.
    EXPECT_TRUE(*agents.answer(asked, "1234"));
    // Cancel is not about a code that is shown.
    until_prompt(BluetoothQuestion::show_passkey);
    settle();
    EXPECT_TRUE(prompt());
    tell(peer->method(agent, agent_path, agent_interface, "Release"));
    until([&] { return !prompt(); });

    // The pairing ends while a question is open.
    auto confirm = ask(question("RequestConfirmation").add("u", 2U));
    until_prompt(BluetoothQuestion::confirm);
    const auto id = prompt()->id;
    peer->refuse(pairing[0], "org.bluez.Error.AuthenticationCanceled", "Authentication Canceled");
    EXPECT_EQ(wait(confirm), "org.bluez.Error.Canceled");
    until([&] { return paired == "The pairing was cancelled"; });
    EXPECT_TRUE(agents.accept(id));
}

TEST_F(BluetoothAgentTest, RefusesQuestionsThatComeAfterItsPairing) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    peer->refuse(pairing[0], "org.bluez.Error.AuthenticationFailed", "Authentication Failed");
    until([&] { return !paired.empty(); });
    EXPECT_EQ(wait(ask(question("RequestConfirmation").add("u", 5U))), "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(question("RequestAuthorization"))), "org.bluez.Error.Rejected");
    EXPECT_EQ(wait(ask(question("RequestPinCode"))), "org.bluez.Error.Rejected");
    settle();
    EXPECT_FALSE(prompt());
}

TEST_F(BluetoothAgentTest, OnlyBluezMayEndQuestions) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    auto confirm = ask(question("RequestConfirmation").add("u", 5U));
    until_prompt(BluetoothQuestion::confirm);
    const auto id = prompt()->id;
    Peer stranger(*loop, daemon.address());
    EXPECT_EQ(wait(ask(stranger.method(agent, agent_path, agent_interface, "Release"), &stranger)),
              "org.freedesktop.DBus.Error.AccessDenied");
    settle();
    EXPECT_FALSE(confirm->arrived);
    ASSERT_TRUE(prompt());
    EXPECT_EQ(prompt()->id, id);

    // BlueZ lets the agent go while it asks.
    tell(peer->method(agent, agent_path, agent_interface, "Release"));
    EXPECT_EQ(wait(confirm), "org.bluez.Error.Canceled");
    until([&] { return !prompt(); });
    EXPECT_TRUE(agents.accept(id));
}

TEST_F(BluetoothAgentTest, SaysNothingOnceNobodyReadsThePrompts) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    auto confirm = ask(question("RequestConfirmation").add("u", 5U));
    until_prompt(BluetoothQuestion::confirm);
    effects.clear();
    EXPECT_EQ(wait(confirm), "org.bluez.Error.Canceled");
    until([&] { return registered.back() == "UnregisterAgent"; });
    // BlueZ may still ask before it hears about that.
    EXPECT_NE(wait(ask(question("RequestConfirmation").add("u", 5U))), "ok");
    EXPECT_NE(wait(ask(question("RequestAuthorization"))), "ok");
}

TEST_F(BluetoothAgentTest, CancelsQuestionsOfOthersWhenItIsNoLongerTheDefault) {
    start_bluez();
    agents.set_default(true);
    show();
    until([&] { return std::ranges::count(registered, "RequestDefaultAgent") == 1; });
    auto allow = ask(question("RequestAuthorization"));
    until_prompt(BluetoothQuestion::allow_pairing);
    const auto id = prompt()->id;
    agents.set_default(false);
    EXPECT_EQ(wait(allow), "org.bluez.Error.Canceled");
    EXPECT_FALSE(prompt());
    EXPECT_TRUE(agents.accept(id));
    EXPECT_EQ(wait(ask(question("RequestAuthorization"))), "org.bluez.Error.Rejected");
}

TEST_F(BluetoothAgentTest, ForgetsQuestionsOfABluezThatIsGone) {
    start_bluez();
    show();
    pair("00:00:5E:00:53:01");
    auto pin = ask(question("RequestPinCode"));
    until_prompt(BluetoothQuestion::enter_pin);
    const auto id = prompt()->id;
    peer.reset();
    registered.clear();
    until([&] { return !prompt(); });
    EXPECT_TRUE(*agents.answer(id, "1234"));
    start_bluez();
    until([&] { return registered.size() == 1; });
    EXPECT_EQ(registered[0], "RegisterAgent");
    EXPECT_FALSE(prompt());
}

} // namespace
} // namespace minnow
