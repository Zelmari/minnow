#include "image/cache.hpp"

#include "base/limits.hpp"
#include "image/helper.hpp"
#include "image/pixels.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace minnow::image {
namespace {

using Clock = Loop::Clock;

// Unused entries without pixels, such as missing icons, are small but not free.
constexpr std::size_t unused_limit = 512;

// Tells one version of a file from the next.
struct Stamp {
    std::int64_t seconds = 0;
    std::uint32_t nanoseconds = 0;
    std::uint64_t size = 0, inode = 0;
    bool operator==(const Stamp &) const = default;
};

struct User {
    std::uint32_t id;
    std::function<void()> changed;
};

// "file:///a%20b" is /a b. Anything else stays as it is.
std::string plain_path(std::string_view source) {
    constexpr std::string_view scheme = "file://";
    if (!source.starts_with(scheme)) {
        return std::string(source);
    }
    source.remove_prefix(std::min(source.find('/', scheme.size()), source.size()));
    std::string path;
    for (std::size_t i = 0; i < source.size(); ++i) {
        unsigned value = 0;
        const char *digits = source.data() + i + 1;
        if (source[i] == '%' && i + 2 < source.size() &&
            std::from_chars(digits, digits + 2, value, 16).ptr == digits + 2) {
            path += static_cast<char>(value);
            i += 2;
        } else {
            path += source[i];
        }
    }
    return path;
}

} // namespace

struct Entry {
    // The request as the helper gets it. The id is 0 unless an answer is due.
    wire::Request wire;
    // The source, then the folder.
    std::string texts;
    Stamp stamp;
    std::size_t hash = 0;

    State state = State::loading;
    // Raw pixels, which nobody can ask for a second time.
    bool unshared = false;
    bool symbolic = false;
    // The pixels are the same for any color.
    bool any_color = false;
    int natural_width = 0, natural_height = 0;
    Pixels pixels;
    paint::Image image;
    std::string error;
    std::vector<User> users;
    // When the last user left, or since when it is missing or failed.
    Clock::time_point unused_since;
    Clock::time_point decided;

    bool by_name() const noexcept { return !unshared && !texts.starts_with('/'); }
    std::string_view source() const noexcept {
        return std::string_view(texts).substr(0, wire.source_size);
    }
};

class Store {
  public:
    Store(Loop &loop, CacheOptions options)
        : options_(std::move(options)),
          helper_(
              loop,
              {.program = options_.helper.empty() ? MINNOW_IMAGE_PROGRAM : options_.helper,
               .linger = options_.linger,
               .patience = options_.patience},
              [this](std::uint32_t id, Helper::Answer answer) { arrived(id, std::move(answer)); }),
          forget_(loop, [this] { forget(Clock::now() - options_.unused); }) {}

    Handle request(const Request &request, std::function<void()> changed);
    Handle add(const RawImage &raw, const Target &target);
    void drop(Entry &entry, std::uint32_t user) noexcept;
    void set_icon_theme(std::string_view name);
    void refresh();
    void shrink();
    Cache::Usage usage() const noexcept;

  private:
    Handle use(Entry &entry, std::function<void()> changed);
    void load(Entry &entry);
    void arrived(std::uint32_t id, Helper::Answer answer);
    Result<void> take(Entry &entry, const Helper::Answer &answer);
    void set_pixels(Entry &entry, Pixels pixels);
    void notify(const Entry &entry);
    void erase(const Entry &entry);
    // Keeps to the limits by giving up what has been unused the longest.
    void trim(const Entry *keep = nullptr);
    // Gives up what nobody has used since then.
    void forget(Clock::time_point since);

    CacheOptions options_;
    Helper helper_;
    Loop::Timer forget_;
    std::vector<std::unique_ptr<Entry>> entries_;
    std::string theme_ = "hicolor";
    std::size_t bytes_ = 0;
    std::uint64_t last_image_ = 0;
    std::uint32_t last_id_ = 0;
    std::uint32_t last_user_ = 0;
};

Handle Store::use(Entry &entry, std::function<void()> changed) {
    entry.users.push_back({++last_user_, std::move(changed)});
    return {*this, entry, last_user_};
}

