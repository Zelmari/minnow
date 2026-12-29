#include "desktop/clipboard.hpp"

#include "base/limits.hpp"
#include "base/memory.hpp"
#include "base/picture.hpp"
#include "base/utf8.hpp"

#include <algorithm>
#include <array>
#include <ctime>
#include <utility>

namespace minnow::desktop {
namespace {

// What Minnow can show, the best first.
constexpr std::array<const char *, 3> picture_types{"image/png", "image/webp", "image/jpeg"};

constexpr std::string_view spaces = " \t\r\n";

} // namespace

class ClipboardHistory::Entry final : public api::ClipboardEntry {
  public:
    Entry(ClipboardHistory &history, std::int64_t id, std::string type, std::string data)
        : history_(history), id_(id), type_(std::move(type)) {
        if (type_.starts_with("image/")) {
            picture_ = Picture::create({.file = {data.begin(), data.end()}});
        } else {
            data.shrink_to_fit();
            text_ = std::make_shared<const std::string>(std::move(data));
        }
        touch();
    }

    std::int64_t id() override { return id_; }
    std::string preview() override {
        if (!text_) {
            return {};
        }
        // Spaces at the start would hide what is behind them.
        const auto text = std::string_view(*text_);
        return clean_line(text.substr(std::min(text.find_first_not_of(spaces), text.size())),
                          preview_size);
    }
    std::optional<std::string> text() override {
        return text_ ? std::optional(*text_) : std::nullopt;
    }
    std::optional<std::string> picture() override {
        return picture_ ? std::optional(picture_->name()) : std::nullopt;
    }
    std::string type() override { return type_; }
    std::int64_t size() override { return static_cast<std::int64_t>(data().size()); }
    std::int64_t time() override { return time_; }

    Result<void> copy() override {
        // Its owner may offer it in more formats than Minnow has kept.
        if (history_.current_ == this && !history_.arriving_) {
            return {};
        }
        if (auto opened = history_.open(); !opened) {
            return opened;
        }
        if (text_) {
            history_.clipboard_->write_text(text_);
        } else {
            history_.clipboard_->write({{type_}, data(), picture_});
        }
        history_.arriving_ = true;
        return {};
    }
    // Destroys this.
    void remove() override { history_.forget(*this); }

    std::string_view data() const noexcept {
        if (text_) {
            return *text_;
        }
        const auto &file = picture_->content().file;
        return {reinterpret_cast<const char *>(file.data()), file.size()};
    }
    bool is_picture() const noexcept { return picture_ != nullptr; }
    void touch() {
        if (const auto now = std::time(nullptr); std::exchange(time_, now) != now) {
            changed(time_field);
        }
    }

