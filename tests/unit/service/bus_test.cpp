#include "service/bus.hpp"

#include "fake_bus.hpp"
#include "service/bus_properties.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <optional>

namespace minnow {
namespace {

using namespace test;

constexpr const char *thing = "org.example.Thing";
constexpr const char *thing_path = "/org/example/Thing";

class BusCallTest : public BusTest {
  protected:
    // The answer to a call, once it is there.
    std::optional<Bus::Reply> ask(Message message, Loop::Duration limit = 20s) {
        std::optional<Bus::Reply> result;
        const auto call = bus.call(std::move(message), limit, [&](Bus::Reply reply) {
            EXPECT_FALSE(result);
            result = std::move(reply);
        });
        EXPECT_FALSE(result) << "answered before returning";
        until([&] { return result.has_value(); });
        return result;
    }
    Message method(const char *member) { return bus.method(thing, thing_path, thing, member); }
};

TEST_F(BusCallTest, ConnectsWhenNeededAndClosesWhenUnused) {
    EXPECT_FALSE(bus.connected());
    EXPECT_EQ(wakeups(10ms), 0);
    ASSERT_TRUE(
        ask(bus.method("org.freedesktop.DBus", "/", "org.freedesktop.DBus", "GetId"))->has_value());
    EXPECT_TRUE(bus.connected());
    const auto start = Loop::Clock::now();
    until([&] { return !bus.connected(); });
    EXPECT_GE(Loop::Clock::now() - start, 4s);
    // And connects again.
    EXPECT_TRUE(
        ask(bus.method("org.freedesktop.DBus", "/", "org.freedesktop.DBus", "GetId"))->has_value());
}

TEST_F(BusCallTest, CarriesArgumentsAndResults) {
    Peer peer(*loop, daemon.address(), {thing});
    peer.on_call = [&](const Message &call) {
        std::string text;
        std::int64_t number = 0;
        auto reader = call.read();
        EXPECT_TRUE(reader.read(text) && reader.read(number));
        peer.send(Bus::answer(call).add("sx", (text + "!").c_str(), number + 1));
        return true;
    };
    const auto reply = ask(method("Add").add("sx", "hello", std::int64_t{41}));
    ASSERT_TRUE(reply->has_value());
    std::string text;
    int number = 0;
    auto reader = (**reply).read();
    EXPECT_TRUE(reader.read(text) && reader.read(number));
    EXPECT_EQ(text, "hello!");
    EXPECT_EQ(number, 42);
    EXPECT_EQ(reader.type(), 0);
    EXPECT_FALSE(reader.read(number));
}

TEST_F(BusCallTest, ReportsErrorsOfTheOtherSide) {
    Peer peer(*loop, daemon.address(), {thing});
    peer.on_call = [&](const Message &call) {
        peer.refuse(call, "org.example.Tired", "Not today");
        return true;
    };
    const auto reply = ask(method("Work"));
    ASSERT_FALSE(reply->has_value());
    EXPECT_EQ(reply->error().message, "Not today");
    EXPECT_EQ(reply->error().name, "org.example.Tired");
    EXPECT_FALSE(reply->error().unsupported());
    peer.on_call = nullptr;
    EXPECT_TRUE(ask(method("Work"))->error().unsupported());
}

TEST_F(BusCallTest, ReportsMissingServicesAndInvalidCalls) {
    EXPECT_FALSE(ask(method("Work"))->has_value());
    EXPECT_EQ(ask(bus.method("not a name", "/", "org.example.Thing", "Work"))->error().name,
              SD_BUS_ERROR_INVALID_ARGS);
    EXPECT_EQ(ask(method("Work").add("o", "not a path"))->error().name, SD_BUS_ERROR_INVALID_ARGS);
}

TEST_F(BusCallTest, GivesUpOnTime) {
    Peer peer(*loop, daemon.address(), {thing});
    std::optional<Message> late;
    peer.on_call = [&](const Message &call) {
        late = call;
        return true;
    };
    const auto start = Loop::Clock::now();
    const auto reply = ask(method("Sleep"), 60ms);
    EXPECT_GE(Loop::Clock::now() - start, 60ms);
    ASSERT_FALSE(reply->has_value());
    EXPECT_TRUE(reply->error().timed_out());
    // The answer that comes too late goes nowhere.
    until([&] { return late.has_value(); });
    peer.answer(*late);
    settle();
}

TEST_F(BusCallTest, ForgetsCallsWhoseHandleIsGone) {
    Peer peer(*loop, daemon.address(), {thing});
    peer.on_call = [&](const Message &call) {
        peer.answer(call);
        return true;
    };
    int answers = 0;
    auto kept = bus.call(method("Work"), 20s, [&](const Bus::Reply &) { ++answers; });
    auto dropped = bus.call(method("Work"), 20s, [&](const Bus::Reply &) { answers += 100; });
    bus.call(method("Work"), 20s, [&](const Bus::Reply &) { answers += 10; }).detach();
    dropped.reset();
    until([&] { return answers >= 11; });
    settle();
    EXPECT_EQ(answers, 11);
    EXPECT_EQ(peer.calls.size(), 3U);
}

TEST_F(BusCallTest, HandlesOfAnsweredCallsDoNothing) {
    Peer peer(*loop, daemon.address(), {thing});
    int answers = 0;
    const auto count = [&](const Bus::Reply &) { ++answers; };
    auto done = bus.call(method("Work"), 20s, count);
    until([&] { return answers == 1; });
    // Takes the place of the first call in memory.
    const auto next = bus.call(method("Work"), 20s, count);
    done.reset();
    until([&] { return answers == 2; });
}

TEST_F(BusCallTest, AnswersMayDestroyTheirHandleAndStartOthers) {
    Peer peer(*loop, daemon.address(), {thing});
    int answers = 0;
    auto first = std::make_unique<Bus::Handle>();
    auto second = std::make_unique<Bus::Handle>();
    *first = bus.call(method("Work"), 20s, [&](const Bus::Reply &) {
        ++answers;
        first.reset();
        second.reset();
        bus.call(method("Work"), 20s, [&](const Bus::Reply &) { answers += 10; }).detach();
    });
    *second = bus.call(method("Work"), 20s, [&](const Bus::Reply &) { answers += 100; });
    until([&] { return answers >= 11; });
    settle();
    EXPECT_EQ(answers, 11);
}

TEST_F(BusCallTest, BelievesOnlyTheProgramThatWasCalled) {
    Peer peer(*loop, daemon.address());
    Peer other(*loop, daemon.address());
    Message open;
    peer.on_call = [&](const Message &call) {
        open = call;
        return true;
    };
    std::string text;
    const auto call = bus.call(bus.method(peer.name(), thing_path, thing, "Ask"), 20s,
                               [&](const Bus::Reply &reply) {
                                   ASSERT_TRUE(reply);
                                   reply->read().read(text);
                               });
    until([&] { return static_cast<bool>(open); });
    other.send(Bus::answer(open).add("s", "forged"));
    // Whatever the other program sent is here before this.
    bool passed = false;
    other.call(other.method("org.freedesktop.DBus", "/", "org.freedesktop.DBus", "GetId"),
               [&](const Message &) { passed = true; });
    until([&] { return passed; });
    settle();
    EXPECT_EQ(text, "");
    peer.send(Bus::answer(open).add("s", "real"));
    until([&] { return !text.empty(); });
    EXPECT_EQ(text, "real");
}

TEST_F(BusCallTest, FailsEverythingWhenTheBusGoesAway) {
    Peer peer(*loop, daemon.address(), {thing});
    peer.on_call = [](const Message &) { return true; };
    std::vector<bool> connection;
    const auto listener =
        bus.on_connection([&](bool connected) { connection.push_back(connected); });
    std::optional<Bus::Reply> result;
    const auto call = bus.call(method("Sleep"), 20s, [&](Bus::Reply reply) { result = reply; });
    until([&] { return !peer.calls.empty(); });
    EXPECT_EQ(connection, std::vector{true});
    daemon.stop();
    until([&] { return result.has_value(); });
    EXPECT_EQ(result->error().name, SD_BUS_ERROR_DISCONNECTED);
    EXPECT_EQ(connection, (std::vector{true, false}));
    // Calls without a bus fail in the same way.
    EXPECT_EQ(ask(method("Sleep"))->error().name, SD_BUS_ERROR_DISCONNECTED);
    daemon.start();
    until([&] { return connection.size() == 3; });
    EXPECT_TRUE(connection.back());
    EXPECT_TRUE(
        ask(bus.method("org.freedesktop.DBus", "/", "org.freedesktop.DBus", "GetId"))->has_value());
}

TEST_F(BusCallTest, SendsManyCallsLittleByLittle) {
    Peer peer(*loop, daemon.address(), {thing});
    std::vector<Message> held;
    peer.on_call = [&](const Message &call) {
        held.push_back(call);
        return true;
    };
    int answers = 0;
    int failures = 0;
    const std::size_t count = 2 * Bus::max_calls_to_one + 5;
    for (std::size_t i = 0; i < count; ++i) {
        bus.call(method("Work"), 20s,
                 [&](const Bus::Reply &reply) { ++(reply ? answers : failures); })
            .detach();
    }
    until([&] { return held.size() >= Bus::max_calls_to_one; });
    settle();
    EXPECT_EQ(held.size(), Bus::max_calls_to_one);
    // Each answer makes room for the next one.
    peer.answer(held.back());
    until([&] { return held.size() == Bus::max_calls_to_one + 1; });
    settle();
    EXPECT_EQ(held.size(), Bus::max_calls_to_one + 1);
    held.erase(held.end() - 2);
    peer.on_call = nullptr;
    for (const auto &call : held) {
        peer.answer(call);
    }
    until([&] { return answers + failures == static_cast<int>(count); });
    EXPECT_EQ(answers, static_cast<int>(Bus::max_calls_to_one) + 1);
}

TEST_F(BusCallTest, ASilentProgramDelaysNobodyElse) {
    Peer silent(*loop, daemon.address(), {thing});
    silent.on_call = [](const Message &) { return true; };
    int answers = 0;
    std::vector<Bus::Handle> open;
    for (std::size_t i = 0; i < 2 * Bus::max_calls; ++i) {
        open.push_back(bus.call(method("Sleep"), 100s, [&](const Bus::Reply &) { ++answers; }));
    }
    settle();
    Peer other(*loop, daemon.address());
    ask(bus.method(other.name(), thing_path, thing, "Work"), 100s);
    EXPECT_EQ(other.calls.size(), 1U);
    EXPECT_EQ(answers, 0);

    // All services together have a limit too.
    std::vector<std::unique_ptr<Peer>> more;
    std::size_t received = 0;
    for (std::size_t i = 0; i < Bus::max_calls / Bus::max_calls_to_one + 1; ++i) {
        auto &peer = *more.emplace_back(std::make_unique<Peer>(*loop, daemon.address()));
        peer.on_call = [&](const Message &) {
            ++received;
            return true;
        };
        for (std::size_t call = 0; call < Bus::max_calls_to_one; ++call) {
            open.push_back(bus.call(bus.method(peer.name(), thing_path, thing, "Sleep"), 100s,
                                    [&](const Bus::Reply &) { ++answers; }));
        }
    }
    until([&] { return received >= Bus::max_calls - Bus::max_calls_to_one; });
    settle();
    EXPECT_EQ(received, Bus::max_calls - Bus::max_calls_to_one);
}

TEST_F(BusCallTest, TurnsDownTooManyCalls) {
    Peer peer(*loop, daemon.address(), {thing});
    int busy = 0;
    int answers = 0;
    const std::size_t count = Bus::max_calls_to_one + Bus::max_waiting + 5;
    for (std::size_t i = 0; i < count; ++i) {
        bus.call(method("Work"), 20s,
                 [&](const Bus::Reply &reply) {
                     ++answers;
                     busy += reply.error().code == EBUSY ? 1 : 0;
                 })
            .detach();
    }
    until([&] { return answers == static_cast<int>(count); });
    EXPECT_EQ(busy, 5);
}

TEST_F(BusCallTest, ReceivesTheSignalsItAskedFor) {
    Peer peer(*loop, daemon.address());
    Peer other(*loop, daemon.address());
    std::string seen;
    const auto note = [&](const char *name) {
        return [&seen, name](const Message &signal) {
            std::string argument;
            signal.read().read(argument);
            seen += std::string(name) + ":" + argument + " ";
        };
    };
    const auto all = bus.match({.sender = peer.name()}, note("all"));
    const auto path = bus.match({.sender = peer.name(), .path = "/a/b"}, note("path"));
    const auto below =
        bus.match({.sender = peer.name(), .path = "/a/b", .below = true}, note("below"));
    const auto root = bus.match({.sender = peer.name(), .path = "/", .below = true}, note("root"));
    const auto argument = bus.match({.interface = thing, .argument = "x"}, note("argument"));
    auto dropped = bus.match({.sender = peer.name()}, note("dropped"));
    dropped.reset();
    // A rule that no signal can ever match.
    const auto invalid = bus.match({.sender = "x', type='signal"}, note("invalid"));
    settle();
    const auto emit = [](Peer &from, const char *path, const char *argument) {
        from.send(from.signal(path, thing, "Rang").add("s", argument));
    };
    emit(peer, "/a/b", "1");
    emit(peer, "/a/b/c", "2");
    emit(peer, "/a/bc", "3");
    emit(other, "/a/b", "4");
    emit(peer, "/", "x");
    until([&] { return seen.contains("argument:x"); });
    EXPECT_EQ(seen, "all:1 path:1 below:1 root:1 all:2 below:2 root:2 all:3 root:3 "
                    "all:x root:x argument:x ");
}

TEST_F(BusCallTest, StaysFairDuringAFlood) {
    Peer peer(*loop, daemon.address());
    int signals = 0;
    const auto match = bus.match({.sender = peer.name()}, [&](const Message &) { ++signals; });
    settle();
    constexpr int count = 5000;
    for (int i = 0; i < count; ++i) {
        peer.send(peer.signal("/", thing, "Rang").add("s", "again"));
    }
    int most = 0;
    int before = 0;
    until([&] {
        most = std::max(most, signals - before);
        before = signals;
        return signals == count;
    });
    EXPECT_LE(most, 64);
}

TEST_F(BusCallTest, OffersObjects) {
    static const sd_bus_vtable table[] = {
        Bus::Table::start(), Bus::Table::method("Double", "i", "i"),
        Bus::Table::method("Later", "", ""), Bus::Table::property("Color", "s"), Bus::Table::end()};
    std::optional<Message> later;
    auto object = bus.serve(thing_path, thing,
                            {.table = table,
                             .call =
                                 [&](const Message &call) {
                                     int number = 0;
                                     if (call.member() == "Later") {
                                         later = call;
                                     } else if (call.read().read(number)) {
                                         bus.send(Bus::answer(call).add("i", number * 2));
                                     }
                                 },
                             .property =
                                 [](std::string_view name, Message &value) {
                                     EXPECT_EQ(name, "Color");
                                     value.add("s", "red");
                                 }});
    std::optional<bool> owned;
    auto claim = std::make_unique<NameClaim>(bus, thing, [&](bool now) { owned = now; });
    until([&] { return owned.has_value(); });
    EXPECT_EQ(owned, true);

    Peer peer(*loop, daemon.address());
    std::optional<Message> reply;
    const auto call = [&](const Message &message) {
        reply.reset();
        peer.call(message, [&](const Message &answer) { reply = answer; });
    };
    call(peer.method(thing, thing_path, thing, "Double").add("i", 21));
    until([&] { return reply.has_value(); });
    int number = 0;
    EXPECT_TRUE(reply->read().read(number));
    EXPECT_EQ(number, 42);

    call(peer.method(thing, thing_path, "org.freedesktop.DBus.Properties", "Get")
             .add("ss", thing, "Color"));
    until([&] { return reply.has_value(); });
    std::string color;
    auto reader = reply->read();
    reader.inside([&](Reader &) { reader.read(color); });
    EXPECT_EQ(color, "red");

    // Wrong arguments and paths never reach us.
    call(peer.method(thing, thing_path, thing, "Double").add("s", "21"));
    until([&] { return reply.has_value(); });
    EXPECT_TRUE(sd_bus_message_get_error(reply->get()));
    call(peer.method(thing, "/elsewhere", thing, "Double").add("i", 1));
    until([&] { return reply.has_value(); });
    EXPECT_STREQ(sd_bus_message_get_error(reply->get())->name, SD_BUS_ERROR_UNKNOWN_OBJECT);

    // An answer may take its time.
    call(peer.method(thing, thing_path, thing, "Later"));
    until([&] { return later.has_value(); });
    settle();
    EXPECT_FALSE(reply);
    bus.refuse(*later, "org.example.No", "Changed my mind");
    until([&] { return reply.has_value(); });
    EXPECT_STREQ(sd_bus_message_get_error(reply->get())->message, "Changed my mind");

    object.reset();
    call(peer.method(thing, thing_path, thing, "Double").add("i", 21));
    until([&] { return reply.has_value(); });
    EXPECT_TRUE(sd_bus_message_get_error(reply->get()));
    claim.reset();
    // The bus may hear the peer before us, and then the name is still ours.
    settle();
    call(peer.method(thing, thing_path, thing, "Double").add("i", 21));
    until([&] { return reply.has_value(); });
    EXPECT_STREQ(sd_bus_message_get_error(reply->get())->name, SD_BUS_ERROR_SERVICE_UNKNOWN);
}

TEST_F(BusCallTest, TakesANameWhenItsOwnerLeaves) {
    auto peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{thing});
    std::string log;
    const NameClaim claim(bus, thing, [&](bool owned) { log += owned ? "mine " : "lost "; });
    settle();
    EXPECT_FALSE(claim.owned());
    peer.reset();
    until([&] { return claim.owned(); });
    daemon.stop();
    until([&] { return !claim.owned(); });
    daemon.start();
    until([&] { return claim.owned(); });
    EXPECT_EQ(log, "mine lost mine ");
}

TEST_F(BusCallTest, FollowsTheOwnerOfAName) {
    std::vector<std::string> owners;
    auto watch = std::make_unique<NameWatch>(
        bus, thing, false, [&](const std::string &owner) { owners.push_back(owner); });
    until([&] { return owners.size() == 1; });
    EXPECT_EQ(owners[0], "");
    auto peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{thing});
    until([&] { return owners.size() == 2; });
    EXPECT_EQ(owners[1], peer->name());
    peer.reset();
    until([&] { return owners.size() == 3; });
    EXPECT_EQ(owners[2], "");

