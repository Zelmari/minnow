#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "desktop/adapters.hpp"
#include "desktop/json.hpp"

#include <algorithm>
#include <charconv>

namespace minnow::desktop {

namespace {

constexpr std::size_t most_outputs = 16;
constexpr std::size_t longest_output_name = 64;

// See docs/ipc.md in Seaside.
class Seaside final : public Compositor {
  public:
    static Result<std::unique_ptr<Compositor>> connect(Loop &loop, const Address &address,
                                                       Handler handler) {
        auto self = std::unique_ptr<Seaside>(new Seaside(std::move(handler)));
        auto channel = connect_channel(
            loop, address, Channel::Framing::lines,
            {.message = [self = self.get()](std::uint32_t,
                                            std::string_view body) { self->receive(body); },
             .closed = [self = self.get()] { self->end(false); }});
        if (!channel) {
            return std::unexpected(std::move(channel.error()));
        }
        self->channel_ = std::move(*channel);
        // Subscribing before asking misses nothing. Titles are not needed, so
        // they do not wake us either.
        self->subscription_ =
            self->request("events.subscribe", R"({"events":["window.mapped","window.unmapped",)"
                                              R"("window.destroyed","window.changed",)"
                                              R"("output.changed"]})");
        self->query_ = self->request("query.windows", "{}");
        self->outputs_query_ = self->request("query.outputs", "{}");
        return self;
    }

    bool move(std::uint64_t window, const std::string &workspace,
              const std::string &monitor) override {
        std::uint64_t number = 0;
        const auto *end = workspace.data() + workspace.size();
        if (const auto [rest, error] = std::from_chars(workspace.data(), end, number);
            error != std::errc() || rest != end) {
            return false;
        }
        // Each monitor has its own workspaces 1 to 10. Without a monitor,
        // Seaside counts on the window's own.
        std::string output;
        if (const auto found = std::ranges::find(outputs_, monitor, &Output::connector);
            !monitor.empty() && found != outputs_.end()) {
            output = found->id;
        }
        // This leaves the view alone, but only works between hidden workspaces.
        moves_.push_back(
            {request("action.window_move_background", move_parameters(window, number, output)),
             window, number, output});
        return true;
    }

  private:
    struct Move {
        std::uint64_t request;
        std::uint64_t window;
        std::uint64_t workspace;
        std::string output;
    };

    struct Output {
        std::string id;
        std::string connector;
        bool connected = false;
    };

    explicit Seaside(Handler handler) : Compositor(std::move(handler)) { list_workspaces(); }

    static std::string move_parameters(std::uint64_t window, std::uint64_t workspace,
                                       const std::string &output) {
        auto text = R"({"window_id":)" + std::to_string(window) + R"(,"workspace_id":)" +
                    std::to_string(workspace);
        if (!output.empty()) {
            text += R"(,"output_id":")" + output + '"';
        }
        return text + "}";
    }

    // The monitors in the order Seaside first named them. Workspace keys are
    // 16 apart for each, so the first monitor has keys 1 to 10.
    std::uint64_t output_index(std::string_view id) {
        const auto found = std::ranges::find(outputs_, id, &Output::id);
        if (found != outputs_.end()) {
            return static_cast<std::uint64_t>(found - outputs_.begin());
        }
        if (id.empty() || outputs_.size() >= most_outputs) {
            return 0;
        }
        outputs_.push_back({.id = std::string(id), .connector = {}, .connected = false});
        return outputs_.size() - 1;
    }

    // Names repeat on every monitor, so they also need the monitor once there
    // are several.
    bool list_workspaces() {
        std::vector<std::size_t> shown;
        for (std::size_t index = 0; index < outputs_.size(); ++index) {
            if (outputs_[index].connected) {
                shown.push_back(index);
            }
        }
        const bool several = shown.size() > 1;
        if (shown.empty()) {
            shown.push_back(0);
        }
        std::vector<Workspace> next;
        for (const auto index : shown) {
            for (std::uint64_t number = 1; number <= 10; ++number) {
                next.push_back({.key = index * 16 + number,
                                .name = std::to_string(number),
                                .monitor = several ? outputs_[index].connector : ""});
            }
        }
        if (next == workspaces_) {
            return false;
        }
        workspaces_ = std::move(next);
        return true;
    }

    bool read_outputs(yyjson_val *result) {
        std::size_t i, count;
        yyjson_val *row;
        for (auto &output : outputs_) {
            output.connected = false;
        }
        yyjson_arr_foreach(yyjson_obj_get(result, "outputs"), i, count, row) {
            const auto id = json_text(row, "id");
            if (id.empty() || id.size() > longest_output_name) {
                continue;
            }
            auto &output = outputs_[output_index(id)];
            if (output.id == id) {
                output.connector = clean_line(json_text(row, "connector"), longest_output_name);
                output.connected = json_true(row, "connected") && json_true(row, "enabled");
            }
        }
        return list_workspaces();
    }

