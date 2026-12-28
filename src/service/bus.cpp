#include "service/bus.hpp"

#include "service/log_problem.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <poll.h>
#include <sys/epoll.h>
#include <utility>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr auto idle_time = 5s;
// Messages handled before other parts of Minnow get a turn.
constexpr int batch = 64;
// After that many failures in a row, only a new use tries again.
constexpr int max_retries = 7;

constexpr const char *daemon_name = "org.freedesktop.DBus";
constexpr const char *daemon_path = "/org/freedesktop/DBus";

std::string_view view(const char *text) noexcept {
    return text ? std::string_view(text) : std::string_view();
}

std::string environment(const char *name) {
    const char *value = std::getenv(name);
    return value ? value : "";
}

std::string default_address(Bus::Kind kind) {
    if (kind == Bus::Kind::system) {
        const auto address = environment("DBUS_SYSTEM_BUS_ADDRESS");
        return address.empty() ? "unix:path=/run/dbus/system_bus_socket" : address;
    }
    if (auto address = environment("DBUS_SESSION_BUS_ADDRESS"); !address.empty()) {
        return address;
    }
    const auto folder = environment("XDG_RUNTIME_DIR");
    if (folder.empty()) {
        return {};
    }
    // The address format allows few characters unescaped.
    std::string address = "unix:path=";
    constexpr std::string_view hex = "0123456789abcdef";
    for (const char c : folder) {
        const auto byte = static_cast<unsigned char>(c);
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            view("-_/.").contains(c)) {
            address += c;
        } else {
            address += {'%', hex[byte >> 4], hex[byte & 15]};
        }
    }
    return address + "/bus";
}

BusError local_error(std::string message, int code, const char *name) {
    return {{std::move(message), code}, name};
}

// Why a call never reached the other side, as an errno value.
BusError unsent_error(int problem) {
    switch (problem) {
    case EINVAL:
        return local_error("The D-Bus call was not valid", problem, SD_BUS_ERROR_INVALID_ARGS);
    case EBUSY:
        return local_error("Too many D-Bus calls are waiting", problem,
                           SD_BUS_ERROR_LIMITS_EXCEEDED);
    default:
        return local_error(load_systemd() ? "There is no connection to the D-Bus"
                                          : load_systemd().error().message,
                           problem, SD_BUS_ERROR_DISCONNECTED);
    }
}

BusError remote_error(sd_bus_message *message) {
    const auto *error = sd_bus_message_get_error(message);
    BusError result;
    result.code = sd_bus_message_get_errno(message);
    result.name = cut(view(error ? error->name : nullptr), limits::name);
    result.message = cut(view(error ? error->message : nullptr), limits::name);
    if (result.message.empty()) {
        result.message = result.name;
    }
    return result;
}

} // namespace

bool BusError::unsupported() const noexcept {
    return name == SD_BUS_ERROR_UNKNOWN_METHOD || name == SD_BUS_ERROR_UNKNOWN_OBJECT ||
           name == SD_BUS_ERROR_UNKNOWN_INTERFACE || name == SD_BUS_ERROR_NOT_SUPPORTED;
}

bool BusError::timed_out() const noexcept {
    return name == SD_BUS_ERROR_TIMEOUT || name == SD_BUS_ERROR_NO_REPLY;
}

bool BusError::denied() const noexcept {
    // Services have names of their own for it, such as the one of NetworkManager.
    return name == SD_BUS_ERROR_INTERACTIVE_AUTHORIZATION_REQUIRED ||
           name.ends_with(".AccessDenied") || name.ends_with(".PermissionDenied") ||
           name.ends_with(".NotAuthorized");
}

bool BusError::unavailable() const noexcept {
    return name == SD_BUS_ERROR_SERVICE_UNKNOWN || name == SD_BUS_ERROR_NAME_HAS_NO_OWNER ||
           name == SD_BUS_ERROR_DISCONNECTED;
}

