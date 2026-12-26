#pragma once

#include "service/bus.hpp"

#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// What services on the D-Bus are made of: a name that somebody owns, objects
// with properties, and lists of such objects. All of it is ours to keep up to
// date, because services start late, restart and vanish.
namespace minnow {

// Follows who owns a name on the bus. The callback first runs when that is
// known, and again after each change, with the owner's unique name, or an empty
// text if there is none. A restarted service has a new unique name.
class NameWatch {
  public:
    // start asks the bus once to start the service if it is not running. Showing
    // something should not do that, see Message::may_start().
    NameWatch(Bus &bus, std::string name, bool start,
              std::function<void(const std::string &owner)> callback);
    const std::string &owner() const noexcept { return owner_; }

  private:
    void ask(bool start);
    void set(std::string_view owner);

    Bus &bus_;
    std::string name_;
    std::string owner_;
    bool start_;
    bool known_ = false;
    std::function<void(const std::string &)> callback_;
    Bus::Handle changes_;
    Bus::Handle question_;
    Bus::Handle connection_;
};

// Takes a name on the bus, or waits until its owner gives it up.
class NameClaim {
  public:
    NameClaim(Bus &bus, std::string name, std::function<void(bool owned)> callback);
    ~NameClaim();
    NameClaim(const NameClaim &) = delete;
    NameClaim &operator=(const NameClaim &) = delete;
    bool owned() const noexcept { return owned_; }

  private:
    void ask();
    void set(bool owned);

    Bus &bus_;
    std::string name_;
    bool owned_ = false;
    std::function<void(bool)> callback_;
    Bus::Handle changes_;
    Bus::Handle question_;
    Bus::Handle connection_;
};

// Connects a property on the bus with a member of a struct. A property that is
// missing or has another type gets the default value of the member.
struct Property {
    const char *name;
    // Without a value, resets it. Returns whether that changed something.
    bool (*update)(Reader *value, void *object);
};

template <auto Member> struct PropertyOf;
template <typename Class, typename Type, Type Class::*Member> struct PropertyOf<Member> {
    static bool update(Reader *value, void *object) {
        Type next = std::move(Class{}.*Member);
        if (value) {
            value->read(next);
        }
        Type &current = static_cast<Class *>(object)->*Member;
        if (next == current) {
            return false;
        }
        current = std::move(next);
        return true;
    }
};

template <auto Member> constexpr Property property(const char *name) {
    return {name, &PropertyOf<Member>::update};
}

struct PropertyResult {
    bool valid = false;
    bool changed = false;
};
// Reads a dictionary of properties into an object. If the message has all that
// exist, the others are reset. At most 64 properties.
PropertyResult read_properties(Reader &values, std::span<const Property> properties, void *object,
                               bool all);

// Keeps members of a struct equal to the properties of one interface.
class Mirror {
  public:
    struct Target {
        std::string owner;
        std::string path;
        const char *interface;
    };
    // The callback runs after the first answer, good or bad, and after changes.
    // The object must live longer than the mirror.
    Mirror(Bus &bus, Target target, std::span<const Property> properties, void *object,
           std::function<void()> callback);
    // Whether the values are real.
    bool loaded() const noexcept { return loaded_; }
    // Why the last attempt to read them failed.
    const std::optional<BusError> &error() const noexcept { return error_; }
    // Reads everything again. Requests during a request are merged into one.
    // If that fails it tries a few more times, and again after the next change.
    void refresh();

    const Target &target() const noexcept { return target_; }

  private:
    void receive(const Bus::Reply &reply);
    void changed(const Message &signal);

    Bus &bus_;
    Target target_;
    std::span<const Property> properties_;
    void *object_;
    std::function<void()> callback_;
    bool loaded_ = false;
    bool again_ = false;
    int failures_ = 0;
    std::optional<BusError> error_;
    std::unique_ptr<Loop::Timer> retry_;
    Bus::Handle signals_;
    Bus::Handle request_;
};

// Asks a service to change a property. add() adds the value to the message.
Message set_property(Bus &bus, const Mirror::Target &target, const char *name);

// Follows all objects of a service that lists them.
class ObjectList {
  public:
    // Properties of one interface of an object: all of them when it appears,
    // later those that changed. Null when the interface is gone.
    using Update = std::function<void(std::string_view path, std::string_view interface,
                                      Reader *properties, bool all)>;
    // After the first list, and after each group of updates.
    using Done = std::function<void(bool loaded)>;

    ObjectList(Bus &bus, std::string owner, std::string root, Update update, Done done);
    bool loaded() const noexcept { return loaded_; }

  private:
    void load();
    void receive(const Message &signal);
    void read_again(std::string path, std::string interface);

    Bus &bus_;
    std::string owner_;
    std::string root_;
    Update update_;
    Done done_;
    bool loaded_ = false;
    Bus::Handle objects_;
    Bus::Handle changes_;
    Bus::Handle request_;
    // Properties that changed without a new value.
    std::map<std::pair<std::string, std::string>, Bus::Handle> requests_;
};

} // namespace minnow
