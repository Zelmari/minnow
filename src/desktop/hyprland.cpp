#include "desktop/adapters.hpp"
#include "desktop/json.hpp"

#include <algorithm>
#include <charconv>
#include <deque>
#include <ranges>
#include <utility>

namespace minnow::desktop {

namespace {

// See https://wiki.hypr.land/IPC/. Written from the documentation and the
// source of versions 0.55 and 0.57.
class Hyprland final : public Compositor {
  public:
    static Result<std::unique_ptr<Compositor>> connect(Loop &loop, const Address &address,
                                                       Handler handler) {
        auto self = std::unique_ptr<Hyprland>(new Hyprland(loop, address, std::move(handler)));
        auto events = address;
        events.path += "/.socket2.sock";
        self->address_.path += "/.socket.sock";
        auto channel = connect_channel(
            loop, events, Channel::Framing::lines,
            {.message = [self = self.get()](std::uint32_t,
                                            std::string_view body) { self->event(body); },
             .closed = [self = self.get()] { self->end(false); }});
        if (!channel) {
            return std::unexpected(std::move(channel.error()));
        }
        self->events_ = std::move(*channel);
        self->ask_windows();
        return self;
    }

    void move(std::uint64_t window, const std::string &workspace, const std::string &) override {
        moves_.push_back({window, workspace});
        if (!std::exchange(asked_syntax_, true)) {
            ask("j/status", &Hyprland::read_syntax);
        }
        ask("j/workspaces", &Hyprland::move_next);
    }

  private:
    // Handles an answer. Returns false after it ended the connection.
    using Answer = bool (Hyprland::*)(std::string_view answer);
    struct Question {
        std::string text;
        Answer answer;
    };
    struct Move {
        std::uint64_t window;
        std::string workspace;
    };

    Hyprland(Loop &loop, Address address, Handler handler)
        : Compositor(std::move(handler)), loop_(loop), address_(std::move(address)),
          failure_(loop, [this] { end(false); }) {}

    // Nothing may follow this, because it can destroy this object.
    void end(bool unusable) {
        events_.reset();
        asking_.reset();
        const auto ended = std::move(handler_.ended);
        ended(unusable);
    }

    // Hyprland answers one question for each connection, and stands still while
    // one is open. So there is only one at a time.
    void ask(std::string text, Answer answer) {
        questions_.push_back({std::move(text), answer});
        ask_next();
    }

    void ask_next() {
        if (asking_ || questions_.empty()) {
            return;
        }
        auto channel = connect_channel(
            loop_, address_, Channel::Framing::whole,
            {.message = [this](std::uint32_t, std::string_view body) { answered(body); },
             .closed = [this] { end(false); }});
        if (!channel) {
            failure_.start({});
            return;
        }
        asking_ = std::move(*channel);
        asking_->send(questions_.front().text);
    }

    void answered(std::string_view body) {
        asking_.reset();
        const auto answer = questions_.front().answer;
        questions_.pop_front();
        if ((this->*answer)(body)) {
            ask_next();
        }
    }

    // The events tell too little about a new or moved window. Those that come
    // while a question is on its way can be too late for its answer.
    void ask_windows() {
        const auto waiting = questions_ | std::views::drop(asking_ ? 1 : 0);
        if (std::ranges::none_of(waiting, [](const Question &question) {
                return question.answer == &Hyprland::read_windows;
            })) {
            ask("j/clients", &Hyprland::read_windows);
        }
    }

    // NAME>>DATA, where DATA starts with the address of the window.
    void event(std::string_view line) {
        const auto end = line.find(">>");
        const auto name = line.substr(0, end);
        if (name == "openwindow" || name == "movewindowv2" || name == "renameworkspace") {
            ask_windows();
            return;
        }
        if (name != "closewindow" && name != "urgent" && name != "activewindowv2") {
            return;
        }
        const auto window = number(line.substr(std::min(line.size(), end + 2)));
        if (window &&
            (name == "closewindow" ? drop(*window) : set_attention(*window, name == "urgent"))) {
            handler_.changed();
        }
    }

    static std::optional<std::uint64_t> number(std::string_view text) {
        if (text.starts_with("0x")) {
            text.remove_prefix(2);
        }
        std::uint64_t value = 0;
        const auto [rest, error] =
            std::from_chars(text.data(), text.data() + text.size(), value, 16);
        return error == std::errc() ? std::optional(value) : std::nullopt;
    }

