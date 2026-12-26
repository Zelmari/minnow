#include "script/check.hpp"

#include "script/element.hpp"
#include "script/types.hpp"
#include "script/window.hpp"
#include "text/unicode.hpp"

#include <algorithm>
#include <memory>
#include <tuple>
#include <utility>

namespace minnow::script {
namespace {

using Clock = std::chrono::steady_clock;

// Text without fonts: every line is as wide as its letters roughly are.
class PlainLayout final : public text::Layout {
  public:
    PlainLayout(std::string_view text, const text::Style &style)
        : width_(static_cast<float>(std::min<std::size_t>(text.size(), 1000)) * style.size / 2),
          height_(style.size * 1.25F), size_(text.size()) {}
    float width() const noexcept override { return width_; }
    float height() const noexcept override { return height_; }
    float baseline() const noexcept override { return height_ * 0.8F; }
    int lines() const noexcept override { return 1; }
    bool shortened() const noexcept override { return false; }
    void draw(paint::Canvas & /*canvas*/, paint::Point /*top_left*/,
              paint::Color /*color*/) override {}
    std::size_t offset_at(paint::Point /*point*/) const override { return 0; }
    paint::Rect caret(std::size_t /*offset*/) const override { return {0, 0, 0, height_}; }
    std::vector<paint::Rect> selection(std::size_t /*begin*/, std::size_t /*end*/) const override {
        return {};
    }
    std::size_t moved(std::size_t offset, Move /*move*/) const override {
        return std::min(offset, size_);
    }

  private:
    float width_, height_;
    std::size_t size_;
};

class PlainText final : public text::Engine {
  public:
    std::unique_ptr<text::Layout> layout(std::string_view text, const text::Style &style,
                                         const text::Options & /*options*/,
                                         std::span<const text::Span> /*spans*/) override {
        return std::make_unique<PlainLayout>(text, style);
    }
    void shrink() noexcept override {}
    void fonts_changed() override {}
};

int push_sample_monitor(lua_State *state) {
    if (monitor_type) {
        push_sample_object(state, *monitor_type, 0);
        return 1;
    }
    lua_createtable(state, 0, 4);
    push(state, std::string_view("DP-1"));
    lua_setfield(state, -2, "name");
    lua_pushinteger(state, 1920);
    lua_setfield(state, -2, "width");
    lua_pushinteger(state, 1080);
    lua_setfield(state, -2, "height");
    lua_pushinteger(state, 1);
    lua_setfield(state, -2, "scale");
    return 1;
}

// Fills every window once, without a screen.
class Rehearsal final : public WindowHost {
  public:
    using Missing = Engine::Options::Missing;

    Rehearsal(Modules &modules, const std::string &folder, std::span<const SourceFile> files,
              Missing missing) {
        auto engine = Engine::create({
            .folder = folder,
            .modules = &modules,
            .elements = &context_,
            .windows = this,
            .simulate = true,
            .missing = missing,
            .problem = [this](const Problem &problem) { result.problems.push_back(problem); },
            .log = [this](Engine::Level, std::string_view text) { print(text); },
        });
        if (!engine) {
            result.problems.push_back({.message = engine.error().message});
            return;
        }
        engine_ = std::move(*engine);
        for (const auto &file : files) {
            engine_->add_text(file.text, file.name);
        }
    }
    ~Rehearsal() override {
        filled_.clear();
        engine_.reset();
        Reactor::run_effects();
    }
    Rehearsal(const Rehearsal &) = delete;
    Rehearsal &operator=(const Rehearsal &) = delete;

    void run(const std::string &file) {
        if (!engine_ || !engine_->run_file(file)) {
            return;
        }
        // Handlers may add windows, elements and more handlers. Before a reload,
        // Minnow waits for the result, but not for more than five seconds.
        const auto limit = Clock::now() + std::chrono::seconds(3);
        constexpr int max_rounds = 4;
        for (int round = 0; round < max_rounds; ++round) {
            fill_windows();
            const auto callbacks = engine_->take_rehearsals();
            for (const auto &callback : callbacks) {
                callback();
                Reactor::run_effects();
                if (Clock::now() > limit) {
                    return;
                }
            }
        }
        result.elements = static_cast<int>(context_.node_count());
        check_popups();
    }

    void added(Window &window) override { waiting_.push_back(&window); }
    void changed(Window & /*window*/) override {}
    void removed(Window &window) noexcept override {
        std::erase(waiting_, &window);
        std::erase_if(filled_, [&](const auto &entry) { return &entry->window == &window; });
    }

    Check result;

  private:
    struct Filled final : ui::Host {
        Filled(ui::Context &context, Window &described) : window(described), tree(context, *this) {
            tree.resize(1920, 1080, 1);
            tree.show();
            content = window.fill(tree.root(), push_sample_monitor);
        }
        void request_frame() override {}
        void wake_at(std::optional<ui::Time> /*time*/) override {}
        bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                    const ui::Event & /*event*/) override {
            return true;
        }
        Window &window;
        ui::Tree tree;
        std::unique_ptr<Content> content;
    };