    // Somebody was there before us, and hands the name over to another.
    peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{thing});
    owners.clear();
    watch = std::make_unique<NameWatch>(bus, thing, false,
                                        [&](const std::string &owner) { owners.push_back(owner); });
    until([&] { return owners.size() == 1; });
    EXPECT_EQ(owners[0], peer->name());
    Peer next(*loop, daemon.address());
    EXPECT_EQ(sd_bus_request_name(next.bus(), thing, SD_BUS_NAME_QUEUE), 0);
    peer.reset();
    until([&] { return owners.size() == 2; });
    EXPECT_EQ(owners[1], next.name());

    daemon.stop();
    until([&] { return owners.size() == 3; });
    EXPECT_EQ(owners[2], "");
    // It keeps trying to connect.
    quiet = false;
}

TEST_F(BusCallTest, StartsAServiceIfAsked) {
    if (Daemon::wants_broker()) {
        GTEST_SKIP() << "dbus-broker needs systemd to start programs";
    }
    const std::string name = "org.example.Lazy";
    const auto proof = add_lazy_service(name);
    std::optional<std::string> owner;
    const NameWatch patient(bus, name, false, [&](const std::string &now) { owner = now; });
    until([&] { return owner.has_value(); });
    EXPECT_FALSE(ask(bus.method(name, "/", thing, "Work"))->has_value());
    EXPECT_FALSE(std::filesystem::exists(proof));

    EXPECT_FALSE(ask(bus.method(name, "/", thing, "Work").may_start())->has_value());
    until([&] { return std::filesystem::exists(proof); });
    std::filesystem::remove(proof);
    owner.reset();
    const NameWatch eager(bus, name, true, [&](const std::string &now) { owner = now; });
    until([&] { return owner.has_value(); });
    EXPECT_EQ(owner, "");
    EXPECT_TRUE(std::filesystem::exists(proof));
}