Handle Store::request(const Request &request, std::function<void()> changed) {
    auto wanted = std::make_unique<Entry>();
    wanted->texts = plain_path(request.source);
    const bool by_name = wanted->by_name();
    const std::size_t source_size = wanted->texts.size();
    const bool valid = source_size > 0 && wanted->texts.find('\0') == std::string::npos &&
                       (by_name ? source_size <= limits::name && !wanted->texts.contains('/')
                                : source_size < wire::path_limit);
    if (!valid) {
        wanted->texts.clear();
        wanted->state = State::missing;
        entries_.push_back(std::move(wanted));
        // Not worth keeping once its user is gone.
        entries_.back()->unshared = true;
        return use(*entries_.back(), std::move(changed));
    }
    auto &wire = wanted->wire;
    wire.source_size = static_cast<std::uint16_t>(source_size);
    if (by_name && request.folder.starts_with('/') && request.folder.size() < wire::path_limit) {
        wanted->texts += request.folder;
        wire.folder_size = static_cast<std::uint16_t>(request.folder.size());
    }
    constexpr int side = limits::image_side;
    wire.fit = by_name ? Fit::icon : request.fit;
    wire.width = std::clamp(request.width, 0, side);
    wire.height = wire.fit == Fit::icon ? wire.width : std::clamp(request.height, 0, side);
    wire.scale = std::isfinite(request.scale) && request.scale > 0 ? request.scale : 1;
    if (request.color) {
        wire.flags |= wire::Request::with_color;
        wire.color = static_cast<std::uint32_t>(request.color->red << 16 |
                                                request.color->green << 8 | request.color->blue);
    }
    if (request.generic && by_name) {
        wire.flags |= wire::Request::generic_names;
    }
    if (!by_name) {
        struct statx info;
        // What is known about a file on a network drive has to do, instead of
        // waiting for the network.
        if (statx(AT_FDCWD, wanted->texts.c_str(), AT_STATX_DONT_SYNC,
                  STATX_MTIME | STATX_SIZE | STATX_INO, &info) == 0) {
            wanted->stamp = {.seconds = info.stx_mtime.tv_sec,
                             .nanoseconds = info.stx_mtime.tv_nsec,
                             .size = info.stx_size,
                             .inode = info.stx_ino};
        } else {
            wanted->state = State::missing;
            wanted->decided = Clock::now();
        }
    }
    wanted->hash = std::hash<std::string_view>{}(wanted->texts);

    for (const auto &entry : entries_) {
        const auto &other = entry->wire;
        constexpr auto other_flags = static_cast<std::uint8_t>(~wire::Request::with_color);
        const bool same_color = other.color == wire.color &&
                                ((other.flags ^ wire.flags) & wire::Request::with_color) == 0;
        if (entry->hash != wanted->hash || entry->unshared || other.width != wire.width ||
            other.height != wire.height || other.scale != wire.scale || other.fit != wire.fit ||
            other.source_size != wire.source_size ||
            ((other.flags ^ wire.flags) & other_flags) != 0 || !(same_color || entry->any_color) ||
            entry->stamp != wanted->stamp || entry->texts != wanted->texts) {
            continue;
        }
        const bool gone = entry->state == State::missing || entry->state == State::failed;
        if (gone && wanted->state != State::missing &&
            Clock::now() - entry->decided >= options_.missing) {
            load(*entry);
        }
        return use(*entry, std::move(changed));
    }
    entries_.push_back(std::move(wanted));
    auto &entry = *entries_.back();
    if (entry.state == State::loading) {
        load(entry);
    }
    return use(entry, std::move(changed));
}

Handle Store::add(const RawImage &raw, const Target &target) {
    entries_.push_back(std::make_unique<Entry>());
    auto &entry = *entries_.back();
    entry.unshared = true;
    if (auto pixels = from_raw(raw, target)) {
        entry.state = State::ready;
        entry.natural_width = static_cast<int>(raw.width);
        entry.natural_height = static_cast<int>(raw.height);
        set_pixels(entry, std::move(*pixels));
    } else {
        entry.state = State::failed;
        entry.error = std::move(pixels.error().message);
    }
    return use(entry, {});
}