std::string cut(std::string_view text, std::size_t limit) {
    if (text.size() > limit) {
        while (limit > 0 && (static_cast<unsigned char>(text[limit]) & 0xC0) == 0x80) {
            --limit;
        }
        text = text.substr(0, limit);
    }
    return std::string(text);
}

Reader::Reader(sd_bus_message *message) noexcept : message_(message) {
    broken_ = !message || sd_bus_message_rewind(message, true) < 0;
}

char Reader::type() {
    char type = 0;
    if (broken_ || sd_bus_message_peek_type(message_, &type, nullptr) <= 0) {
        return 0;
    }
    return type;
}

bool Reader::at_dictionary() {
    char type = 0;
    const char *contents = nullptr;
    return !broken_ && sd_bus_message_peek_type(message_, &type, &contents) > 0 && type == 'a' &&
           contents && contents[0] == '{';
}

bool Reader::enter() {
    char type = 0;
    const char *contents = nullptr;
    if (broken_ || sd_bus_message_peek_type(message_, &type, &contents) <= 0 || !contents ||
        sd_bus_message_enter_container(message_, type, contents) <= 0) {
        return false;
    }
    ++taken_;
    return true;
}

bool Reader::more() {
    return !broken_ && sd_bus_message_at_end(message_, false) == 0;
}

bool Reader::skip() {
    if (broken_ || sd_bus_message_skip(message_, nullptr) < 0) {
        broken_ = true;
        return false;
    }
    ++taken_;
    return true;
}

bool Reader::leave() {
    while (more() && skip()) {
    }
    if (broken_ || sd_bus_message_exit_container(message_) < 0) {
        broken_ = true;
    }
    return !broken_;
}

bool Reader::read(bool &value) {
    int number = 0;
    if (type() != 'b' || sd_bus_message_read_basic(message_, 'b', &number) <= 0) {
        return false;
    }
    ++taken_;
    value = number != 0;
    return true;
}

std::optional<std::int64_t> Reader::integer(std::int64_t least, std::uint64_t most) {
    union {
        std::uint8_t y;
        std::int16_t n;
        std::uint16_t q;
        std::int32_t i;
        std::uint32_t u;
        std::int64_t x;
        std::uint64_t t;
    } raw{.t = 0};
    const char kind = type();
    if (kind == 0 || !std::strchr("ynqiuxt", kind) ||
        sd_bus_message_read_basic(message_, kind, &raw) <= 0) {
        return std::nullopt;
    }
    ++taken_;
    std::int64_t value = 0;
    switch (kind) {
    case 'y':
        value = raw.y;
        break;
    case 'n':
        value = raw.n;
        break;
    case 'q':
        value = raw.q;
        break;
    case 'i':
        value = raw.i;
        break;
    case 'u':
        value = raw.u;
        break;
    case 'x':
        value = raw.x;
        break;
    default:
        // Reinterpreted by the caller if it wants all 64 bits.
        if (raw.t > most) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(raw.t);
    }
    if (value < least || (value > 0 && static_cast<std::uint64_t>(value) > most)) {
        return std::nullopt;
    }
    return value;
}

bool Reader::read(double &value) {
    if (type() != 'd') {
        std::int64_t whole = 0;
        if (!read(whole)) {
            return false;
        }
        value = static_cast<double>(whole);
        return true;
    }
    double number = 0;
    if (sd_bus_message_read_basic(message_, 'd', &number) <= 0) {
        return false;
    }
    ++taken_;
    if (!std::isfinite(number)) {
        return false;
    }
    value = number;
    return true;
}

bool Reader::read(std::string_view &value) {
    const char kind = type();
    const char *text = nullptr;
    if ((kind != 's' && kind != 'o' && kind != 'g') ||
        sd_bus_message_read_basic(message_, kind, static_cast<void *>(&text)) <= 0) {
        return false;
    }
    ++taken_;
    value = view(text);
    return true;
}

