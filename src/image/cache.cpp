#include "image/cache.hpp"

#include "base/limits.hpp"
#include "base/picture.hpp"
#include "image/helper.hpp"
#include "image/known.hpp"
#include "image/pixels.hpp"
#include "image/raw.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::image {
namespace {

using Clock = Loop::Clock;

// Unused entries without pixels, such as missing icons, are small but not free.
constexpr std::size_t unused_limit = 512;

// The size of an icon that another program wants to see where a picture of any
// size may be.
constexpr int usual_icon = 48;

// If only the helper can tell whether a file has changed, how long its last
// answer counts. A failure counts longer, because it may have taken many seconds.
constexpr auto recently = std::chrono::seconds(1);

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

bool is_icon_name(std::string_view name) {
    return !name.empty() && name.size() <= limits::name && !name.contains('/') &&
           !name.contains('\0');
}

bool is_path(std::string_view path) {
    return path.starts_with('/') && path.size() < wire::path_limit && !path.contains('\0');
}

// Puts a file that another program sent where the helper can read it.
Result<Fd> memory_file(const std::vector<std::uint8_t> &content) {
    if (content.size() > limits::image_file) {
        return failure("The file is too large");
    }
    Fd file(memfd_create("minnow-picture", MFD_CLOEXEC));
    std::size_t done = 0;
    while (file && done < content.size()) {
        const auto size = write(file.get(), content.data() + done, content.size() - done);
        if (size <= 0) {
            break;
        }
        done += static_cast<std::size_t>(size);
    }
    if (!file || done < content.size() || lseek(file.get(), 0, SEEK_SET) != 0) {
        return system_failure("Could not hand over the picture", errno);
    }
    return file;
}

} // namespace

struct Entry {
    // The request as the helper gets it. The id is 0 unless an answer is due.
    wire::Request wire;
    // The source, then the folder.
    std::string texts;
    // Of the file. Empty as long as it is not known, and for everything else.
    wire::Stamp stamp;
    std::size_t hash = 0;

    State state = State::loading;
    // Raw pixels, which nobody can ask for a second time.
    bool unshared = false;
    // From another program, with a name such as "memory:5".
    bool memory = false;
    // It has the name of an icon to try first, and that is what is loading.
    bool themed = false, trying_icon = false;
    // An answer is due, but only on whether the file has changed. Until then,
    // everything stays as it is.
    bool checking = false;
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
    // When the helper last looked whether the file has changed.
    Clock::time_point checked;

    // Whether it depends on the icon theme.
    bool by_name() const noexcept { return memory ? themed : !unshared && !texts.starts_with('/'); }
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
    void send(Entry &entry, wire::Request request, std::string_view source, std::string_view folder,
              Fd file = {}, bool check = false);
    void load_icon(Entry &entry, const Picture &picture);
    void load_content(Entry &entry, const Picture &picture);
    void fail(Entry &entry, std::string message);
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
    wanted->memory = request.source.starts_with("memory:");
    wanted->texts = plain_path(request.source);
    const bool by_name = !wanted->memory && wanted->by_name();
    const std::size_t source_size = wanted->texts.size();
    const bool valid = wanted->memory ? Picture::find(wanted->texts) != nullptr
                       : by_name      ? is_icon_name(wanted->texts)
                                      : is_path(wanted->texts);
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
    const bool by_path = !by_name && !wanted->memory;
    Known::State known = Known::State::file;
    if (by_path) {
        const auto file = look_up(wanted->texts);
        known = file.state;
        wanted->stamp = file.stamp;
    }
    if (known == Known::State::nothing) {
        wanted->state = State::missing;
        wanted->decided = Clock::now();
    }
    wanted->hash = std::hash<std::string_view>{}(wanted->texts);