struct Values {
    std::string name = "unnamed";
    double level = -1;
    std::uint32_t size = 0;
    bool open = false;
    std::vector<std::string> tags;
    std::optional<std::int64_t> length;
    bool operator==(const Values &) const = default;
};

constexpr Property value_table[] = {
    property<&Values::name>("Name"), property<&Values::level>("Level"),
    property<&Values::size>("Size"), property<&Values::open>("Open"),
    property<&Values::tags>("Tags"), property<&Values::length>("Length"),
};

class MirrorTest : public BusTest {
  protected:
    void create() {
        mirror = std::make_unique<Mirror>(bus, Mirror::Target{peer.name(), thing_path, thing},
                                          value_table, &values, [this] { ++changes; });
    }
    Peer peer{*loop, daemon.address()};
    Values values;
    int changes = 0;
    std::unique_ptr<Mirror> mirror;
};

TEST_F(MirrorTest, KeepsPropertiesUpToDate) {
    peer.objects[thing_path][thing] = {
        {"Name", value("s", "lamp")},       {"Level", value("d", 0.5)},
        {"Size", value("u", 7U)},           {"Open", value("b", 1)},
        {"Tags", value("as", 2, "a", "b")}, {"Unknown", value("(ii)", 1, 2)}};
    create();
    EXPECT_FALSE(mirror->loaded());
    until([&] { return changes == 1; });
    EXPECT_TRUE(mirror->loaded());
    EXPECT_EQ(values, (Values{"lamp", 0.5, 7, true, {"a", "b"}, std::nullopt}));

    peer.change(thing_path, thing, {{"Level", value("d", 0.75)}, {"Length", value("t", 9UL)}});
    until([&] { return changes == 2; });
    EXPECT_EQ(values.level, 0.75);
    EXPECT_EQ(values.length, 9);
    EXPECT_EQ(values.name, "lamp");

    // Values that stay the same, and other interfaces, are no change.
    peer.change(thing_path, thing, {{"Level", value("d", 0.75)}});
    peer.change(thing_path, "org.example.Other", {{"Level", value("d", 1.0)}});
    settle();
    EXPECT_EQ(changes, 2);
    EXPECT_EQ(peer.count("GetAll /org/example/Thing"), 1U);
}

