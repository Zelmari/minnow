#include "desktop/adapters.hpp"
#include "desktop/json.hpp"

#include <algorithm>

namespace minnow::desktop {

namespace {

// See the documentation of the niri-ipc crate.
class Niri final : public Compositor {
  public:
    static Result<std::unique_ptr<Compositor>> connect(Loop &loop, const Address &address,
                                                       Handler handler) {
        auto self = std::unique_ptr<Niri>(new Niri(loop, address, std::move(handler)));
        auto channel = connect_channel(
            loop, address, Channel::Framing::lines,
            {.message = [self = self.get()](std::uint32_t,
                                            std::string_view body) { self->receive(body); },
             .closed = [self = self.get()] { self->end(false); }});
        if (!channel) {
            return std::unexpected(std::move(channel.error()));
        }
        self->events_ = std::move(*channel);
        self->events_->send(R"("EventStream")");
        return self;
    }

    // niri reads no more requests from a connection that receives events, so
    // this needs another one.
    bool move(std::uint64_t window, const std::string &workspace,
              const std::string &monitor) override {
        const auto target = std::ranges::find_if(workspaces_, [&](const Workspace &other) {
            return other.name == workspace && other.monitor == monitor;
        });
        if (target == workspaces_.end()) {
            return false;
        }
        if (!actions_) {
            auto channel = connect_channel(loop_, address_, Channel::Framing::lines,
                                           {.message =
                                                [this](std::uint32_t, std::string_view) {
                                                    if (--unanswered_ == 0) {
                                                        actions_.reset();
                                                    }
                                                },
                                            .closed = [this] { actions_.reset(); }});
            if (!channel) {
                return false;
            }
            actions_ = std::move(*channel);
            unanswered_ = 0;
        }
        ++unanswered_;
        actions_->send(R"({"Action":{"MoveWindowToWorkspace":{"window_id":)" +
                       std::to_string(window) + R"(,"reference":{"Id":)" +
                       std::to_string(target->key) + R"(},"focus":false}}})");
        return true;
    }

  private:
    Niri(Loop &loop, Address address, Handler handler)
        : Compositor(std::move(handler)), loop_(loop), address_(std::move(address)) {}

    // Nothing may follow this, because it can destroy this object.
    void end(bool unusable) {
        events_.reset();
        const auto ended = std::move(handler_.ended);
        ended(unusable);
    }

    void receive(std::string_view body) {
        const auto json = parse_json(body);
        // An event is an object with its name as the only key. So is the answer
        // to our request, which is Ok or Err.
        auto *message = yyjson_doc_get_root(json.get());
        yyjson_obj_iter keys;
        yyjson_obj_iter_init(message, &keys);
        auto *key = yyjson_obj_iter_next(&keys);
        const auto event = json_text(key);
        if (!key || event == "Err") {
            end(true);
            return;
        }
        if (apply(event, yyjson_obj_iter_get_val(key)) && complete_) {
            handler_.changed();
        }
    }

    bool apply(std::string_view event, yyjson_val *data) {
        std::size_t i, count;
        yyjson_val *row;
        if (event == "WindowOpenedOrChanged") {
            auto window = read_window(yyjson_obj_get(data, "window"));
            return window && put(std::move(*window));
        }
        if (event == "WindowClosed") {
            return drop(json_number(data, "id").value_or(0));
        }
        if (event == "WindowUrgencyChanged") {
            return set_attention(json_number(data, "id").value_or(0), json_true(data, "urgent"));
        }
        if (event == "WindowsChanged") {
            windows_.clear();
            yyjson_arr_foreach(yyjson_obj_get(data, "windows"), i, count, row) {
                if (auto window = read_window(row)) {
                    windows_.push_back(std::move(*window));
                }
            }
            // The first events are the state so far, with the workspaces first.
            complete_ = true;
            return true;
        }
        if (event == "WorkspacesChanged") {
            workspaces_.clear();
            yyjson_arr_foreach(yyjson_obj_get(data, "workspaces"), i, count, row) {
                // In ext_workspace_v1, the index is the name of an unnamed one.
                const auto id = json_number(row, "id");
                const auto index = json_number(row, "idx");
                const auto name = json_text(row, "name");
                if (id && index) {
                    workspaces_.push_back(
                        {.key = *id,
                         .name = name.empty() ? std::to_string(*index) : workspace_name(name),
                         .monitor = std::string(json_text(row, "output"))});
                }
            }
            return true;
        }
        return false;
    }

    static std::optional<Window> read_window(yyjson_val *row) {
        const auto id = json_number(row, "id");
        if (!id) {
            return std::nullopt;
        }
        return Window{.key = *id,
                      // niri uses its own number in ext_foreign_toplevel_list_v1.
                      .identifier = std::to_string(*id),
                      .workspace = json_number(row, "workspace_id"),
                      .attention = json_true(row, "is_urgent"),
                      .sandbox = {}};
    }

    Loop &loop_;
    Address address_;
    std::unique_ptr<Channel> events_;
    // Only while a request waits for its answer.
    std::unique_ptr<Channel> actions_;
    int unanswered_ = 0;
    bool complete_ = false;
};

} // namespace

Result<std::unique_ptr<Compositor>> connect_niri(Loop &loop, const Compositor::Address &address,
                                                 Compositor::Handler handler) {
    return Niri::connect(loop, address, std::move(handler));
}

} // namespace minnow::desktop
