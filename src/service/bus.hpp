#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "base/limits.hpp"
#include "base/loop.hpp"
#include "service/systemd.hpp"

#include <concepts>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// D-Bus without waiting. Every answer arrives later, through the loop, and
// callbacks run when sd-bus is done, so they may destroy anything but the Bus.
//
// Bus is the connection. bus_properties.hpp has what most services need on top
// of it: names that come and go, copies of properties, and lists of objects.
namespace minnow {

struct BusError : Error {
    // The D-Bus name, such as org.freedesktop.DBus.Error.UnknownMethod.
    std::string name;

    // The other side does not have this method, object or interface.
    bool unsupported() const noexcept;
    bool timed_out() const noexcept;
    // The user may not do this, or has given no password.
    bool denied() const noexcept;
    // There is no such service, or no connection to the bus.
    bool unavailable() const noexcept;
};

// Shortens text without splitting a character.
std::string cut(std::string_view text, std::size_t limit);

// Reads the values of a message in order. Nothing is trusted: a value of
// another type is left where it is and the function returns false.
class Reader {
  public:
    // Starts at the beginning of the message, which must outlive the reader.
    explicit Reader(sd_bus_message *message) noexcept;

    bool read(bool &value);
    // Any D-Bus number that fits.
    template <std::integral T> bool read(T &value) {
        const auto number = integer(std::numeric_limits<T>::min(), std::numeric_limits<T>::max());
        if (number) {
            value = static_cast<T>(*number);
        }
        return number.has_value();
    }
    // Never infinite or NaN.
    bool read(double &value);
    // Text, object paths and signatures. Valid as long as the message.
    bool read(std::string_view &value);
    // At most limits::text.
    bool read(std::string &value);
    // At most limits::list items.
    bool read(std::vector<std::string> &values);
    bool read(Fd &value);
    // An array of bytes inside the message.
    bool read(std::span<const std::uint8_t> &value);
    template <typename T> bool read(std::optional<T> &value) {
        T result{};
        if (!read(result)) {
            return false;
        }
        value = std::move(result);
        return true;
    }

    // The type letter of the next value, or 0 at the end.
    char type();
    // Calls each() for every element of an array, which should read that element.
    template <typename Each> bool array(Each &&each) {
        if (type() != 'a' || !enter()) {
            return false;
        }
        while (more()) {
            const auto before = taken_;
            each(*this);
            if (taken_ == before && !skip()) {
                break;
            }
        }
        return leave();
    }
    // Reads the inside of a struct or variant.
    template <typename Inside> bool inside(Inside &&inside) {
        if (const char next = type(); (next != 'r' && next != 'v' && next != 'e') || !enter()) {
            return false;
        }
        inside(*this);
        return leave();
    }
    // Calls each(key, value) for a dictionary with text keys. Variants are opened.
    template <typename Each> bool dictionary(Each &&each) {
        if (!at_dictionary()) {
            return false;
        }
        const auto entry = [&](Reader &) {
            std::string_view key;
            if (!read(key)) {
                return;
            }
            if (type() != 'v') {
                each(key, *this);
            } else if (enter()) {
                each(key, *this);
                leave();
            }
        };
        return array([&](Reader &) { inside(entry); });
    }
    bool skip();

  private:
    std::optional<std::int64_t> integer(std::int64_t least, std::uint64_t most);
    bool at_dictionary();
    bool enter();
    // Skips what was not read.
    bool leave();
    bool more();

    sd_bus_message *message_;
    // Counts what was read, to notice when a callback read nothing.
    unsigned taken_ = 0;
    // Set when a damaged message cannot be read any further.
    bool broken_ = false;
};

// Shares ownership of an sd-bus message.
class Message {
  public:
    Message() noexcept = default;
    static Message adopt(sd_bus_message *message) noexcept;
    Message(const Message &other) noexcept;
    Message(Message &&other) noexcept : message_(std::exchange(other.message_, nullptr)) {}
    Message &operator=(Message other) noexcept {
        std::swap(message_, other.message_);
        return *this;
    }
    ~Message();

    explicit operator bool() const noexcept { return message_ != nullptr; }
    sd_bus_message *get() const noexcept { return message_; }

    std::string_view sender() const noexcept;
    std::string_view path() const noexcept;
    std::string_view interface() const noexcept;
    std::string_view member() const noexcept;
    Reader read() const noexcept { return Reader(message_); }

    // Adds values in the way sd_bus_message_append() describes. If one is not
    // valid, the message becomes empty and sending it fails.
    template <typename... Values> Message &add(const char *types, Values... values) {
        static_assert((std::is_scalar_v<Values> && ...));
        if (message_) {
            check(sd_bus_message_append(message_, types, values...));
        }
        return *this;
    }
    Message &open(char type, const char *contents);
    Message &close();
    // Lets the service ask the user for a password first, if it needs one.
    Message &may_ask() noexcept;
    // Lets the bus start the service if it is not running. Only for what a user
    // asked for: a service may be off for a reason, or stop another one.
    Message &may_start() noexcept;
    // Overwrites the memory of the message when it is freed.
    Message &secret() noexcept;
    void check(int result) noexcept;

  private:
    sd_bus_message *message_ = nullptr;
};

// Which signals to receive. Empty fields accept anything.
struct Rule {
    // The unique name, such as ":1.5".
    std::string sender = {};
    std::string path = {};
    // Also accept objects below the path.
    bool below = false;
    const char *interface = "";
    const char *member = "";
    // The first argument of the signal, if that is text.
    std::string argument = {};
    // Also accept names below the argument: "a.b" accepts "a.b.c".
    bool names_below = false;
};

// One connection to the session or system bus. It connects when something
// first needs it, and closes soon after the last handle is gone.
class Bus {
  public:
    enum class Kind { session, system };
    using Duration = Loop::Duration;
    using Reply = std::expected<Message, BusError>;