TEST_F(MirrorTest, AsksAgainWhenAValueIsNoLongerValid) {
    peer.objects[thing_path][thing] = {{"Name", value("s", "lamp")}, {"Size", value("u", 7U)}};
    create();
    until([&] { return changes == 1; });
    peer.objects[thing_path][thing] = {{"Size", value("u", 8U)}};
    peer.invalidate(thing_path, thing, "Unknown");
    settle();
    EXPECT_EQ(peer.count("GetAll /org/example/Thing"), 1U);
    for (int i = 0; i < 20; ++i) {
        peer.invalidate(thing_path, thing, "Size");
    }
    until([&] { return changes == 2; });
    settle();
    EXPECT_EQ(values.size, 8U);
    // Gone from the answer, so back to the default.
    EXPECT_EQ(values.name, "unnamed");
    // Twenty signals, but far fewer questions.
    EXPECT_LE(peer.count("GetAll /org/example/Thing"), 4U);
}

TEST_F(MirrorTest, TreatsWrongTypesAsMissing) {
    peer.objects[thing_path][thing] = {{"Name", value("s", "lamp")},
                                       {"Level", value("d", 0.5)},
                                       {"Size", value("u", 7U)},
                                       {"Tags", value("as", 1, "a")}};
    create();
    until([&] { return changes == 1; });
    peer.change(thing_path, thing,
                {{"Name", value("i", 5)},
                 {"Level", value("d", std::numeric_limits<double>::quiet_NaN())},
                 {"Size", value("i", -1)},
                 {"Open", value("s", "yes")},
                 {"Tags", value("ai", 1, 5)},
                 {"Length", value("t", ~0UL)}});
    until([&] { return changes == 2; });
    EXPECT_EQ(values, Values{});
    // Other kinds of numbers are fine.
    peer.change(thing_path, thing,
                {{"Level", value("i", 3)}, {"Size", value("x", 4L)}, {"Length", value("y", 5)}});
    until([&] { return changes == 3; });
    EXPECT_EQ(values.level, 3);
    EXPECT_EQ(values.size, 4U);
    EXPECT_EQ(values.length, 5);
}

