#include "service/bus_properties.hpp"

#include <algorithm>
#include <utility>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr int max_retries = 3;

constexpr const char *daemon_name = "org.freedesktop.DBus";
constexpr const char *daemon_path = "/org/freedesktop/DBus";
constexpr const char *properties_interface = "org.freedesktop.DBus.Properties";
constexpr const char *manager_interface = "org.freedesktop.DBus.ObjectManager";

Rule owner_changes(const std::string &name) {
    return {.sender = daemon_name,
            .path = daemon_path,
            .interface = daemon_name,
            .member = "NameOwnerChanged",
            .argument = name};
}

std::string new_owner(const Message &signal) {
    auto reader = signal.read();
    std::string_view name;
    std::string_view before;
    std::string_view now;
    if (!reader.read(name) || !reader.read(before) || !reader.read(now)) {
        return {};
    }
    return std::string(now);
}

} // namespace

NameWatch::NameWatch(Bus &bus, std::string name, bool start,
                     std::function<void(const std::string &)> callback)
    : bus_(bus), name_(std::move(name)), start_(start), callback_(std::move(callback)) {
    changes_ = bus.match(owner_changes(name_), [this](const Message &signal) {
        question_.reset();
        set(new_owner(signal));
    });
    connection_ = bus.on_connection([this](bool connected) {
        if (connected) {
            ask(start_);
        } else {
            question_.reset();
            set({});
        }
    });
}

void NameWatch::ask(bool start) {
    if (start) {
        question_ =
            bus_.call(bus_.method(daemon_name, daemon_path, daemon_name, "StartServiceByName")
                          .add("su", name_.c_str(), 0U),
                      Bus::patient, [this](const Bus::Reply &) { ask(false); });
        return;
    }
    question_ = bus_.call(
        bus_.method(daemon_name, daemon_path, daemon_name, "GetNameOwner").add("s", name_.c_str()),
        Bus::patient, [this](const Bus::Reply &reply) {
            std::string_view owner;
            if (reply) {
                reply->read().read(owner);
            }
            set(owner);
        });
}

void NameWatch::set(std::string_view owner) {
    if (known_ && owner == owner_) {
        return;
    }
    known_ = true;
    owner_ = owner;
    // The callback may destroy this object.
    const auto callback = callback_;
    callback(std::string(owner));
}

NameClaim::NameClaim(Bus &bus, std::string name, std::function<void(bool)> callback)
    : bus_(bus), name_(std::move(name)), callback_(std::move(callback)) {
    changes_ = bus.match(owner_changes(name_), [this](const Message &signal) {
        if (new_owner(signal).empty()) {
            ask();
        }
    });
    connection_ = bus.on_connection([this](bool connected) {
        if (connected) {
            ask();
        } else {
            question_.reset();
            set(false);
        }
    });
}

NameClaim::~NameClaim() {
    if (owned_ && bus_.connected()) {
        bus_.send(bus_.method(daemon_name, daemon_path, daemon_name, "ReleaseName")
                      .add("s", name_.c_str()));
    }
}

void NameClaim::ask() {
    constexpr std::uint32_t do_not_queue = 4;
    question_ = bus_.call(bus_.method(daemon_name, daemon_path, daemon_name, "RequestName")
                              .add("su", name_.c_str(), do_not_queue),
                          Bus::patient, [this](const Bus::Reply &reply) {
                              std::uint32_t result = 0;
                              constexpr std::uint32_t owner = 1;
                              constexpr std::uint32_t already_owner = 4;
                              set(reply && reply->read().read(result) &&
                                  (result == owner || result == already_owner));
                          });
}

void NameClaim::set(bool owned) {
    if (owned != owned_) {
        owned_ = owned;
        const auto callback = callback_;
        callback(owned);
    }
}

PropertyResult read_properties(Reader &values, std::span<const Property> properties, void *object,
                               bool all) {
    std::uint64_t seen = 0;
    bool changed = false;
    const bool valid = values.dictionary([&](std::string_view key, Reader &value) {
        for (std::size_t i = 0; i < properties.size(); ++i) {
            if (key == properties[i].name) {
                seen |= std::uint64_t{1} << i;
                changed |= properties[i].update(&value, object);
                return;
            }
        }
    });
    for (std::size_t i = 0; valid && all && i < properties.size(); ++i) {
        if ((seen >> i & 1) == 0) {
            changed |= properties[i].update(nullptr, object);
        }
    }
    return {valid, changed};
}

Mirror::Mirror(Bus &bus, Target target, std::span<const Property> properties, void *object,
               std::function<void()> callback)
    : bus_(bus), target_(std::move(target)), properties_(properties), object_(object),
      callback_(std::move(callback)) {
    // Listening before asking means that no change can be missed.
    signals_ = bus_.match({.sender = target_.owner,
                           .path = target_.path,
                           .interface = properties_interface,
                           .member = "PropertiesChanged",
                           .argument = target_.interface},
                          [this](const Message &signal) { changed(signal); });
    refresh();
}