bool Reader::read(std::string &value) {
    std::string_view text;
    if (!read(text)) {
        return false;
    }
    value = cut(text, limits::text);
    return true;
}

bool Reader::read(std::vector<std::string> &values) {
    std::vector<std::string> result;
    bool suitable = true;
    if (!array([&](Reader &) {
            std::string value;
            if (!read(value)) {
                suitable = false;
            } else if (result.size() < limits::list) {
                result.push_back(std::move(value));
            }
        }) ||
        !suitable) {
        return false;
    }
    values = std::move(result);
    return true;
}

bool Reader::read(Fd &value) {
    int fd = -1;
    if (type() != 'h' || sd_bus_message_read_basic(message_, 'h', &fd) <= 0) {
        return false;
    }
    ++taken_;
    // The message closes its own descriptor.
    value.reset(fcntl(fd, F_DUPFD_CLOEXEC, 3));
    return static_cast<bool>(value);
}

bool Reader::read(std::span<const std::uint8_t> &value) {
    const void *data = nullptr;
    std::size_t size = 0;
    if (broken_ || sd_bus_message_verify_type(message_, 'a', "y") <= 0 ||
        sd_bus_message_read_array(message_, 'y', &data, &size) < 0) {
        return false;
    }
    ++taken_;
    value = {static_cast<const std::uint8_t *>(data), size};
    return true;
}

Message Message::adopt(sd_bus_message *message) noexcept {
    Message result;
    result.message_ = message;
    return result;
}

Message::Message(const Message &other) noexcept
    : message_(other.message_ ? sd_bus_message_ref(other.message_) : nullptr) {}

Message::~Message() {
    if (message_) {
        sd_bus_message_unref(message_);
    }
}

std::string_view Message::sender() const noexcept {
    return message_ ? view(sd_bus_message_get_sender(message_)) : "";
}

std::string_view Message::path() const noexcept {
    return message_ ? view(sd_bus_message_get_path(message_)) : "";
}

std::string_view Message::interface() const noexcept {
    return message_ ? view(sd_bus_message_get_interface(message_)) : "";
}

std::string_view Message::member() const noexcept {
    return message_ ? view(sd_bus_message_get_member(message_)) : "";
}

Message &Message::open(char type, const char *contents) {
    if (message_) {
        check(sd_bus_message_open_container(message_, type, contents));
    }
    return *this;
}

Message &Message::close() {
    if (message_) {
        check(sd_bus_message_close_container(message_));
    }
    return *this;
}

Message &Message::may_ask() noexcept {
    if (message_) {
        sd_bus_message_set_allow_interactive_authorization(message_, 1);
    }
    return *this;
}

Message &Message::may_start() noexcept {
    if (message_) {
        sd_bus_message_set_auto_start(message_, 1);
    }
    return *this;
}

Message &Message::secret() noexcept {
    if (message_) {
        sd_bus_message_sensitive(message_);
    }
    return *this;
}

void Message::check(int result) noexcept {
    if (result < 0 && message_) {
        message_ = sd_bus_message_unref(message_);
    }
}

struct Bus::Entry {
    enum class Type : std::uint8_t { call, match, served, listener };
    explicit Entry(Type kind) noexcept : type(kind) {}
    virtual ~Entry() = default;
    Entry(const Entry &) = delete;
    Entry &operator=(const Entry &) = delete;
    std::uint64_t id = 0;
    const Type type;
    bool stopped = false;
};

struct Bus::Call final : Entry {
    static constexpr Type kind = Type::call;
    Call() noexcept : Entry(kind) {}
    std::uint64_t cookie = 0;
    // An errno value if the call did not reach the other side.
    int problem = 0;
    // Set until it is sent.
    Message message;
    // The name that was called.
    std::string service;
    Loop::Clock::time_point deadline;
    std::function<void(Reply)> callback;

