#include "shell/graphics.hpp"

#include <algorithm>
#include <utility>

namespace minnow::shell {

Graphics::Graphics(wayland::Connection &connection, gpu::Gpu::Options options,
                   std::function<void()> given_up)
    : gpu_(connection.loop(), std::move(options)), sharing_(connection, gpu_),
      tell_(connection.loop(), std::move(given_up)),
      given_up_(sharing_.on_given_up.listen([this](const Error &problem) {
          problem_ = problem.message;
          tell_.start({});
      })) {}

void Graphics::start_over() {
    problem_.clear();
    sharing_.start_over();
}

void Graphics::use(const gpu::Settings &settings) {
    if (settings_ != settings) {
        settings_ = settings;
        gpu_.use(settings);
        sharing_.rest_after = gpu::to_duration(settings.rest_after);
    }
}

std::shared_ptr<Graphics::Live> Graphics::live(std::string_view window, gpu::Reason reason) {
    std::erase_if(lives_, [](const auto &live) { return live.expired(); });
    // One that is over stays so for those who have it, but a new element tries again.
    for (const auto &weak : lives_) {
        if (auto live = weak.lock(); live->window == window && !live->live.over()) {
            return live;
        }
    }
    auto live = std::make_shared<Live>(sharing_, std::string(window), std::move(reason));
    lives_.push_back(live);
    return live;
}

WindowEffects::WindowEffects(Graphics &graphics, ui::Context &context, wayland::Window &window,
                             gpu::Reason reason, Complain complain)
    : graphics_(graphics), context_(context), window_(window), complain_(std::move(complain)) {
    auto buffers = std::make_unique<gpu::WindowBuffers>(graphics.sharing(), std::move(reason));
    buffers_ = buffers.get();
    window_.set_buffers(std::move(buffers));
}

WindowEffects::~WindowEffects() {
    window_.set_buffers(nullptr);
}

bool WindowEffects::paint(ui::Tree &tree, std::span<const paint::Area> areas) {
    canvas_ = buffers_->canvas();
    if (canvas_ == nullptr) {
        return false;
    }
    tree.paint(*canvas_, areas, this);
    canvas_ = nullptr;
    return true;
}

void WindowEffects::tidy() {
    std::erase_if(previews_, [this](const Preview &preview) {
        const auto *node = context_.find(preview.element);
        return node == nullptr || !node->shown() ||
               node->get(ui::Prop::source).text() != std::string(gpu::live_prefix) + preview.window;
    });
}

ui::Effects::Drawn WindowEffects::shader(ui::Node &node, const paint::Rect &rect,
                                         const paint::Corners &corners, const Shader &shader) {
    // Messages have the place of the element, and then the line in the shader.
    const auto compiled = buffers_->shader(shader.code, "shader");
    if (!compiled) {
        graphics_.gpu().check();
        if (graphics_.gpu().lost()) {
            return Drawn::still; // everything is drawn again soon
        }
        complain_(node.get(ui::Prop::place).text(), compiled.error().message);
        return Drawn::broken;
    }
    std::vector<gpu::Input> inputs;
    for (const auto &input : shader.inputs) {
        inputs.push_back({.name = input.called(), .value = input.number});
        if (input.is_color != 0) {
            inputs.back().value = input.color;
        }
    }
    const auto add = [&](std::string_view name, float value) {
        const bool used = std::ranges::contains((*compiled)->inputs(),
                                                gpu::Shader::Declared{std::string(name), false}) &&
                          !std::ranges::contains(inputs, name, &gpu::Input::name);
        if (used) {
            inputs.push_back({.name = name, .value = value});
        }
        return used;
    };
    add("scale", static_cast<float>(window_.scale()));
    const bool moves = add("time", shader.time);
    canvas_->shader(rect, corners, **compiled, inputs, shader.opacity);
    return moves ? Drawn::moving : Drawn::still;
}

void WindowEffects::blur(const paint::Rect &rect, const paint::Corners &corners, float deviation) {
    canvas_->blur(rect, corners, deviation);
}

ui::Effects::Live WindowEffects::live(ui::Node &node, std::string_view window) {
    const auto element = node.handle();
    auto preview = std::ranges::find(previews_, element, &Preview::element);
    if (preview == previews_.end()) {
        preview = previews_.insert(preview, {.element = element});
    }
    if (preview->live == nullptr || preview->window != window) {
        preview->window = window;
        preview->live =
            graphics_.live(window, gpu::Reason{gpu::Feature::live_window,
                                               std::string(node.get(ui::Prop::place).text())});
        preview->changed = preview->live->changed.listen(
            [&context = context_, element] { context.live_changed(element); });
    }
    auto &live = preview->live->live;
    const auto *picture = live.picture();
    if (picture == nullptr) {
        return {.over = live.over()};
    }
    return {.width = picture->width(), .height = picture->height(), .picture = picture};
}

void WindowEffects::live(const Live &live, const paint::Rect &rect, const paint::Corners &corners,
                         float opacity) {
    canvas_->picture(*static_cast<const gpu::Picture *>(live.picture), rect, corners, opacity);
}

} // namespace minnow::shell
