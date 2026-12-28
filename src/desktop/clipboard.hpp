#pragma once

#include "api/clipboard.hpp"
#include "base/loop.hpp"
#include "wayland/clipboard.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::desktop {

// The clipboard and its history, as minnow.clipboard. The connection must
// outlive it, but may be lost:
//     modules.provide(script::Clipboard_type,
//                     [&] { return std::make_unique<ClipboardHistory>(connection); });
//
// It reads what others copy only while the service runs. Something that comes
// with password_hint is not kept, unless it says that it is no secret. After the
// service has stopped nothing is kept, but what Minnow itself has copied can
// still be pasted.
class ClipboardHistory final : public api::Clipboard {
  public:
    static constexpr const char *password_hint = wayland::Clipboard::password_hint;
    // How much of a text is on its one line.
    static constexpr std::size_t preview_size = 256;

    explicit ClipboardHistory(wayland::Connection &connection);
    ~ClipboardHistory() override;

    bool available() override { return available_; }
    api::ClipboardEntry *current() override;
    std::vector<api::ClipboardEntry *> entries() override;
    std::int64_t limit() override { return static_cast<std::int64_t>(limit_); }
    Result<void> set_limit(std::int64_t value) override;
    Result<void> copy(std::string_view text) override;
    void clear() override;

  protected:
    void start() override;
    void stop() noexcept override;

  private:
    class Entry;

    // Gets the clipboard if there is one now.
    Result<void> open();
    void close() noexcept;
    // Gets another one if the input device is gone.
    void renew();
    // Something else is on the clipboard, or nothing.
    void selection_changed();
    void look();
    void read_content();
    void keep(std::string type, std::string data);
    void set_current(Entry *entry);
    void forget(Entry &entry);
    void trim();
    // Drops this entry and all older ones.
    void drop_from(std::size_t index) noexcept;

    wayland::Connection &connection_;
    std::unique_ptr<wayland::Clipboard> clipboard_;
    std::vector<std::unique_ptr<Entry>> entries_; // newest first
    Entry *current_ = nullptr;
    std::int64_t last_id_ = 0;
    std::size_t limit_ = limit_default;
    bool running_ = false;
    bool available_ = false;
    // What is on the clipboard now is not known yet. The current entry is the
    // one before it.
    bool arriving_ = false;
    // The compositor has told what is on this clipboard.
    bool worked_ = false;
    // The clipboard cannot be destroyed while it tells us something.
    Loop::Timer closing_;
    Signal<>::Listener ready_, support_changed_;
    Signal<const wayland::Connection::Global &>::Listener global_added_;
    Signal<const Error &>::Listener lost_;
    Signal<const wayland::Connection::Global &>::Listener global_removed_;
};

} // namespace minnow::desktop