    bool read_windows(std::string_view answer) {
        const auto json = parse_json(answer);
        auto *rows = yyjson_doc_get_root(json.get());
        if (!yyjson_is_arr(rows)) {
            // An empty answer means that Hyprland closed too early.
            end(!answer.empty());
            return false;
        }
        std::vector<Window> windows;
        std::vector<Workspace> workspaces;
        std::size_t i, count;
        yyjson_val *row;
        yyjson_arr_foreach(rows, i, count, row) {
            const auto key = number(json_text(row, "address"));
            const auto identifier = json_text(row, "stableId");
            if (!key || identifier.empty()) {
                continue;
            }
            Window window{
                .key = *key, .identifier = std::string(identifier), .workspace = {}, .sandbox = {}};
            // Hyprland tells when attention is wanted, but not later.
            const auto known = std::ranges::find(windows_, *key, &Window::key);
            window.attention = known != windows_.end() && known->attention;
            const auto name = json_text(yyjson_obj_get(row, "workspace"), "name");
            if (!name.empty()) {
                auto place = std::ranges::find(workspaces, name, &Workspace::name);
                if (place == workspaces.end()) {
                    place = workspaces.insert(
                        place,
                        {.key = workspaces.size(), .name = workspace_name(name), .monitor = {}});
                }
                window.workspace = place->key;
            }
            windows.push_back(std::move(window));
        }
        const bool first = !std::exchange(complete_, true);
        if (first || windows != windows_ || workspaces != workspaces_) {
            windows_ = std::move(windows);
            workspaces_ = std::move(workspaces);
            handler_.changed();
        }
        return true;
    }

    bool read_syntax(std::string_view answer) {
        const auto json = parse_json(answer);
        lua_ = json_text(yyjson_doc_get_root(json.get()), "configProvider") == "lua";
        return true;
    }

    bool move_next(std::string_view answer) {
        const auto [window, name] = std::move(moves_.front());
        moves_.erase(moves_.begin());
        const auto workspace = selector(answer, name);
        if (workspace.empty()) {
            return true;
        }
        char digits[16];
        const auto [end, error] = std::to_chars(digits, digits + sizeof(digits), window, 16);
        const auto address = "address:0x" + std::string(digits, end);
        if (lua_) {
            ask("dispatch hl.dsp.window.move({ workspace = " + quote(workspace) + ", window = \"" +
                    address + "\", follow = false })",
                &Hyprland::ignore);
        } else {
            ask("dispatch movetoworkspacesilent " + workspace + "," + address, &Hyprland::ignore);
        }
        return true;
    }

    bool ignore(std::string_view) { return true; }

    // Names have no control characters, see workspace_name().
    static std::string quote(std::string_view text) {
        std::string result = "\"";
        for (const char c : text) {
            if (c == '"' || c == '\\') {
                result += '\\';
            }
            result += c;
        }
        return result + '"';
    }

    // How a command names the workspace with this name. Empty if there is none,
    // or more than one.
    static std::string selector(std::string_view workspaces, std::string_view name) {
        const auto json = parse_json(workspaces);
        std::string result;
        std::size_t i, count;
        yyjson_val *row;
        yyjson_arr_foreach(yyjson_doc_get_root(json.get()), i, count, row) {
            if (json_text(row, "name") != name) {
                continue;
            }
            if (!result.empty()) {
                return {};
            }
            // Until 0.56 only numbered workspaces had an ID that works in
            // commands. Since 0.57 all have an address.
            auto address = json_text(row, "address");
            const auto id = json_number(row, "id").value_or(0);
            if (address.empty() && id != 0) {
                result = std::to_string(id);
                continue;
            }
            address = address.empty() ? name : address;
            const bool plain = address.starts_with("special") ||
                               address.find_first_not_of("0123456789") == std::string_view::npos;
            result = plain ? "" : "name:";
            result += address;
        }
        return result;
    }

    Loop &loop_;
    // Where to ask.
    Address address_;
    // Ends the connection later, because ask() can be called from anywhere.
    Loop::Timer failure_;
    std::unique_ptr<Channel> events_;
    // The connection for the first question.
    std::unique_ptr<Channel> asking_;
    std::deque<Question> questions_;
    std::vector<Move> moves_;
    bool complete_ = false;
    bool asked_syntax_ = false;
    bool lua_ = false;
};

} // namespace

Result<std::unique_ptr<Compositor>> connect_hyprland(Loop &loop, const Compositor::Address &address,
                                                     Compositor::Handler handler) {
    return Hyprland::connect(loop, address, std::move(handler));
}

} // namespace minnow::desktop