    // The bus answers its own calls at once, so they do not count.
    bool counts() const { return service != daemon_name; }
    // Whether an answer is real. dbus-daemon lets every program send one. The
    // bus itself answers if the service cannot. Who owns a name that is not
    // unique is not known here.
    bool accepts(std::string_view sender) const {
        return sender == service || sender == daemon_name || !service.starts_with(':');
    }
};

struct Bus::Match final : Entry {
    static constexpr Type kind = Type::match;
    Match() noexcept : Entry(kind) {}
    Rule rule;
    std::function<void(const Message &)> callback;

    // As the bus understands it, or empty if a value is not allowed there.
    std::string text() const {
        if ((!rule.sender.empty() && !sd_bus_service_name_is_valid(rule.sender.c_str())) ||
            (!rule.path.empty() && !sd_bus_object_path_is_valid(rule.path.c_str())) ||
            rule.argument.contains('\'')) {
            return {};
        }
        std::string text = "type='signal'";
        const auto add = [&](const char *key, std::string_view value) {
            if (!value.empty()) {
                text.append(",").append(key).append("='").append(value).append("'");
            }
        };
        add("sender", rule.sender);
        // Everything is below "/", but dbus-broker takes it for that path alone.
        if (!rule.below || rule.path != "/") {
            add(rule.below ? "path_namespace" : "path", rule.path);
        }
        add("interface", rule.interface);
        add("member", rule.member);
        add(rule.names_below ? "arg0namespace" : "arg0", rule.argument);
        return text;
    }

    bool accepts(const Message &message) const {
        const auto same = [](std::string_view wanted, std::string_view value) {
            return wanted.empty() || wanted == value;
        };
        if (!same(rule.sender, message.sender()) || !same(rule.interface, message.interface()) ||
            !same(rule.member, message.member())) {
            return false;
        }
        const auto path = message.path();
        if (rule.below ? rule.path != "/" &&
                             !(path.starts_with(rule.path) &&
                               (path.size() == rule.path.size() || path[rule.path.size()] == '/'))
                       : !same(rule.path, path)) {
            return false;
        }
        std::string_view argument;
        return rule.argument.empty() ||
               (message.read().read(argument) &&
                (argument == rule.argument ||
                 (rule.names_below && argument.starts_with(rule.argument) &&
                  argument[rule.argument.size()] == '.')));
    }
};

struct Bus::Served final : Entry {
    static constexpr Type kind = Type::served;
    Served() noexcept : Entry(kind) {}
    ~Served() override { withdraw(); }
    void withdraw() noexcept {
        if (slot) {
            slot = sd_bus_slot_unref(slot);
        }
    }
    const char *path = nullptr;
    const char *interface = nullptr;
    Object object;
    sd_bus_slot *slot = nullptr;
    // Calls that arrived while sd-bus was busy.
    std::vector<Message> waiting;

    static int on_call(sd_bus_message *message, void *data, sd_bus_error *) noexcept {
        try {
            static_cast<Served *>(data)->waiting.push_back(
                Message::adopt(sd_bus_message_ref(message)));
        } catch (...) {
            return -ENOMEM;
        }
        return 1;
    }

    static int on_property(sd_bus *, const char *, const char *, const char *name,
                           sd_bus_message *reply, void *data, sd_bus_error *) noexcept {
        try {
            auto value = Message::adopt(sd_bus_message_ref(reply));
            static_cast<Served *>(data)->object.property(name, value);
            return value ? 1 : -EINVAL;
        } catch (...) {
            return -ENOMEM;
        }
    }
};

struct Bus::Listener final : Entry {
    static constexpr Type kind = Type::listener;
    Listener() noexcept : Entry(kind) {}
    std::function<void(bool)> callback;
    std::optional<bool> told;
};

Bus::Bus(Loop &loop, Kind kind) : Bus(loop, default_address(kind)) {}

Bus::Bus(Loop &loop, std::string address)
    : loop_(loop), address_(std::move(address)), timer_(loop, [this] { ready(); }),
      idle_(loop, [this] { disconnect(); }), retry_(loop, [this] { connect(); }) {}