    Entry *found = nullptr;
    for (const auto &entry : entries_) {
        const auto &other = entry->wire;
        constexpr auto other_flags = static_cast<std::uint8_t>(~wire::Request::with_color);
        const bool same_color = other.color == wire.color &&
                                ((other.flags ^ wire.flags) & wire::Request::with_color) == 0;
        if (entry->hash != wanted->hash || entry->unshared || other.width != wire.width ||
            other.height != wire.height || other.scale != wire.scale || other.fit != wire.fit ||
            other.source_size != wire.source_size ||
            ((other.flags ^ wire.flags) & other_flags) != 0 || !(same_color || entry->any_color) ||
            entry->texts != wanted->texts) {
            continue;
        }
        if (known == Known::State::unsure) {
            // The latest one, which may still be on its way.
            if (found == nullptr || entry->state == State::loading ||
                (found->state != State::loading && entry->decided > found->decided)) {
                found = entry.get();
            }
        } else if (known == Known::State::file ? entry->stamp == wanted->stamp
                                               : entry->state == State::missing) {
            found = entry.get();
            break;
        }
    }
    if (found != nullptr) {
        const auto age = Clock::now() - found->decided;
        const bool failed = found->state == State::failed;
        const bool gone = failed || found->state == State::missing;
        const bool busy = found->state == State::loading || found->checking;
        if (known == Known::State::unsure && !busy) {
            // It is known which version was shown or failed.
            const bool can_check =
                found->stamp != wire::Stamp{} && !(gone && age >= options_.missing);
            if (can_check && std::min(age, Clock::now() - found->checked) >= recently) {
                send(*found, found->wire, found->source(), {}, {}, true);
            } else if (!can_check && age >= (failed ? options_.missing : recently)) {
                load(*found);
            }
        } else if (known == Known::State::file && gone && age >= options_.missing) {
            load(*found);
        }
        return use(*found, std::move(changed));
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
    if (!entry.memory) {
        send(entry, entry.wire, entry.source(),
             std::string_view(entry.texts).substr(entry.wire.source_size));
        return;
    }
    // Once a program has taken its picture back, the last one that was shown stays.
    if (const auto picture = Picture::find(entry.texts)) {
        load_icon(entry, *picture);
    }
}

void Store::send(Entry &entry, wire::Request request, std::string_view source,
                 std::string_view folder, Fd file, bool check) {
    if (entry.wire.id != 0) {
        helper_.cancel(entry.wire.id);
    }
    entry.checking = check;
    if (!check) {
        entry.state = State::loading;
    }
    last_id_ = std::max(last_id_ + 1, 1U);
    entry.wire.id = last_id_;
    request.id = last_id_;
    const auto theme =
        file || source.starts_with('/') ? std::string_view() : std::string_view(theme_);
    if (check) {
        request.flags |= wire::Request::known;
    }
    request.source_size = static_cast<std::uint16_t>(source.size());
    request.theme_size = static_cast<std::uint16_t>(theme.size());
    request.folder_size = static_cast<std::uint16_t>(folder.size());
    std::string message(reinterpret_cast<const char *>(&request), sizeof(request));
    message += source;
    message += theme;
    message += folder;
    if (check) {
        message.append(reinterpret_cast<const char *>(&entry.stamp), sizeof(entry.stamp));
    }
    helper_.send(request.id, std::move(message), std::move(file));
}

// Programs name an icon if they can, and send a picture in case there is no such icon.
void Store::load_icon(Entry &entry, const Picture &picture) {
    const auto &content = picture.content();
    entry.themed = is_icon_name(content.icon);
    entry.trying_icon = entry.themed || is_path(content.icon);
    if (!entry.trying_icon) {
        load_content(entry, picture);
        return;
    }
    auto request = entry.wire;
    std::string_view folder;
    if (entry.themed) {
        if (is_path(content.folder)) {
            folder = content.folder;
        }
        // Icons are square, and need a size.
        const auto [less, more] = std::minmax(request.width, request.height);
        const int side = less > 0 ? less : more;
        request.width = request.height = side > 0 ? side : usual_icon;
        request.fit = Fit::icon;
    }
    send(entry, request, content.icon, folder);
}

void Store::load_content(Entry &entry, const Picture &picture) {
    const auto &content = picture.content();
    entry.trying_icon = false;
    if (content.pixels == nullptr && !content.file.empty()) {
        auto file = memory_file(content.file);
        if (!file) {
            fail(entry, std::move(file.error().message));
            return;
        }
        auto request = entry.wire;
        request.flags |= wire::Request::attached;
        send(entry, request, {}, {}, std::move(*file));
        return;
    }
    entry.decided = Clock::now();
    if (content.pixels == nullptr) {
        entry.state = State::missing;
        set_pixels(entry, {});
        return;
    }
    const auto &wire = entry.wire;
    auto pixels = from_memory(*content.pixels, {.width = to_pixels(wire.width, wire.scale),
                                                .height = to_pixels(wire.height, wire.scale),
                                                .fit = wire.fit,
                                                .scale = wire.scale});
    if (!pixels) {
        fail(entry, std::move(pixels.error().message));
        return;
    }
    entry.state = State::ready;
    entry.any_color = true;
    entry.natural_width = content.pixels->width;
    entry.natural_height = content.pixels->height;
    set_pixels(entry, std::move(*pixels));
}

void Store::fail(Entry &entry, std::string message) {
    entry.state = State::failed;
    entry.decided = Clock::now();
    entry.error = std::move(message);
    set_pixels(entry, {});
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
        return failure(
            "Could not show " +
            (entry.memory ? "a picture from another program" : std::string(entry.source())) + ": " +
            answer.message);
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
    const bool unreachable =
        answer.reply.status == wire::Status::failed && answer.reply.stamp == wire::Stamp{};
    if (std::exchange(entry.checking, false) &&
        (answer.reply.status == wire::Status::unchanged || unreachable)) {
        // A failure does not become younger by this. It may be the drive's fault,
        // so the file gets another chance even if it stays the same.
        entry.checked = Clock::now();
        return;
    }
    entry.decided = Clock::now();
    entry.error.clear();
    entry.natural_width = entry.natural_height = 0;
    entry.symbolic = entry.any_color = false;
    const auto &reply = answer.reply;
    if (entry.texts.starts_with('/') &&
        (reply.status == wire::Status::missing || reply.stamp != wire::Stamp{})) {
        entry.stamp = reply.stamp;
    }
    if (entry.trying_icon && reply.status != wire::Status::ready) {
        const auto picture = Picture::find(entry.texts);
        if (picture && (picture->content().pixels || !picture->content().file.empty())) {
            load_content(entry, *picture);
            if (entry.state == State::loading) {
                return;
            }
            notify(entry);
            trim();
            return;
        }
    }
    entry.trying_icon = false;
    if (auto taken = take(entry, answer); !taken) {
        fail(entry, std::move(taken.error().message));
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
    const bool cancelled = entry.wire.id != 0 && helper_.cancel(entry.wire.id);
    if (cancelled) {
        entry.wire.id = 0;
    }
    // Names of pictures in memory are never used twice.
    if (entry.unshared || (cancelled && !std::exchange(entry.checking, false)) ||
        (entry.memory && !Picture::find(entry.texts))) {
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