TEST_F(MirrorTest, LimitsTextAndLists) {
    const std::string text = std::string(limits::text - 1, 'a') + "\xc3\xa4";
    Value many = [](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "as");
        sd_bus_message_open_container(message, 'a', "s");
        for (std::size_t i = 0; i < limits::list + 10; ++i) {
            sd_bus_message_append(message, "s", "x");
        }
        sd_bus_message_close_container(message);
        sd_bus_message_close_container(message);
    };
    peer.objects[thing_path][thing] = {{"Name", value("s", text)}, {"Tags", many}};
    create();
    until([&] { return changes == 1; });
    // The last character does not fit, and is not cut in half.
    EXPECT_EQ(values.name, std::string(limits::text - 1, 'a'));
    EXPECT_EQ(values.tags.size(), limits::list);
}

TEST_F(MirrorTest, SaysWhyThereAreNoValues) {
    create();
    until([&] { return changes == 1; });
    EXPECT_FALSE(mirror->loaded());
    ASSERT_TRUE(mirror->error());
    EXPECT_TRUE(mirror->error()->unsupported());
    // The object appears after all, and says so.
    peer.change(thing_path, thing, {{"Size", value("u", 3U)}});
    until([&] { return mirror->loaded(); });
    EXPECT_EQ(values.size, 3U);
    EXPECT_FALSE(mirror->error());
}