Bus::~Bus() {
    disconnect();
    // What callbacks captured may still drop handles.
    const auto last = std::exchange(entries_, {});
}

std::shared_ptr<Bus> Bus::shared(Loop &loop, Kind kind) {
    static std::array<std::weak_ptr<Bus>, 2> buses;
    auto &known = buses.at(static_cast<std::size_t>(kind));
    auto bus = known.lock();
    if (!bus || &bus->loop_ != &loop) {
        bus = std::make_shared<Bus>(loop, kind);
        bus->on_problem = log_problem;
        known = bus;
    }
    return bus;
}

Bus::Handle &Bus::Handle::operator=(Handle &&other) noexcept {
    if (this != &other) {
        reset();
        bus_ = other.bus_;
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}

void Bus::Handle::reset() noexcept {
    if (const auto id = std::exchange(id_, 0)) {
        bus_->drop(id);
    }
}

template <typename Kind, typename Each> void Bus::for_each(Each &&each) {
    // Callbacks may add and stop entries, but nothing is removed until clean_up().
    ++depth_;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (auto *entry = entries_[i].get(); entry->type == Kind::kind && !entry->stopped) {
            each(static_cast<Kind &>(*entry));
        }
    }
    --depth_;
}

Bus::Handle Bus::keep(std::unique_ptr<Entry> entry) {
    idle_.stop();
    entry->id = ++last_id_;
    entries_.push_back(std::move(entry));
    return {*this, last_id_};
}

void Bus::drop(std::uint64_t id) noexcept {
    const auto found =
        std::ranges::lower_bound(entries_, id, {}, [](const auto &entry) { return entry->id; });
    if (found == entries_.end() || (*found)->id != id || (*found)->stopped) {
        return;
    }
    auto *entry = found->get();
    entry->stopped = true;
    if (entry->type == Match::kind && bus_) {
        if (const auto text = static_cast<const Match *>(entry)->text(); !text.empty()) {
            send(method(daemon_name, daemon_path, daemon_name, "RemoveMatch")
                     .add("s", text.c_str()));
        }
    } else if (entry->type == Served::kind) {
        static_cast<Served *>(entry)->withdraw();
    }
    clean_up();
}

void Bus::clean_up() noexcept {
    if (depth_ > 0) {
        return;
    }
    // What a callback captured may drop more entries when it is destroyed.
    std::vector<std::unique_ptr<Entry>> gone;
    for (auto &entry : entries_) {
        if (entry->stopped) {
            gone.push_back(std::move(entry));
        }
    }
    std::erase(entries_, nullptr);
    if (entries_.empty()) {
        retry_.stop();
        rearm();
    }
}

bool Bus::connect() {
    if (bus_) {
        return true;
    }
    if (const auto &loaded = load_systemd(); !loaded) {
        if (on_problem && !std::exchange(complained_, true)) {
            on_problem(loaded.error());
        }
        return false;
    }
    int result = address_.empty() ? -ENOENT : sd_bus_new(&bus_);
    if (result >= 0) {
        result = sd_bus_set_address(bus_, address_.c_str());
    }
    if (result >= 0) {
        result = sd_bus_set_bus_client(bus_, 1);
    }
    if (result >= 0) {
        result = sd_bus_negotiate_fds(bus_, 1);
    }
    if (result >= 0) {
        // Starts logging in. What is sent before that is done waits in sd-bus.
        result = sd_bus_start(bus_);
    }
    if (result < 0 || !update_watch()) {
        lost();
        return false;
    }
    retry_.stop();
    for_each<Match>([&](const Match &match) { add_rule(match); });
    for_each<Served>([&](Served &served) { export_object(served); });
    rearm();
    return true;
}

