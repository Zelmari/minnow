#pragma once

#include "service/bus.hpp"

#include <algorithm>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

// What the modules for Lua have in common. They pass calls on to the services,
// whose fields are noticed as soon as they are read, so most say nothing about
// changes themselves.
namespace minnow {

// A base class that comes first, so that everything else goes before the bus.
struct OnBus {
    std::shared_ptr<Bus> bus;
};

// A function from a config that hears how something went. The problem is a word
// that stays the same, and the message explains it for the log.
template <typename Problem>
using Hear = std::optional<
    std::function<void(std::optional<Problem> problem, std::optional<std::string_view> message)>>;

// kind: finds the word for an error.
template <typename Problem, typename Failure>
std::function<void(std::expected<void, Failure>)> report(Hear<Problem> hear,
                                                         Problem (*kind)(const Failure &)) {
    if (!hear) {
        return nullptr;
    }
    return [hear = std::move(*hear), kind](const std::expected<void, Failure> &result) {
        if (result) {
            hear(std::nullopt, std::nullopt);
        } else {
            hear(kind(result.error()), result.error().message);
        }
    };
}

// Turns the values in a list of a service into objects that a config can hold.
// They are found by the member id. An Item has a member value, and set() tells
// the readers of what is different. The service runs while the list is read.
template <typename Item, typename Value> class Objects final : public Service {
  public:
    using Values = std::function<const std::vector<Value> &()>;
    using Create = std::function<std::unique_ptr<Item>(const Value &)>;
    Objects(Values values, Create create)
        : values_(std::move(values)), create_(std::move(create)) {}

    template <typename Pointer> std::vector<Pointer *> all() {
        read(0);
        std::vector<Pointer *> result;
        for (const auto &item : items_) {
            result.push_back(item.get());
        }
        return result;
    }

  protected:
    void start() override { scope_.add<Follow>(*this); }
    void stop() noexcept override {
        scope_.clear();
        items_.clear();
    }

  private:
    struct Follow final : Effect {
        explicit Follow(Objects &owner) : Effect(Phase::watch), objects(owner) {}
        void run() override { objects.update(); }
        Objects &objects;
    };

    void update() {
        const auto &values = values_();
        std::vector<std::unique_ptr<Item>> next;
        bool same = values.size() == items_.size();
        for (const auto &value : values) {
            const auto found = std::ranges::find_if(
                items_, [&](const auto &item) { return item && item->value.id == value.id; });
            same = same && found - items_.begin() == static_cast<std::ptrdiff_t>(next.size());
            if (found == items_.end()) {
                next.push_back(create_(value));
            } else {
                (*found)->set(value);
                next.push_back(std::move(*found));
            }
        }
        const auto gone = std::exchange(items_, std::move(next));
        if (!same) {
            changed(0);
        }
    }

    Values values_;
    Create create_;
    std::vector<std::unique_ptr<Item>> items_;
    Scope scope_;
};

} // namespace minnow