    std::uint64_t request(std::string_view method, std::string_view parameters) {
        std::string text = R"({"v":1,"id":)" + std::to_string(++last_request_) + R"(,"method":")";
        text += method;
        text += R"(","params":)";
        text += parameters;
        text += '}';
        channel_->send(text);
        return last_request_;
    }

    // Nothing may follow this, because it can destroy this object.
    void end(bool unusable) {
        channel_.reset();
        const auto ended = std::move(handler_.ended);
        ended(unusable);
    }

    void receive(std::string_view body) {
        const auto json = parse_json(body);
        auto *message = yyjson_doc_get_root(json.get());
        if (!yyjson_is_obj(message)) {
            end(true);
        } else if (const auto event = json_text(message, "event"); !event.empty()) {
            // The answer to the query already contains earlier events.
            if (complete_ && json_number(message, "seq").value_or(0) > sequence_ &&
                apply(event, yyjson_obj_get(message, "data"))) {
                handler_.changed();
            }
        } else {
            answer(message);
        }
    }

    void answer(yyjson_val *message) {
        const auto id = json_number(message, "id").value_or(0);
        const bool succeeded = json_true(message, "ok");
        if (id == outputs_query_) {
            outputs_query_ = 0;
            if (succeeded && read_outputs(yyjson_obj_get(message, "result")) && complete_) {
                handler_.changed();
            }
        } else if (id == query_ && succeeded) {
            sequence_ = json_number(message, "seq").value_or(0);
            std::size_t i, count;
            yyjson_val *row;
            yyjson_arr_foreach(yyjson_obj_get(yyjson_obj_get(message, "result"), "windows"), i,
                               count, row) {
                add(json_number(row, "id"), row);
            }
            complete_ = true;
            handler_.changed();
        } else if (id == query_ || (id == subscription_ && !succeeded)) {
            end(true);
        } else if (const auto move = std::ranges::find(moves_, id, &Move::request);
                   move != moves_.end()) {
            const auto window = move->window;
            const auto workspace = move->workspace;
            const auto output = move->output;
            moves_.erase(move);
            if (json_text(yyjson_obj_get(message, "error"), "code") == "invalid_state") {
                request("action.window_to_workspace", move_parameters(window, workspace, output));
            }
        }
    }

    bool apply(std::string_view event, yyjson_val *data) {
        if (event == "output.changed") {
            // The event has no connector, so ask again.
            if (!outputs_query_) {
                outputs_query_ = request("query.outputs", "{}");
            }
            return false;
        }
        const auto id = json_number(data, "window_id");
        if (!id) {
            return false;
        }
        if (event == "window.mapped") {
            return add(id, data);
        }
        if (event == "window.unmapped" || event == "window.destroyed") {
            return drop(*id);
        }
        const auto window = std::ranges::find(windows_, *id, &Window::key);
        if (event != "window.changed" || window == windows_.end()) {
            return false;
        }
        auto next = *window;
        update(next, data);
        return put(std::move(next));
    }

    bool add(std::optional<std::uint64_t> id, yyjson_val *row) {
        if (!id || !json_true(row, "mapped")) {
            return false;
        }
        auto *sandbox = yyjson_obj_get(row, "sandbox");
        auto name = json_text(sandbox, "app_id");
        if (name.empty()) {
            name = json_text(sandbox, "engine");
        }
        Window window{.key = *id,
                      .identifier = std::string(json_text(row, "identifier")),
                      .workspace = {},
                      .sandbox = clean_line(name, limits::app_id)};
        update(window, row);
        return put(std::move(window));
    }

    void update(Window &window, yyjson_val *row) {
        const auto number = json_number(row, "workspace_id");
        const auto output = json_text(row, "output_id");
        window.workspace = number && *number >= 1 && *number <= 10
                               ? std::optional(output_index(output) * 16 + *number)
                               : std::nullopt;
        window.attention = json_true(row, "attention");
    }

    std::unique_ptr<Channel> channel_;
    std::uint64_t last_request_ = 0;
    std::uint64_t subscription_ = 0;
    std::uint64_t query_ = 0;
    std::uint64_t outputs_query_ = 0;
    std::uint64_t sequence_ = 0;
    std::vector<Move> moves_;
    std::vector<Output> outputs_;
    bool complete_ = false;
};

} // namespace

Result<std::unique_ptr<Compositor>> connect_seaside(Loop &loop, const Compositor::Address &address,
                                                    Compositor::Handler handler) {
    return Seaside::connect(loop, address, std::move(handler));
}

} // namespace minnow::desktop
