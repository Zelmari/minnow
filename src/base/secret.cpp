#include "base/secret.hpp"

#include <algorithm>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace minnow {

Secret::~Secret() {
    if (data_ != nullptr) {
        explicit_bzero(data_, limit);
        munmap(data_, mapped_);
    }
}

bool Secret::insert(std::size_t at, std::string_view text) noexcept {
    if (at > size_ || text.size() > limit - size_) {
        return false;
    }
    if (data_ == nullptr) {
        // A page of its own, because locking counts for whole pages.
        const std::size_t page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        const std::size_t size = (limit + page - 1) / page * page;
        void *memory =
            mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED) {
            return false;
        }
        // Other processes that Minnow starts as copies of itself get no copy of
        // this, because there it would not be locked.
        if (mlock(memory, size) != 0 || madvise(memory, size, MADV_DONTFORK) != 0) {
            munmap(memory, size);
            return false;
        }
        madvise(memory, size, MADV_DONTDUMP);
        data_ = static_cast<char *>(memory);
        mapped_ = size;
    }
    std::memmove(data_ + at + text.size(), data_ + at, size_ - at);
    if (!text.empty()) {
        std::memcpy(data_ + at, text.data(), text.size());
    }
    size_ += text.size();
    return true;
}

void Secret::erase(std::size_t begin, std::size_t end) noexcept {
    end = std::min(end, size_);
    if (begin >= end) {
        return;
    }
    std::memmove(data_ + begin, data_ + end, size_ - end);
    const std::size_t removed = end - begin;
    explicit_bzero(data_ + size_ - removed, removed);
    size_ -= removed;
}

void wipe(std::string &text) noexcept {
    explicit_bzero(text.data(), std::min(text.capacity(), Secret::limit));
    text.clear();
}

} // namespace minnow