  private:
    ClipboardHistory &history_;
    std::int64_t id_, time_ = 0;
    std::string type_;
    // One of these.
    std::shared_ptr<const std::string> text_;
    std::shared_ptr<const Picture> picture_;
};

ClipboardHistory::ClipboardHistory(wayland::Connection &connection)
    : connection_(connection), closing_(connection.loop(), [this] {
          const bool worked = std::exchange(worked_, false);
          close();
          // Not if the compositor ends each one at once.
          if (worked) {
              renew();
          }
      }) {
    const auto retry = [this] { renew(); };
    ready_ = connection.on_ready.listen(retry);
    support_changed_ = connection.on_support_changed.listen(retry);
    // It also needs an input device, which can come later.
    global_added_ = connection.on_global_added.listen([this](const auto &) { renew(); });
    global_removed_ = connection.on_global_removed.listen([this](const auto &) { renew(); });
    lost_ = connection.on_lost.listen([this](const Error &) {
        close();
        set_current(nullptr);
    });
}

ClipboardHistory::~ClipboardHistory() = default;

api::ClipboardEntry *ClipboardHistory::current() {
    return current_;
}

std::vector<api::ClipboardEntry *> ClipboardHistory::entries() {
    std::vector<api::ClipboardEntry *> result;
    result.reserve(entries_.size());
    for (const auto &entry : entries_) {
        result.push_back(entry.get());
    }
    return result;
}

Result<void> ClipboardHistory::set_limit(std::int64_t value) {
    if (const auto next = static_cast<std::size_t>(std::max<std::int64_t>(value, 1));
        next != std::exchange(limit_, next)) {
        changed(limit_field);
        trim();
    }
    return {};
}

Result<void> ClipboardHistory::copy(std::string_view text) {
    auto opened = open();
    if (opened) {
        clipboard_->write_text(std::string(text));
        arriving_ = true;
    }
    return opened;
}

void ClipboardHistory::clear() {
    if (open()) {
        clipboard_->cancel_read();
        clipboard_->clear();
    }
    set_current(nullptr);
    if (!entries_.empty()) {
        drop_from(0);
        changed(entries_field);
    }
}

void ClipboardHistory::start() {
    running_ = true;
    if (clipboard_) {
        look();
    } else {
        (void)open();
    }
}

void ClipboardHistory::stop() noexcept {
    running_ = false;
    arriving_ = false;
    current_ = nullptr;
    if (!clipboard_ || !clipboard_->owns()) {
        close();
    }
    drop_from(0);
}

Result<void> ClipboardHistory::open() {
    closing_.stop();
    if (clipboard_ && clipboard_->usable()) {
        return {};
    }
    auto created = wayland::Clipboard::create(connection_, [this] { selection_changed(); });
    if (!created) {
        close();
        return std::unexpected(std::move(created.error()));
    }
    clipboard_ = std::move(*created);
    if (!std::exchange(available_, true)) {
        changed(available_field);
    }
    return {};
}

void ClipboardHistory::renew() {
    if (connection_.ready() && running_ && !(clipboard_ && clipboard_->usable())) {
        (void)open();
    }
}

void ClipboardHistory::close() noexcept {
    clipboard_.reset();
    if (std::exchange(available_, false)) {
        changed(available_field);
    }
}

void ClipboardHistory::selection_changed() {
    worked_ = worked_ || clipboard_->usable();
    if (!clipboard_->usable() || (!running_ && !clipboard_->owns())) {
        set_current(nullptr);
        closing_.start({});
    } else if (running_) {
        look();
    }
}

void ClipboardHistory::look() {
    // It would answer with what is not on the clipboard any more.
    clipboard_->cancel_read();
    arriving_ = true;
    if (!std::ranges::contains(clipboard_->types(), password_hint)) {
        read_content();
        return;
    }
    // Until it is clear that this is no secret, it counts as one.
    set_current(nullptr);
    arriving_ = true;
    clipboard_->read(
        password_hint,
        [this](const Result<std::string> &hint) {
            if (hint && !hint->empty() && !hint->starts_with("secret")) {
                read_content();
            } else {
                set_current(nullptr);
            }
        },
        limits::name);
}

void ClipboardHistory::read_content() {
    std::string type(clipboard_->text_type());
    auto limit = limits::clipboard;
    if (type.empty()) {
        limit = limits::clipboard_picture;
        for (const std::string_view candidate : picture_types) {
            if (std::ranges::contains(clipboard_->types(), candidate)) {
                type = candidate;
                break;
            }
        }
    }
    if (type.empty()) {
        set_current(nullptr);
        return;
    }
    clipboard_->read(
        type,
        [this, type](Result<std::string> &data) {
            if (data && running_) {
                keep(type, std::move(*data));
            } else {
                set_current(nullptr);
            }
        },
        limit);
}

void ClipboardHistory::keep(std::string type, std::string data) {
    const bool is_picture = type.starts_with("image/");
    if (data.empty() || (!is_picture && data.find_first_not_of(spaces) == std::string::npos)) {
        set_current(nullptr);
        return;
    }
    const auto same = std::ranges::find_if(entries_, [&](const auto &entry) {
        return entry->is_picture() == is_picture && entry->data() == data;
    });
    if (same != entries_.end()) {
        (*same)->touch();
        if (same != entries_.begin()) {
            std::rotate(entries_.begin(), same, same + 1);
            changed(entries_field);
        }
    } else {
        entries_.insert(entries_.begin(),
                        std::make_unique<Entry>(*this, ++last_id_,
                                                is_picture ? std::move(type) : "text/plain",
                                                std::move(data)));
        changed(entries_field);
        trim();
    }
    set_current(entries_.front().get());
}

void ClipboardHistory::set_current(Entry *entry) {
    arriving_ = false;
    if (std::exchange(current_, entry) != entry) {
        changed(current_field);
    }
}

void ClipboardHistory::forget(Entry &entry) {
    if (&entry == current_) {
        // Something newer that is on its way is not what was removed.
        if (!arriving_) {
            clipboard_->clear();
        }
        current_ = nullptr;
        changed(current_field);
    }
    const auto size = entry.data().size();
    std::erase_if(entries_, [&](const auto &item) { return item.get() == &entry; });
    return_memory(size);
    changed(entries_field);
}

void ClipboardHistory::trim() {
    std::size_t count = 0, bytes = 0;
    const auto first = std::ranges::find_if(entries_, [&](const auto &entry) {
        bytes += entry->data().size();
        return ++count > limit_ || (count > 1 && bytes > limits::clipboard_history);
    });
    if (first != entries_.end()) {
        drop_from(static_cast<std::size_t>(first - entries_.begin()));
        changed(entries_field);
    }
}

void ClipboardHistory::drop_from(std::size_t index) noexcept {
    std::size_t size = 0;
    for (auto i = index; i < entries_.size(); ++i) {
        size += entries_[i]->data().size();
    }
    entries_.resize(std::min(index, entries_.size()));
    return_memory(size);
}

} // namespace minnow::desktop