bool Bus::update_watch() {
    const int fd = sd_bus_get_fd(bus_);
    const int wanted = sd_bus_get_events(bus_);
    if (fd < 0 || wanted < 0) {
        return false;
    }
    static_assert(EPOLLIN == POLLIN && EPOLLOUT == POLLOUT);
    const auto events = static_cast<std::uint32_t>(wanted) & (EPOLLIN | EPOLLOUT);
    if (fd != fd_) {
        auto watch = loop_.watch(fd, events, [this](std::uint32_t) { ready(); });
        if (!watch) {
            return false;
        }
        watch_ = std::move(*watch);
    } else if (events != events_) {
        watch_.change(events);
    }
    fd_ = fd;
    events_ = events;
    return true;
}

void Bus::disconnect() noexcept {
    timer_.stop();
    idle_.stop();
    watch_ = {};
    fd_ = -1;
    for_each<Served>([](Served &served) {
        served.withdraw();
        served.waiting.clear();
    });
    if (bus_) {
        bus_ = sd_bus_close_unref(bus_);
    }
}

void Bus::lost() {
    disconnect();
    for_each<Call>([](Call &call) { call.problem = ENOTCONN; });
    if (!entries_.empty() && !retry_.running() && retries_ < max_retries) {
        retry_.start(std::chrono::seconds(1 << retries_), 1s);
        ++retries_;
    }
    rearm();
}

void Bus::ready() {
    ++depth_;
    for (int i = 0; bus_ && i < batch; ++i) {
        sd_bus_message *raw = nullptr;
        const int result = sd_bus_process(bus_, &raw);
        const auto message = Message::adopt(raw);
        if (result < 0) {
            lost();
        } else if (result == 0) {
            break;
        } else if (message) {
            dispatch(message);
        }
        for_each<Served>([](Served &served) {
            for (auto &call : std::exchange(served.waiting, {})) {
                if (!served.stopped) {
                    served.object.call(std::move(call));
                }
            }
        });
    }
    // First, because the end of a call may already connect again.
    tell_listeners();
    finish_calls();
    send_waiting();
    --depth_;
    clean_up();
    rearm();
}

bool Bus::wait(Loop::Clock::time_point deadline) {
    if (!bus_) {
        return false;
    }
    const auto left =
        std::chrono::ceil<std::chrono::milliseconds>(deadline - Loop::Clock::now()).count();
    pollfd item{.fd = fd_, .events = static_cast<short>(events_), .revents = 0};
    if (left <= 0) {
        return false;
    }
    if (poll(&item, 1, static_cast<int>(left)) > 0) {
        ready();
    }
    return true;
}

void Bus::dispatch(const Message &message) {
    std::uint8_t type = 0;
    sd_bus_message_get_type(message.get(), &type);
    if (type == SD_BUS_MESSAGE_SIGNAL) {
        if (message.interface() == "org.freedesktop.DBus.Local") {
            if (message.member() == "Disconnected") {
                lost();
            }
            return;
        }
        // The bus lets us know when it accepted the login.
        retries_ = 0;
        for_each<Match>([&](const Match &match) {
            if (match.accepts(message)) {
                match.callback(message);
            }
        });
    } else if (type == SD_BUS_MESSAGE_METHOD_CALL) {
        refuse(message, SD_BUS_ERROR_UNKNOWN_OBJECT, "There is no such object");
    } else if (std::uint64_t cookie = 0;
               sd_bus_message_get_reply_cookie(message.get(), &cookie) >= 0 && cookie != 0) {
        const auto found = std::ranges::find_if(entries_, [&](const auto &entry) {
            if (entry->type != Call::kind || entry->stopped) {
                return false;
            }
            const auto &call = static_cast<const Call &>(*entry);
            return call.cookie == cookie && call.accepts(message.sender());
        });
        if (found != entries_.end()) {
            auto &call = static_cast<Call &>(**found);
            call.stopped = true;
            const auto callback = std::move(call.callback);
            if (type == SD_BUS_MESSAGE_METHOD_ERROR) {
                callback(std::unexpected(remote_error(message.get())));
            } else {
                callback(message);
            }
        }
    }
}