TEST_F(MirrorTest, TriesAgainAfterBadAnswers) {
    int answers = 0;
    peer.objects[thing_path][thing] = {{"Size", value("u", 7U)}};
    peer.on_call = [&](const Message &call) {
        if (++answers == 1) {
            peer.send(Bus::answer(call).add("s", "garbage"));
        } else if (answers == 2) {
            peer.refuse(call, "org.example.Busy");
        }
        return answers < 3;
    };
    create();
    until([&] { return changes == 1; });
    EXPECT_FALSE(mirror->loaded());
    EXPECT_EQ(mirror->error()->message, "The answer was not a list of properties");
    until([&] { return mirror->loaded(); });
    EXPECT_EQ(values.size, 7U);
    EXPECT_EQ(answers, 3);
}

TEST_F(MirrorTest, MayBeDestroyedByItsOwnCallback) {
    peer.objects[thing_path][thing] = {{"Size", value("u", 7U)}};
    for (const int when : {1, 2}) {
        int calls = 0;
        auto own = std::make_unique<std::unique_ptr<Mirror>>();
        *own = std::make_unique<Mirror>(bus, Mirror::Target{peer.name(), thing_path, thing},
                                        value_table, &values, [&, when] {
                                            if (++calls == when) {
                                                own.reset();
                                            }
                                        });
        until([&] { return calls == 1; });
        peer.change(thing_path, thing, {{"Size", value("u", 7U + static_cast<unsigned>(when))}});
        until([&] { return calls == when; });
        settle();
        EXPECT_EQ(calls, when);
    }
}

