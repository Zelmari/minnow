#pragma once

#include "base/fd.hpp"
#include "base/limits.hpp"
#include "wayland/connection.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct ext_data_control_device_v1;
struct ext_data_control_offer_v1;
struct ext_data_control_source_v1;

namespace minnow::wayland {

// The clipboard, without needing the focus. Nothing is copied into Minnow until
// someone calls read().
class Clipboard {
  public:
    // Password managers offer this kind of data next to the password.
    static constexpr const char *password_hint = "x-kde-passwordManagerHint";

    // changed() runs once at the start, and whenever a program copies something.
    static Result<std::unique_ptr<Clipboard>> create(Connection &connection,
                                                     std::function<void()> changed);
    ~Clipboard();
    Clipboard(const Clipboard &) = delete;
    Clipboard &operator=(const Clipboard &) = delete;

    // The kinds of data on the clipboard, such as "image/png". Empty if the
    // clipboard is.
    const std::vector<std::string> &types() const noexcept;
    // The best kind of text there is, or empty.
    std::string_view text_type() const noexcept;
    bool has_text() const noexcept { return !text_type().empty(); }
    // False once the input device is gone, and the clipboard with it.
    bool usable() const noexcept;

    // For the connection, which keeps them.
    struct Device;
    struct Paste;

    // Runs from the loop. Fails if the other program takes too long or sends
    // more than the limit. A new read replaces one that is still
    // running, whose callback then never runs. The callback may move the text
    // away; what stays behind is wiped after it returns.
    using Read = std::function<void(Result<std::string> &data)>;
    void read(const std::string &type, Read done, std::size_t limit = limits::clipboard);
    void read_text(Read done) { read(std::string(text_type()), std::move(done)); }
    // The callback of a read that is still running never runs.
    void cancel_read() noexcept;

    struct Content {
        std::vector<std::string> types;
        std::string_view data;            // the same for all types
        std::shared_ptr<const void> keep; // keeps the data alive
    };
    // Offers data to other programs, until another program copies something or
    // this object is destroyed. Those that are reading then still get all of it.
    void write(Content content);
    void write_text(std::shared_ptr<const std::string> text);
    void write_text(std::string text) {
        write_text(std::make_shared<const std::string>(std::move(text)));
    }
    // Whether that is still so.
    bool owns() const noexcept { return source_ != nullptr; }
    void clear();

  private:
    struct Events;
    struct Reading;
    static std::size_t kept_bytes(const std::vector<std::unique_ptr<Paste>> &pastes);
    Clipboard(Connection &connection, Device &device, std::function<void()> changed);
    void tell();
    void receive();
    void finish(Result<std::string> data);
    void forget_content() noexcept;
    void send(Fd fd);

    Connection &connection_;
    std::function<void()> changed_;
    Device &device_;
    // Tells what a device already knew. The compositor does not repeat it.
    Loop::Timer first_;
    Owned<ext_data_control_source_v1> source_;
    Content content_;
    std::unique_ptr<Reading> reading_;
};

} // namespace minnow::wayland
