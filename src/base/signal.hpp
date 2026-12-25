#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace minnow {

// Tells any number of listeners that something happened. Listeners may add and
// remove listeners during a call, and even destroy the signal. A listener that
// is added during a call hears from the next one on.
template <typename... Args> class Signal {
    struct State {
        std::vector<std::shared_ptr<std::function<void(Args...)>>> callbacks;
        int depth = 0;
    };

  public:
    using Callback = std::function<void(Args...)>;

    // Listens until it is destroyed. It may outlive the signal.
    class Listener {
      public:
        Listener() noexcept = default;
        Listener(Listener &&other) noexcept
            : state_(std::move(other.state_)), callback_(std::move(other.callback_)) {}
        Listener &operator=(Listener &&other) noexcept {
            if (this != &other) {
                stop();
                state_ = std::move(other.state_);
                callback_ = std::move(other.callback_);
            }
            return *this;
        }
        ~Listener() { stop(); }

      private:
        friend Signal;
        Listener(std::weak_ptr<State> state, std::weak_ptr<Callback> callback) noexcept
            : state_(std::move(state)), callback_(std::move(callback)) {}
        void stop() noexcept {
            const auto state = std::exchange(state_, {}).lock();
            const auto callback = std::exchange(callback_, {}).lock();
            if (!state || !callback) {
                return;
            }
            if (state->depth == 0) {
                std::erase(state->callbacks, callback);
            } else {
                std::ranges::replace(state->callbacks, callback, nullptr);
            }
        }
        std::weak_ptr<State> state_;
        std::weak_ptr<Callback> callback_;
    };

    Signal() noexcept = default;
    Signal(const Signal &) = delete;
    Signal &operator=(const Signal &) = delete;

    [[nodiscard]] Listener listen(Callback callback) {
        if (!state_) {
            state_ = std::make_shared<State>();
        }
        auto stored = std::make_shared<Callback>(std::move(callback));
        state_->callbacks.push_back(stored);
        return Listener(state_, stored);
    }

    void emit(Args... args) const {
        const auto state = state_;
        if (!state) {
            return;
        }
        ++state->depth;
        const auto count = state->callbacks.size();
        for (std::size_t i = 0; i < count; ++i) {
            if (const auto callback = state->callbacks[i]) {
                (*callback)(args...);
            }
        }
        if (--state->depth == 0) {
            std::erase(state->callbacks, nullptr);
        }
    }

  private:
    std::shared_ptr<State> state_;
};

} // namespace minnow