    void fill_windows() {
        Reactor::run_effects();
        while (!waiting_.empty()) {
            auto &window = *waiting_.front();
            waiting_.erase(waiting_.begin());
            ++result.windows;
            filled_.push_back(std::make_unique<Filled>(context_, window));
            Reactor::run_effects();
        }
    }
    void check_popups() {
        const auto &known = engine_->elements()->seen_ids;
        for (auto *window : engine_->elements()->windows) {
            const auto *popup = std::get_if<api::PopupOptions>(&window->options());
            if (popup && !popup->attach_to.empty() &&
                !std::ranges::contains(known, popup->attach_to)) {
                window->complain("no element has the id '" + popup->attach_to + "'", "attach_to");
            }
        }
    }
    void print(std::string_view text) {
        constexpr std::size_t longest = 100'000;
        if (result.output.size() < longest) {
            result.output += text;
            result.output += '\n';
        }
    }

    PlainText text_;
    ui::Context context_{text_};
    std::unique_ptr<Engine> engine_;
    std::vector<Window *> waiting_;
    std::vector<std::unique_ptr<Filled>> filled_;
};

Check check(Loop &loop, const std::string &folder, const std::string &file,
            std::span<const SourceFile> files, std::span<const Type *const> extra) {
    Modules modules(loop, extra);
    const auto run = [&](Rehearsal::Missing missing) {
        Rehearsal rehearsal(modules, folder, files, missing);
        rehearsal.run(file);
        return std::move(rehearsal.result);
    };
    auto result = run(Rehearsal::Missing::nothing);
    const auto is_known = [&](const Problem &problem) {
        return std::ranges::any_of(result.problems, [&](const Problem &other) {
            return other.file == problem.file && other.line == problem.line &&
                   (other.message == problem.message || problem.message.contains(other.message));
        });
    };
    if (!result.failed()) {
        for (const auto missing : {Rehearsal::Missing::modules, Rehearsal::Missing::details}) {
            for (auto &problem : run(missing).problems) {
                if (!is_known(problem)) {
                    problem.severity = Problem::Severity::warning;
                    result.problems.push_back(std::move(problem));
                }
            }
        }
    }
    std::ranges::stable_sort(result.problems, {}, [](const Problem &problem) {
        return std::tie(problem.file, problem.line, problem.column);
    });
    const auto same = std::ranges::unique(result.problems, {}, &Problem::text);
    result.problems.erase(same.begin(), same.end());
    return result;
}

std::string quoted(std::string_view text) {
    std::string result = "\"";
    for (std::size_t at = 0; at < text.size();) {
        const auto [character, length] = text::decode(text, at);
        if (character == '"' || character == '\\') {
            result += '\\';
            result += static_cast<char>(character);
        } else if (character == '\n') {
            result += "\\n";
        } else if (character < 0x20) {
            constexpr std::string_view digits = "0123456789abcdef";
            result += "\\u00";
            result += digits[character >> 4U];
            result += digits[character & 0xFU];
        } else if (character == 0xFFFD) {
            result += "\uFFFD";
        } else {
            result += text.substr(at, length);
        }
        at += length;
    }
    return result + '"';
}

std::string counted(std::size_t count, std::string_view what) {
    return std::to_string(count) + " " + std::string(what) + (count == 1 ? "" : "s");
}

} // namespace

bool Check::failed() const noexcept {
    return std::ranges::contains(problems, Problem::Severity::error, &Problem::severity);
}

std::string Check::text() const {
    std::string result;
    for (const auto &problem : problems) {
        result += problem.text() + "\n\n";
    }
    const auto errors = std::ranges::count(problems, Problem::Severity::error, &Problem::severity);
    const auto found = static_cast<std::size_t>(errors);
    result += problems.empty() ? "No problems. "
                               : counted(found, "error") + ", " +
                                     counted(problems.size() - found, "warning") + ". ";
    return result + "Tried " + counted(static_cast<std::size_t>(windows), "window") + " with " +
           counted(static_cast<std::size_t>(elements), "element") + ".\n";
}

std::string Check::json() const {
    std::string result =
        failed() ? R"({"ok": false, "problems": [)" : R"({"ok": true, "problems": [)";
    for (const auto &problem : problems) {
        result += &problem == problems.data() ? "\n" : ",\n";
        result += R"(  {"severity": )";
        result += problem.severity == Problem::Severity::error ? R"("error")" : R"("warning")";
        result += R"(, "file": )" + quoted(problem.file);
        result += R"(, "line": )" + std::to_string(problem.line);
        result += R"(, "column": )" + std::to_string(problem.column);
        result += R"(, "message": )" + quoted(problem.message);
        result += R"(, "suggestion": )" +
                  (problem.suggestion.empty() ? "null" : quoted(problem.suggestion));
        result += R"(, "trace": [)";
        for (const auto &entry : problem.trace) {
            result += (&entry == problem.trace.data() ? "" : ", ") + quoted(entry);
        }
        result += "]}";
    }
    return result + "\n], \"output\": " + quoted(output) + "}\n";
}

Check check_file(Loop &loop, const std::string &folder, const std::string &file,
                 std::span<const Type *const> extra) {
    return check(loop, folder, file, {}, extra);
}

Check check_text(Loop &loop, const std::string &text, std::span<const SourceFile> files,
                 std::span<const Type *const> extra) {
    std::vector<SourceFile> all(files.begin(), files.end());
    all.push_back({"init.lua", text});
    return check(loop, "/dev/null", "init.lua", all, extra);
}

} // namespace minnow::script