void Store::load(Entry &entry) {
    if (entry.wire.id != 0) {
        helper_.cancel(entry.wire.id);
    }
    entry.state = State::loading;
    last_id_ = std::max(last_id_ + 1, 1U);
    entry.wire.id = last_id_;
    auto request = entry.wire;
    const auto theme = entry.by_name() ? std::string_view(theme_) : std::string_view();
    request.theme_size = static_cast<std::uint16_t>(theme.size());
    std::string message(reinterpret_cast<const char *>(&request), sizeof(request));
    message += entry.source();
    message += theme;
    message += std::string_view(entry.texts).substr(request.source_size);
    helper_.send(request.id, std::move(message));
}

void Store::set_pixels(Entry &entry, Pixels pixels) {
    bytes_ -= entry.pixels ? entry.pixels.bytes() : 0;
    entry.pixels = std::move(pixels);
    entry.image = {};
    if (!entry.pixels) {
        return;
    }
    bytes_ += entry.pixels.bytes();
    entry.image = {.pixels = std::as_const(entry.pixels).data(),
                   .width = entry.pixels.width(),
                   .height = entry.pixels.height(),
                   .stride = entry.pixels.width(),
                   .id = ++last_image_};
    trim(&entry);
    if (bytes_ > options_.total_bytes) {
        bytes_ -= entry.pixels.bytes();
        entry.pixels = {};
        entry.image = {};
        entry.state = State::failed;
        entry.error = "Too many large pictures are shown at the same time";
    }
}

Result<void> Store::take(Entry &entry, const Helper::Answer &answer) {
    const auto &reply = answer.reply;
    if (reply.status == wire::Status::failed) {
        return failure("Could not show " + std::string(entry.source()) + ": " + answer.message);
    }
    if (reply.status == wire::Status::missing) {
        entry.state = State::missing;
        set_pixels(entry, {});
        return {};
    }
    auto pixels = Pixels::from_memory_file(answer.pixels.get(), reply.width, reply.height);
    if (!pixels) {
        return std::unexpected(std::move(pixels.error()));
    }
    entry.state = State::ready;
    entry.natural_width = reply.natural_width;
    entry.natural_height = reply.natural_height;
    entry.symbolic = (reply.flags & wire::Reply::symbolic) != 0;
    entry.any_color = (reply.flags & wire::Reply::follows_color) == 0;
    set_pixels(entry, std::move(*pixels));
    return {};
}

void Store::arrived(std::uint32_t id, Helper::Answer answer) {
    const auto found =
        std::ranges::find_if(entries_, [id](const auto &entry) { return entry->wire.id == id; });
    if (found == entries_.end()) {
        return;
    }
    auto &entry = **found;
    entry.wire.id = 0;
    entry.decided = Clock::now();
    entry.error.clear();
    entry.natural_width = entry.natural_height = 0;
    entry.symbolic = entry.any_color = false;
    if (auto taken = take(entry, answer); !taken) {
        entry.state = State::failed;
        entry.error = std::move(taken.error().message);
        set_pixels(entry, {});
    }
    notify(entry);
    trim();
}

void Store::notify(const Entry &entry) {
    std::vector<std::uint32_t> ids;
    for (const auto &user : entry.users) {
        ids.push_back(user.id);
    }
    for (const auto id : ids) {
        // Any callback may drop this entry or its users.
        const auto alive = std::ranges::any_of(
            entries_, [&entry](const auto &other) { return other.get() == &entry; });
        if (!alive) {
            return;
        }
        const auto user = std::ranges::find(entry.users, id, &User::id);
        if (user != entry.users.end() && user->changed) {
            const auto changed = user->changed;
            changed();
        }
    }
}

void Store::erase(const Entry &entry) {
    bytes_ -= entry.pixels ? entry.pixels.bytes() : 0;
    const auto found = std::ranges::find_if(
        entries_, [&entry](const auto &other) { return other.get() == &entry; });
    std::swap(*found, entries_.back());
    entries_.pop_back();
}

void Store::drop(Entry &entry, std::uint32_t user) noexcept {
    std::erase_if(entry.users, [user](const User &other) { return other.id == user; });
    if (!entry.users.empty()) {
        return;
    }
    if (entry.unshared || (entry.wire.id != 0 && helper_.cancel(entry.wire.id))) {
        erase(entry);
        return;
    }
    entry.unused_since = Clock::now();
    trim();
    if (!forget_.running()) {
        forget_.start(options_.unused, options_.unused / 2);
    }
}

