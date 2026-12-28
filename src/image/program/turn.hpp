#pragma once

#include <atomic>
#include <cstdint>

namespace minnow::image {

// The permission to decode, in memory that the main process shares with the
// process of one picture. Each starts with one, so that nobody waits in the
// usual case. If its file does not come, the main process takes the permission
// back, and the other has to ask for a new one once it has the file.
class Turn {
  public:
    // For the process of the picture. Returns when it may decode. `wake` is an
    // eventfd that the main process watches.
    void use(int wake) noexcept;

    // For the main process. Fails if the turn is in use already.
    bool take_back() noexcept;
    bool wanted() const noexcept { return state_ == State::wanted; }
    // Only if it is wanted.
    void give() noexcept;
    bool used() const noexcept { return state_ == State::used; }

  private:
    enum class State : std::uint32_t { given, used, taken_back, wanted };
    std::atomic<State> state_ = State::given;
    static_assert(std::atomic<State>::is_always_lock_free);
};

} // namespace minnow::image
