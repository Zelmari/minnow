#pragma once

#include "base/error.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

namespace minnow {

// Texts and numbers in one string, for messages between Minnow and its own
// processes. Both ends are the same program, so there are no versions.
class Packer {
  public:
    Packer &add(std::string_view text) {
        add(static_cast<std::uint32_t>(text.size()));
        data_ += text;
        return *this;
    }
    template <typename Number>
        requires std::is_arithmetic_v<Number>
    Packer &add(Number number) {
        data_.append(reinterpret_cast<const char *>(&number), sizeof(number));
        return *this;
    }
    std::string take() { return std::move(data_); }

  private:
    std::string data_;
};

// Reads them in the same order. After the end come empty texts and zeros.
class Unpacker {
  public:
    // The data must outlive this.
    explicit Unpacker(std::string_view data) : rest_(data) {}
    bool empty() const noexcept { return rest_.empty(); }
    std::string text() {
        const auto size = std::min<std::size_t>(number<std::uint32_t>(), rest_.size());
        std::string result(rest_.substr(0, size));
        rest_.remove_prefix(size);
        return result;
    }
    template <typename Number> Number number() {
        Number result{};
        if (rest_.size() < sizeof(result)) {
            rest_ = {};
            return result;
        }
        std::memcpy(&result, rest_.data(), sizeof(result));
        rest_.remove_prefix(sizeof(result));
        return result;
    }

  private:
    std::string_view rest_;
};

inline std::string pack(const Result<std::string> &result) {
    return result ? Packer().add(true).add(*result).take()
                  : Packer().add(false).add(result.error().message).add(result.error().code).take();
}

inline Result<std::string> unpack_result(std::string_view data) {
    Unpacker from(data);
    const bool good = from.number<bool>();
    auto text = from.text();
    if (good) {
        return text;
    }
    return failure(std::move(text), from.number<int>());
}

} // namespace minnow