void Store::trim(const Entry *keep) {
    const auto unused = static_cast<std::size_t>(
        std::ranges::count_if(entries_, [](const auto &entry) { return entry->users.empty(); }));
    for (std::size_t left = unused; bytes_ > options_.bytes || left > unused_limit; --left) {
        const Entry *oldest = nullptr;
        for (const auto &entry : entries_) {
            if (entry->users.empty() && entry.get() != keep && entry->state != State::loading &&
                (oldest == nullptr || entry->unused_since < oldest->unused_since)) {
                oldest = entry.get();
            }
        }
        if (oldest == nullptr) {
            return;
        }
        erase(*oldest);
    }
}

void Store::forget(Clock::time_point since) {
    std::erase_if(entries_, [&](const auto &entry) {
        if (!entry->users.empty() || entry->unused_since > since) {
            return false;
        }
        bytes_ -= entry->pixels ? entry->pixels.bytes() : 0;
        return true;
    });
    forget_.stop();
    const Entry *next = nullptr;
    for (const auto &entry : entries_) {
        if (entry->users.empty() && (next == nullptr || entry->unused_since < next->unused_since)) {
            next = entry.get();
        }
    }
    if (next != nullptr) {
        forget_.start(next->unused_since + options_.unused - Clock::now(), options_.unused / 2);
    }
}

void Store::shrink() {
    forget(Clock::now());
    entries_.shrink_to_fit();
}

void Store::set_icon_theme(std::string_view name) {
    const auto theme = name.empty() || name.size() > limits::name ? "hicolor" : name;
    if (theme != theme_) {
        theme_ = theme;
        refresh();
    }
}

void Store::refresh() {
    std::erase_if(entries_, [this](const auto &entry) {
        if (!entry->by_name() || !entry->users.empty()) {
            return false;
        }
        bytes_ -= entry->pixels ? entry->pixels.bytes() : 0;
        return true;
    });
    for (const auto &entry : entries_) {
        if (entry->by_name()) {
            load(*entry);
        }
    }
}

Cache::Usage Store::usage() const noexcept {
    Cache::Usage usage{
        .pictures = entries_.size(), .bytes = bytes_, .helper_running = helper_.running()};
    for (const auto &entry : entries_) {
        usage.unused += entry->users.empty() ? 1 : 0;
    }
    return usage;
}

Handle::Handle(Handle &&other) noexcept
    : store_(other.store_), entry_(std::exchange(other.entry_, nullptr)), user_(other.user_) {}

Handle &Handle::operator=(Handle &&other) noexcept {
    std::swap(store_, other.store_);
    std::swap(entry_, other.entry_);
    std::swap(user_, other.user_);
    return *this;
}

Handle::~Handle() {
    if (entry_ != nullptr) {
        store_->drop(*entry_, user_);
    }
}

State Handle::state() const noexcept {
    return entry_ != nullptr ? entry_->state : State::missing;
}

const paint::Image *Handle::picture() const noexcept {
    return entry_ != nullptr && entry_->pixels ? &entry_->image : nullptr;
}

int Handle::natural_width() const noexcept {
    return entry_ != nullptr ? entry_->natural_width : 0;
}

int Handle::natural_height() const noexcept {
    return entry_ != nullptr ? entry_->natural_height : 0;
}

bool Handle::symbolic() const noexcept {
    return entry_ != nullptr && entry_->symbolic;
}

const std::string &Handle::error() const noexcept {
    static const std::string none;
    return entry_ != nullptr ? entry_->error : none;
}

Cache::Cache(Loop &loop, CacheOptions options)
    : store_(std::make_unique<Store>(loop, std::move(options))) {}

Cache::~Cache() = default;

Handle Cache::request(const Request &request, std::function<void()> changed) {
    return store_->request(request, std::move(changed));
}

Handle Cache::add(const RawImage &raw, const Target &target) {
    return store_->add(raw, target);
}

void Cache::set_icon_theme(std::string_view name) {
    store_->set_icon_theme(name);
}

void Cache::refresh() {
    store_->refresh();
}

void Cache::shrink() {
    store_->shrink();
}

Cache::Usage Cache::usage() const noexcept {
    return store_->usage();
}

} // namespace minnow::image
