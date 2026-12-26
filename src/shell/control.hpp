#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"
#include "ctl/protocol.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::shell {

// Answers minnowctl on a socket that only the same user can open. There is one
// for each Wayland display, so this also keeps a second Minnow from starting.
class Control {
  public:
    // One request. Whoever has it answers once, now or later, and also when the
    // other side is gone by then.
    class Request {
      public:
        Request(Request &&) noexcept = default;
        Request &operator=(Request &&) noexcept = default;

        std::string_view method() const noexcept { return method_; }
        // An object, or null.
        yyjson_val *params() const noexcept { return params_; }

        // fill: makes the result, an object, in the document.
        void answer(const std::function<void(yyjson_mut_doc *, yyjson_mut_val *)> &fill = {});
        void refuse(std::string_view code, std::string_view message);

      private:
        friend Control;
        struct Client;
        Request(std::weak_ptr<Client> client, ctl::Document document);
        void send(yyjson_mut_doc *doc, yyjson_mut_val *root) const;
        std::weak_ptr<Client> client_;
        ctl::Document document_;
        std::string_view method_;
        yyjson_val *params_ = nullptr;
        yyjson_val *id_ = nullptr;
    };
    using Handler = std::function<void(Request request)>;

    // Fails if another Minnow is listening there.
    static Result<std::unique_ptr<Control>> create(Loop &loop, std::string path, Handler handler);
    ~Control();
    Control(const Control &) = delete;
    Control &operator=(const Control &) = delete;

  private:
    Control(Loop &loop, std::string path, Handler handler);
    Result<void> listen();
    void accept();
    void ready(const std::shared_ptr<Request::Client> &client, std::uint32_t events);
    void handle(const std::shared_ptr<Request::Client> &client, std::string_view line);

    Loop &loop_;
    std::string path_;
    Handler handler_;
    Fd socket_;
    Loop::Watch watch_;
    Loop::Timer retry_; // after there was no room for a client
    std::vector<std::shared_ptr<Request::Client>> clients_;
};

} // namespace minnow::shell
