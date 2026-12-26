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
    // changed() runs once at the start, and whenever a program copies something.
    static Result<std::unique_ptr<Clipboard>> create(Connection &connection,
                                                     std::function<void()> changed);
    ~Clipboard();
    Clipboard(const Clipboard &) = delete;
    Clipboard &operator=(const Clipboard &) = delete;

    // The kinds of data on the clipboard, such as "image/png". Empty if the
    // clipboard is.
    const std::vector<std::string> &types() const noexcept { return types_; }
    // The best kind of text there is, or empty.
    std::string_view text_type() const noexcept;
    bool has_text() const noexcept { return !text_type().empty(); }
    // False once the input device is gone, and the clipboard with it.
    bool usable() const noexcept { return device_ != nullptr; }

    // Runs from the loop. Fails if the other program takes too long or sends
    // more than the limit. A new read replaces one that is still
    // running, whose callback then never runs.
    using Read = std::function<void(Result<std::string> data)>;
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
    // this object is destroyed.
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
    struct Sending;
    Clipboard(Connection &connection, std::function<void()> changed);
    void receive();
    void finish(Result<std::string> data);
    void forget_content() noexcept;
    void send(Fd fd);

    Connection &connection_;
    std::function<void()> changed_;
    Owned<ext_data_control_device_v1> device_;
    // An offer is introduced first, and then becomes the clipboard.
    Owned<ext_data_control_offer_v1> introduced_, offer_;
    std::vector<std::string> introduced_types_, types_;
    Owned<ext_data_control_source_v1> source_;
    Content content_;
    std::unique_ptr<Reading> reading_;
    std::vector<std::unique_ptr<Sending>> sending_;
};

} // namespace minnow::wayland