void Bus::finish_calls() {
    const auto now = Loop::Clock::now();
    for_each<Call>([&](Call &call) {
        if (call.problem == 0 && call.deadline > now) {
            return;
        }
        call.stopped = true;
        const auto callback = std::move(call.callback);
        callback(std::unexpected(call.problem != 0 ? unsent_error(call.problem)
                                                   : local_error("There was no answer in time",
                                                                 ETIMEDOUT, SD_BUS_ERROR_TIMEOUT)));
    });
}

void Bus::tell_listeners() {
    const bool now = connected();
    for_each<Listener>([&](Listener &listener) {
        if (listener.told != now) {
            listener.told = now;
            listener.callback(now);
        }
    });
}

void Bus::rearm() {
    if (depth_ > 0) {
        return;
    }
    auto due = Loop::Clock::time_point::max();
    if (bus_) {
        std::uint64_t timeout = 0;
        // Relative to CLOCK_MONOTONIC, which is what the loop's clock uses.
        if (!update_watch()) {
            due = {};
        } else if (sd_bus_get_timeout(bus_, &timeout) > 0 && timeout != UINT64_MAX) {
            due = Loop::Clock::time_point(std::chrono::microseconds(timeout));
        }
    }
    for_each<Call>([&](const Call &call) {
        due = std::min(due, call.problem != 0 ? Loop::Clock::time_point{} : call.deadline);
    });
    for_each<Listener>([&](const Listener &listener) {
        if (listener.told != connected()) {
            due = {};
        }
    });
    if (due == Loop::Clock::time_point::max()) {
        timer_.stop();
    } else {
        timer_.start(due - std::min(due, Loop::Clock::now()));
    }
    if (bus_ && entries_.empty() && !idle_.running()) {
        idle_.start(idle_time, idle_time);
    }
}

Message Bus::method(const std::string &service, const std::string &path, const char *interface,
                    const char *member) {
    sd_bus_message *message = nullptr;
    if (connect()) {
        // Fails if a name or path is not valid.
        if (sd_bus_message_new_method_call(bus_, &message, service.c_str(), path.c_str(), interface,
                                           member) >= 0) {
            sd_bus_message_set_auto_start(message, 0);
        }
    }
    return Message::adopt(message);
}

Message Bus::signal(const char *path, const char *interface, const char *member) {
    sd_bus_message *message = nullptr;
    if (connect()) {
        sd_bus_message_new_signal(bus_, &message, path, interface, member);
    }
    return Message::adopt(message);
}

Bus::Handle Bus::call(Message message, Duration limit, std::function<void(Reply)> callback) {
    auto call = std::make_unique<Call>();
    call->callback = std::move(callback);
    call->deadline = Loop::Clock::now() + limit;
    if (!bus_) {
        call->problem = ENOTCONN;
    } else if (!message) {
        call->problem = EINVAL;
    } else {
        if (const char *service = sd_bus_message_get_destination(message.get())) {
            call->service = service;
        }
        call->message = std::move(message);
    }
    auto handle = keep(std::move(call));
    send_waiting();
    std::size_t waiting = 0;
    for_each<Call>([&](Call &other) {
        if (other.message && ++waiting > max_waiting) {
            other.message = {};
            other.problem = EBUSY;
        }
    });
    rearm();
    return handle;
}

void Bus::send_waiting() {
    if (!bus_) {
        return;
    }
    std::size_t open = 0;
    std::map<std::string_view, std::size_t> open_to;
    const auto count = [&](const Call &call) {
        if (call.counts() && call.cookie != 0) {
            ++open;
            ++open_to[call.service];
        }
    };
    for_each<Call>(count);
    for_each<Call>([&](Call &call) {
        if (!call.message ||
            (call.counts() && (open >= max_calls || open_to[call.service] >= max_calls_to_one))) {
            return;
        }
        const auto message = std::exchange(call.message, {});
        if (sd_bus_send(bus_, message.get(), &call.cookie) < 0) {
            call.problem = EINVAL;
        }
        count(call);
    });
}

