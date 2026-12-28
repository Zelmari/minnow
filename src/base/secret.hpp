#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace minnow {

// Holds a password. The bytes exist only here: the memory is never swapped out,
// is left out of core dumps and of copies of this process, and is wiped as soon
// as something is removed. It never grows, because growing would leave a copy
// behind. After a fork, only the parent may use it.
class Secret {
  public:
    static constexpr std::size_t limit = 1024; // bytes

    Secret() noexcept = default;
    ~Secret();
    Secret(const Secret &) = delete;
    Secret &operator=(const Secret &) = delete;

    std::span<const char> bytes() const noexcept { return {data_, size_}; }
    // Returns false and changes nothing if there is no room, or no memory that
    // can be protected like this.
    bool insert(std::size_t at, std::string_view text) noexcept;
    void erase(std::size_t begin, std::size_t end) noexcept;
    void clear() noexcept { erase(0, size_); }

  private:
    char *data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t mapped_ = 0;
};

// Empties a text that may be a password on its way into a Secret, and wipes the
// memory that a password could have been in.
void wipe(std::string &text) noexcept;

} // namespace minnow