void Mirror::refresh() {
    if (request_) {
        again_ = true;
        return;
    }
    retry_.reset();
    request_ = bus_.call(bus_.method(target_.owner, target_.path, properties_interface, "GetAll")
                             .add("s", target_.interface),
                         Bus::patient, [this](const Bus::Reply &reply) { receive(reply); });
}

void Mirror::receive(const Bus::Reply &reply) {
    request_.reset();
    const bool first = !loaded_ && !error_;
    bool changed = false;
    if (reply) {
        auto reader = reply->read();
        const auto result = read_properties(reader, properties_, object_, true);
        changed = result.changed || !loaded_;
        loaded_ = result.valid;
        error_.reset();
        if (!result.valid) {
            auto &error = error_.emplace();
            error.message = "The answer was not a list of properties";
            error.name = SD_BUS_ERROR_INVALID_SIGNATURE;
        }
    } else {
        error_ = reply.error();
    }
    failures_ = error_ ? failures_ + 1 : 0;
    if (std::exchange(again_, false)) {
        refresh();
    } else if (failures_ > 0 && failures_ <= max_retries && !error_->unsupported()) {
        retry_ = std::make_unique<Loop::Timer>(bus_.loop(), [this] { refresh(); });
        retry_->start(std::chrono::seconds(failures_), 1s);
    }
    if (first || changed || error_) {
        const auto callback = callback_;
        callback();
    }
}

void Mirror::changed(const Message &signal) {
    auto reader = signal.read();
    std::string_view interface;
    if (!reader.read(interface)) {
        return;
    }
    const auto result = read_properties(reader, properties_, object_, false);
    bool invalidated = !loaded_ && !request_;
    reader.array([&](Reader &) {
        std::string_view name;
        if (reader.read(name) && std::ranges::any_of(properties_, [&](const Property &field) {
                return name == field.name;
            })) {
            invalidated = true;
        }
    });
    if (invalidated) {
        refresh();
    }
    if (result.changed && loaded_) {
        const auto callback = callback_;
        callback();
    }
}

Message set_property(Bus &bus, const Mirror::Target &target, const char *name) {
    return bus.method(target.owner, target.path, properties_interface, "Set")
        .add("ss", target.interface, name);
}

ObjectList::ObjectList(Bus &bus, std::string owner, std::string root, Update update, Done done)
    : bus_(bus), owner_(std::move(owner)), root_(std::move(root)), update_(std::move(update)),
      done_(std::move(done)) {
    const auto receive = [this](const Message &signal) { this->receive(signal); };
    objects_ =
        bus_.match({.sender = owner_, .path = root_, .interface = manager_interface}, receive);
    changes_ = bus_.match({.sender = owner_,
                           .path = root_,
                           .below = true,
                           .interface = properties_interface,
                           .member = "PropertiesChanged"},
                          receive);
    load();
}

void ObjectList::load() {
    request_ = bus_.call(bus_.method(owner_, root_, manager_interface, "GetManagedObjects"),
                         Bus::patient, [this](const Bus::Reply &reply) {
                             request_.reset();
                             if (reply) {
                                 auto reader = reply->read();
                                 loaded_ = reader.dictionary([&](std::string_view path, Reader &) {
                                     reader.dictionary([&](std::string_view interface, Reader &) {
                                         update_(path, interface, &reader, true);
                                     });
                                 });
                             }
                             const auto done = done_;
                             done(loaded_);
                         });
}

void ObjectList::receive(const Message &signal) {
    // The list that is on its way already includes this change.
    if (!loaded_) {
        return;
    }
    auto reader = signal.read();
    if (signal.member() == "InterfacesAdded") {
        std::string_view path;
        if (reader.read(path)) {
            reader.dictionary([&](std::string_view interface, Reader &) {
                update_(path, interface, &reader, true);
            });
        }
    } else if (signal.member() == "InterfacesRemoved") {
        std::string_view path;
        if (reader.read(path)) {
            reader.array([&](Reader &) {
                std::string_view interface;
                if (reader.read(interface)) {
                    requests_.erase({std::string(path), std::string(interface)});
                    update_(path, interface, nullptr, true);
                }
            });
        }
    } else if (signal.member() == "PropertiesChanged") {
        std::string_view interface;
        if (!reader.read(interface)) {
            return;
        }
        update_(signal.path(), interface, &reader, false);
        bool invalidated = false;
        reader.array([&](Reader &) { invalidated = reader.skip(); });
        if (invalidated && requests_.size() < limits::list) {
            read_again(std::string(signal.path()), std::string(interface));
        }
    } else {
        return;
    }
    const auto done = done_;
    done(true);
}

void ObjectList::read_again(std::string path, std::string interface) {
    auto message =
        bus_.method(owner_, path, properties_interface, "GetAll").add("s", interface.c_str());
    auto key = std::pair(std::move(path), std::move(interface));
    requests_[key] =
        bus_.call(std::move(message), Bus::patient, [this, key](const Bus::Reply &reply) {
            const auto [path, interface] = key;
            requests_.erase(key);
            if (reply) {
                auto reader = reply->read();
                update_(path, interface, &reader, true);
                const auto done = done_;
                done(true);
            }
        });
}

} // namespace minnow