void Bus::run(Message message, Duration limit, Done done) {
    call(std::move(message), limit, [done = std::move(done)](const Reply &reply) {
        if (done) {
            done(reply ? std::expected<void, BusError>() : std::unexpected(reply.error()));
        }
    }).detach();
}

void Bus::send(Message message) {
    if (message && bus_) {
        // A lost connection is noticed by the next read.
        sd_bus_send(bus_, message.get(), nullptr);
        rearm();
    }
}

void Bus::add_rule(const Match &match) {
    const auto text = match.text();
    if (text.empty()) {
        return;
    }
    call(method(daemon_name, daemon_path, daemon_name, "AddMatch").add("s", text.c_str()), patient,
         [this](const Reply &reply) {
             if (!reply && reply.error().name != SD_BUS_ERROR_DISCONNECTED && on_problem) {
                 on_problem({"Could not receive changes from the D-Bus: " + reply.error().message,
                             reply.error().code});
             }
         })
        .detach();
}

Bus::Handle Bus::match(Rule rule, std::function<void(const Message &)> callback) {
    auto match = std::make_unique<Match>();
    match->rule = std::move(rule);
    match->callback = std::move(callback);
    const auto &added = *match;
    auto handle = keep(std::move(match));
    if (bus_) {
        add_rule(added);
    } else {
        connect();
    }
    return handle;
}

void Bus::export_object(Served &served) {
    if (sd_bus_add_object_vtable(bus_, &served.slot, served.path, served.interface,
                                 served.object.table, &served) < 0 &&
        on_problem) {
        on_problem({std::string("Could not offer ") + served.path + " on the D-Bus", 0});
    }
}

Bus::Handle Bus::serve(const char *path, const char *interface, Object object) {
    auto served = std::make_unique<Served>();
    served->path = path;
    served->interface = interface;
    served->object = std::move(object);
    auto &added = *served;
    auto handle = keep(std::move(served));
    if (bus_) {
        export_object(added);
    } else {
        connect();
    }
    return handle;
}

Message Bus::answer(const Message &call) {
    sd_bus_message *reply = nullptr;
    sd_bus_message_new_method_return(call.get(), &reply);
    return Message::adopt(reply);
}

void Bus::refuse(const Message &call, const char *name, const char *text) {
    const sd_bus_error error{.name = name, .message = text, ._need_free = 0};
    sd_bus_message *reply = nullptr;
    sd_bus_message_new_method_error(call.get(), &reply, &error);
    send(Message::adopt(reply));
}

Bus::Handle Bus::on_connection(std::function<void(bool)> callback) {
    auto listener = std::make_unique<Listener>();
    listener->callback = std::move(callback);
    auto handle = keep(std::move(listener));
    connect();
    rearm();
    return handle;
}

sd_bus_vtable Bus::Table::start() {
    // Tables are created before the library is loaded, so this stands for the
    // variable of the same name there. Nothing but its address is used.
    static constexpr unsigned sd_bus_object_vtable_format = 242;
    return SD_BUS_VTABLE_START(0);
}

sd_bus_vtable Bus::Table::method(const char *name, const char *arguments, const char *result) {
    return SD_BUS_METHOD(name, arguments, result, Served::on_call, SD_BUS_VTABLE_UNPRIVILEGED);
}

sd_bus_vtable Bus::Table::property(const char *name, const char *type) {
    return SD_BUS_PROPERTY(name, type, Served::on_property, 0, 0);
}

sd_bus_vtable Bus::Table::signal(const char *name, const char *arguments) {
    return SD_BUS_SIGNAL(name, arguments, 0);
}

sd_bus_vtable Bus::Table::end() {
    return SD_BUS_VTABLE_END;
}

} // namespace minnow