    Bus(Loop &loop, Kind kind);
    Bus(Loop &loop, std::string address);
    ~Bus();
    // The connection that everything on this loop shares.
    static std::shared_ptr<Bus> shared(Loop &loop, Kind kind);
    Bus(const Bus &) = delete;
    Bus &operator=(const Bus &) = delete;

    Loop &loop() const noexcept { return loop_; }
    bool connected() const noexcept { return bus_ != nullptr; }

    // Keeps a call, a signal rule or an exported object alive. Once a call has
    // been answered, its handle does nothing.
    class Handle {
      public:
        Handle() noexcept = default;
        Handle(Handle &&other) noexcept : bus_(other.bus_), id_(std::exchange(other.id_, 0)) {}
        Handle &operator=(Handle &&other) noexcept;
        ~Handle() { reset(); }
        void reset() noexcept;
        // Lets a call finish without the handle.
        void detach() noexcept { id_ = 0; }
        explicit operator bool() const noexcept { return id_ != 0; }

      private:
        friend Bus;
        Handle(Bus &bus, std::uint64_t id) noexcept : bus_(&bus), id_(id) {}
        Bus *bus_ = nullptr;
        std::uint64_t id_ = 0;
    };

    // Send the message at once. It is empty if there is no connection. A call
    // fails if the service is not running, see Message::may_start().
    Message method(const std::string &service, const std::string &path, const char *interface,
                   const char *member);
    Message signal(const char *path, const char *interface, const char *member);

    // Calls a method. The callback runs exactly once, never during call(), with
    // the answer or the reason why there is none. After the limit that is a
    // timeout. Destroying the handle forgets the call.
    [[nodiscard]] Handle call(Message message, Duration limit, std::function<void(Reply)> callback);
    // Calls a method that only succeeds or fails. The callback may be empty. It
    // runs even if the caller is gone by then, so it must not depend on it.
    using Done = std::function<void(std::expected<void, BusError>)>;
    void run(Message message, Duration limit, Done done);
    // Sends a message that needs no answer.
    void send(Message message);

    // Receives signals until the handle is gone, also after a reconnect.
    [[nodiscard]] Handle match(Rule rule, std::function<void(const Message &)> callback);

    // Describes an exported object. The table must stay valid:
    //   static const sd_bus_vtable table[] = {
    //       Bus::Table::start(), Bus::Table::method("Open", "s", "o"),
    //       Bus::Table::property("Version", "i"), Bus::Table::signal("Changed", "s"),
    //       Bus::Table::end()};
    struct Table {
        static sd_bus_vtable start();
        static sd_bus_vtable method(const char *name, const char *arguments, const char *result);
        static sd_bus_vtable property(const char *name, const char *type);
        static sd_bus_vtable signal(const char *name, const char *arguments);
        static sd_bus_vtable end();
    };
    struct Object {
        const sd_bus_vtable *table = nullptr;
        // Answers one call with answer() or refuse(), at once or later.
        std::function<void(Message call)> call;
        // Adds the value of a property. It must not touch the bus.
        std::function<void(std::string_view name, Message &value)> property;
    };
    // Lets other programs call an object of ours.
    [[nodiscard]] Handle serve(const char *path, const char *interface, Object object);
    static Message answer(const Message &call);
    void refuse(const Message &call, const char *name, const char *text);

    // Handles what arrives without the loop, for the last words of a program that
    // ends. Returns false after the deadline or without a connection.
    bool wait(Loop::Clock::time_point deadline);

    // Hears about connecting (true) and losing the connection or failing to
    // connect (false). The first call says how things are now.
    [[nodiscard]] Handle on_connection(std::function<void(bool connected)> callback);

    // Hears about errors that belong to no call, such as too many signal rules or
    // a missing library.
    std::function<void(const Error &)> on_problem;

    // More calls than this wait until others are answered, and too many of those
    // fail. dbus-daemon allows 128 at a time. One service gets a small part, so
    // that nobody has to wait for a program that never answers.
    static constexpr std::size_t max_calls = 120;
    static constexpr std::size_t max_calls_to_one = 16;
    static constexpr std::size_t max_waiting = 4096;
    // How long to wait for data, and for the effect of a click.
    static constexpr Duration patient = std::chrono::seconds(25);
    static constexpr Duration quick = std::chrono::seconds(2);

  private:
    struct Entry;
    struct Call;
    struct Match;
    struct Served;
    struct Listener;

    bool connect();
    bool update_watch();
    void disconnect() noexcept;
    void lost();
    void retry_later();
    void ready();
    void dispatch(const Message &message);
    void finish_calls();
    void tell_listeners();
    void rearm();
    void add_rule(const Match &match);
    void export_object(Served &served);
    void send_waiting();
    Handle keep(std::unique_ptr<Entry> entry);
    void drop(std::uint64_t id) noexcept;
    void clean_up() noexcept;
    template <typename Kind, typename Each> void for_each(Each &&each);

    Loop &loop_;
    std::string address_;
    sd_bus *bus_ = nullptr;
    // Sorted by id, because new ones are added at the end.
    std::vector<std::unique_ptr<Entry>> entries_;
    std::uint64_t last_id_ = 0;
    Loop::Watch watch_;
    int fd_ = -1;
    std::uint32_t events_ = 0;
    Loop::Timer timer_;
    Loop::Timer idle_;
    Loop::Timer retry_;
    int retries_ = 0;
    bool complained_ = false;
    int depth_ = 0;
};

} // namespace minnow
