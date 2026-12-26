#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "desktop/adapters.hpp"
#include "desktop/json.hpp"

#include <algorithm>
#include <utility>

namespace minnow::desktop {

namespace {

// See sway-ipc(7).
class Sway final : public Compositor {
  public:
    static Result<std::unique_ptr<Compositor>> connect(Loop &loop, const Address &address,
                                                       Handler handler) {
        auto self = std::unique_ptr<Sway>(new Sway(std::move(handler)));
        auto channel = connect_channel(
            loop, address, Channel::Framing::i3,
            {.message = [self = self.get()](std::uint32_t type,
                                            std::string_view body) { self->receive(type, body); },
             .closed = [self = self.get()] { self->end(false); }});
        if (!channel) {
            return std::unexpected(std::move(channel.error()));
        }
        self->channel_ = std::move(*channel);
        self->channel_->send(R"(["window","workspace"])", subscribe);
        self->request_tree();
        return self;
    }

    bool move(std::uint64_t window, const std::string &workspace, const std::string &) override {
        // Sway would create a workspace that does not exist.
        if (workspace.empty() || !std::ranges::contains(workspaces_, workspace, &Workspace::name)) {
            return false;
        }
        std::string quoted;
        for (const char c : workspace) {
            if (c == '"' || c == '\\') {
                quoted += '\\';
            }
            quoted += c;
        }
        channel_->send("[con_id=" + std::to_string(window) +
                           "] move --no-auto-back-and-forth container to workspace \"" + quoted +
                           '"',
                       run_command);
        return true;
    }

    // Sway reports nothing when a window leaves the scratchpad, or when moving
    // several windows that share a container.
    void window_shown() override { request_tree(); }

  private:
    enum Type : std::uint32_t {
        run_command = 0,
        subscribe = 2,
        get_tree = 4,
        workspace_event = 0x80000000,
        window_event = 0x80000003,
    };

    explicit Sway(Handler handler) : Compositor(std::move(handler)) {}

    // Nothing may follow this, because it can destroy this object.
    void end(bool unusable) {
        channel_.reset();
        const auto ended = std::move(handler_.ended);
        ended(unusable);
    }

    // Events do not say which workspace a window is on, only the tree does. One
    // request at a time is enough: a change that comes before the answer asks
    // once more.
    void request_tree() {
        outdated_ = asking_;
        if (!asking_) {
            asking_ = true;
            channel_->send({}, get_tree);
        }
    }

    void receive(std::uint32_t type, std::string_view body) {
        const auto json = parse_json(body);
        auto *message = yyjson_doc_get_root(json.get());
        if (!message) {
            end(true);
        } else if (type == subscribe) {
            if (!json_true(message, "success")) {
                end(true);
            }
        } else if (type == get_tree) {
            asking_ = false;
            if (outdated_) {
                request_tree();
            }
            read_tree(message);
        } else if (type == window_event) {
            window_changed(json_text(message, "change"), yyjson_obj_get(message, "container"));
        } else if (type == workspace_event && json_text(message, "change") != "urgent") {
            request_tree();
        }
    }

    void window_changed(std::string_view change, yyjson_val *container) {
        const auto id = json_number(container, "id").value_or(0);
        if (change == "close" || change == "urgent") {
            if (change == "close" ? drop(id) : set_attention(id, json_true(container, "urgent"))) {
                handler_.changed();
            }
        } else if (change != "title" && change != "mark" && change != "floating" &&
                   change != "fullscreen_mode") {
            request_tree();
        }
    }

    void read_tree(yyjson_val *root) {
        struct Node {
            yyjson_val *value;
            std::optional<std::uint64_t> workspace;
        };
        std::vector<Window> windows;
        std::vector<Workspace> workspaces;
        std::vector<Node> left{{root, {}}};
        while (!left.empty()) {
            auto [node, workspace] = left.back();
            left.pop_back();
            const auto id = json_number(node, "id").value_or(0);
            const auto name = json_text(node, "name");
            // The scratchpad looks like a workspace here, but is not in the list
            // of the protocol.
            if (json_text(node, "type") == "workspace" && name != "__i3_scratch") {
                workspace = id;
                workspaces.push_back({.key = id, .name = workspace_name(name), .monitor = {}});
            }
            if (const auto identifier = json_text(node, "foreign_toplevel_identifier");
                !identifier.empty()) {
                auto sandbox = json_text(node, "sandbox_app_id");
                if (sandbox.empty()) {
                    sandbox = json_text(node, "sandbox_engine");
                }
                windows.push_back({.key = id,
                                   .identifier = std::string(identifier),
                                   .workspace = workspace,
                                   .attention = json_true(node, "urgent"),
                                   .sandbox = clean_line(sandbox, limits::app_id)});
            }
            for (const auto *key : {"nodes", "floating_nodes"}) {
                std::size_t i, count;
                yyjson_val *child;
                yyjson_arr_foreach(yyjson_obj_get(node, key), i, count, child) {
                    left.push_back({child, workspace});
                }
            }
        }
        const bool first = !std::exchange(complete_, true);
        if (first || windows != windows_ || workspaces != workspaces_) {
            windows_ = std::move(windows);
            workspaces_ = std::move(workspaces);
            handler_.changed();
        }
    }

    std::unique_ptr<Channel> channel_;
    // A request for the tree is on its way, and its answer may be too old.
    bool asking_ = false;
    bool outdated_ = false;
    bool complete_ = false;
};

} // namespace

Result<std::unique_ptr<Compositor>> connect_sway(Loop &loop, const Compositor::Address &address,
                                                 Compositor::Handler handler) {
    return Sway::connect(loop, address, std::move(handler));
}

} // namespace minnow::desktop