TEST_F(MirrorTest, ObjectListsFollowEveryObject) {
    std::map<std::string, Values> objects;
    int done = 0;
    peer.objects["/a"][thing] = {{"Size", value("u", 1U)}};
    peer.objects["/a"]["org.example.Other"] = {{"Size", value("u", 100U)}};
    peer.objects["/b"][thing] = {{"Size", value("u", 2U)}, {"Name", value("s", "b")}};
    const ObjectList list(
        bus, peer.name(), "/",
        [&](std::string_view path, std::string_view interface, Reader *properties, bool all) {
            if (interface != thing) {
                return;
            }
            if (!properties) {
                objects.erase(std::string(path));
            } else {
                read_properties(*properties, value_table, &objects[std::string(path)], all);
            }
        },
        [&](bool loaded) {
            EXPECT_TRUE(loaded);
            ++done;
        });
    until([&] { return done == 1; });
    ASSERT_EQ(objects.size(), 2U);
    EXPECT_EQ(objects["/a"].size, 1U);
    EXPECT_EQ(objects["/b"].name, "b");

    peer.change("/b", thing, {{"Size", value("u", 3U)}});
    peer.add("/c", {{thing, {{"Size", value("u", 4U)}}}});
    peer.remove("/a", {thing, "org.example.Other"});
    until([&] { return done == 4; });
    ASSERT_EQ(objects.size(), 2U);
    EXPECT_EQ(objects["/b"].size, 3U);
    EXPECT_EQ(objects["/b"].name, "b");
    EXPECT_EQ(objects["/c"].size, 4U);

    peer.objects["/c"][thing] = {{"Size", value("u", 5U)}};
    peer.invalidate("/c", thing, "Size");
    until([&] { return objects["/c"].size == 5U; });
}

TEST_F(MirrorTest, ObjectListsReportFailure) {
    std::optional<bool> loaded;
    peer.on_call = [&](const Message &call) {
        peer.send(Bus::answer(call).add("as", 1, "garbage"));
        return true;
    };
    const ObjectList list(
        bus, peer.name(), "/", [](std::string_view, std::string_view, Reader *, bool) { FAIL(); },
        [&](bool now) { loaded = now; });
    until([&] { return loaded.has_value(); });
    EXPECT_FALSE(*loaded);
}

TEST(CutTest, KeepsCharactersWhole) {
    EXPECT_EQ(cut("abc", 5), "abc");
    EXPECT_EQ(cut("abc", 2), "ab");
    EXPECT_EQ(cut("a\xc3\xa4z", 2), "a");
    EXPECT_EQ(cut("a\xc3\xa4z", 3), "a\xc3\xa4");
    EXPECT_EQ(cut("\xf0\x9f\x98\x80", 3), "");
    EXPECT_EQ(cut("\x80\x80\x80", 2), "");
}

} // namespace
} // namespace minnow
