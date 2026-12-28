#include "gpu/module/canvas.hpp"

#include "gpu/module/macros.hpp"
#include "paint/color.hpp"
#include "paint/damage.hpp"
#include "paint/gradient.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace minnow::gpu {
namespace {

using namespace paint;

constexpr std::size_t shader_size = std::size_t{64} << 10;
// Words and signs once macros and functions are where they are used, about as many as fit
// into that size without any. Everything waits while the driver compiles them.
constexpr double most_words = 20'000;
constexpr const char *refused = "The graphics driver cannot compile Minnow's shader: ";

std::size_t bytes_of(const Surface &surface) noexcept {
    return static_cast<std::size_t>(surface.width) * static_cast<std::size_t>(surface.height) * 4;
}

float width_of(const Sides &sides) noexcept {
    return sides.x1 - sides.x0;
}
float height_of(const Sides &sides) noexcept {
    return sides.y1 - sides.y0;
}

// "0:3(5): error: no x" becomes "wave.glsl:3: no x". Drivers that write something
// else are quoted as they are.
std::string explain(const std::string &problem, std::string_view source, std::string_view name) {
    std::string result;
    const auto add = [&](const std::string &place, std::string_view text) {
        result += (result.empty() ? "" : "\n") + std::string(name) + place + ": ";
        result += text;
    };
    // Up to its last word.
    const std::string_view used = source.substr(0, source.find_last_not_of(" \t\r\n") + 1);
    const auto last_row = static_cast<unsigned>(1 + std::ranges::count(used, '\n'));
    const bool counts_itself = source.contains("#line");
    std::size_t begin = 0;
    while (begin < problem.size()) {
        const std::size_t end = std::min(problem.find('\n', begin), problem.size());
        std::string_view line(problem.data() + begin, end - begin);
        begin = end + 1;
        if (line.empty() || line.front() == '\0') {
            continue;
        }
        unsigned file = 0, row = 0, column = 0;
        int length = 0;
        const std::string text(line);
        // NOLINTNEXTLINE(cert-err34-c): only needs to recognize small numbers.
        if (std::sscanf(text.c_str(), "%4u:%6u(%6u): %n", &file, &row, &column, &length) != 3 ||
            length <= 0) {
            add("", text);
            continue;
        }
        line.remove_prefix(static_cast<std::size_t>(length));
        if (line.starts_with("warning: ")) {
            continue;
        }
        if (line.starts_with("error: ")) {
            line.remove_prefix(7);
        }
        if (file != user_main_file) {
            // What is not closed is only noticed after the end.
            add(":" + std::to_string(counts_itself ? row : std::min(row, last_row)), line);
            continue;
        }
        // Whatever follows is about the same.
        if (result.empty()) {
            if (line.starts_with("syntax error")) {
                add(":" + std::to_string(last_row),
                    "something is missing at the end, such as a bracket");
            } else {
                add("", "a shader needs the function vec4 color(vec2 position), and no main()");
            }
        }
        break;
    }
    return result.empty() ? std::string(name) + ": the graphics driver refused it" : result;
}

} // namespace

Result<void> GlCanvas::prepare() {
    std::string problem;
    main_ = make_program({fragment_start, common_shader, main_shader}, problem);
    if (!main_) {
        return failure(refused + problem);
    }
    const auto find = [](GLuint program) {
        return Places{glGetUniformLocation(program, "minnow_place"),
                      glGetUniformLocation(program, "kind"),
                      glGetUniformLocation(program, "values")};
    };
    main_places_ = find(main_.get());
    glUseProgram(main_.get());
    glUniform1i(glGetUniformLocation(main_.get(), "mask"), 0);
    glUniform1i(glGetUniformLocation(main_.get(), "picture"), 1);
    glDisable(GL_DITHER);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnableVertexAttribArray(0);
    return {};
}

Result<void> GlCanvas::compile(GlShader &shader, std::string_view source, std::string_view name) {
    if (source.size() > shader_size) {
        return failure(std::string(name) + " is too large for a shader");
    }
    if (source.find("#version") != std::string_view::npos) {
        return failure(std::string(name) + ": leave out the #version line");
    }
    if (expanded_size(source) > most_words) {
        return failure(
            std::string(name) +
            " is too large for a shader once macros and functions are where they are used");
    }
    const std::string text(source);
    std::string problem;
    shader.program_ = make_program(
        {fragment_start, user_start, common_shader, user_names, text.c_str(), user_main}, problem);
    if (!shader.program_) {
        return failure(explain(problem, source, name));
    }
    const GLuint program = shader.program_.get();
    shader.place_ = glGetUniformLocation(program, "minnow_place");
    shader.kind_ = glGetUniformLocation(program, "minnow_kind");
    shader.values_ = glGetUniformLocation(program, "minnow_values");
    shader.size_ = glGetUniformLocation(program, "size");
    GLint count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &count);
    if (count > 0) {
        return failure(std::string(name) + ": inputs cannot be in a block");
    }
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    for (int i = 0; i < count; i++) {
        char text_of_name[256] = {};
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(program, static_cast<GLuint>(i), sizeof text_of_name, nullptr, &size,
                           &type, text_of_name);
        const std::string_view found = text_of_name;
        if (found == "size" || found == "minnow_place" || found == "minnow_kind" ||
            found == "minnow_values[0]") {
            continue;
        }
        if ((type != GL_FLOAT && type != GL_FLOAT_VEC4) || size != 1) {
            return failure(std::string(name) + ": the input " + std::string(found) +
                           " must be a float for a number or a vec4 for a color");
        }
        shader.declared_.push_back({std::string(found), type == GL_FLOAT_VEC4});
        shader.places_.push_back(glGetUniformLocation(program, text_of_name));
    }
    return {};
}

Result<void> GlCanvas::begin(Picture &target, std::span<const Area> damage) {
    auto &picture = static_cast<GlPicture &>(target);
    target_ = &picture;
    pixels_ = {};
    state_ = {.framebuffer = picture.framebuffer()};
    return start(picture.width(), picture.height(), damage);
}

Result<void> GlCanvas::begin(const Pixels &target, std::span<const Area> damage) {
    if (target.data == nullptr || target.width <= 0 || target.height <= 0 ||
        target.stride < target.width) {
        return failure("There is nothing to draw into");
    }
    if (copy_.width != target.width || copy_.height != target.height) {
        copy_ = {};
        copy_ = make_surface(target.width, target.height);
    }
    target_ = nullptr;
    pixels_ = target;
    state_ = {.framebuffer = copy_.framebuffer.get()};
    return start(target.width, target.height, damage);
}

Result<void> GlCanvas::start(int width, int height, std::span<const Area> damage) {
    states_.clear();
    clips_.clear();
    corners_.clear();
    layers_open_ = layers_used_ = 0;
    // Whatever went wrong before has nothing to do with this frame.
    first_error();
    error_ = GL_NO_ERROR;
    problem_.clear();
    set_damage(damage_, damage, width, height);
    state_.width = width;
    state_.height = height;
    state_.bounds = state_.area = {0, 0, width, height};
    bind_target();
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        copy_ = {};
        cancel();
        return failure("There is not enough graphics memory for a window");
    }
    return {};
}

Result<void> GlCanvas::end() {
    while (!states_.empty()) {
        pop();
    }
    if (target_ != nullptr) {
        target_->finish();
    } else if (pixels_.data != nullptr) {
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, pixels_.stride);
        for (const Area &area : damage_) {
            std::uint32_t *to = pixels_.data + std::ptrdiff_t{area.y} * pixels_.stride + area.x;
            glReadPixels(area.x, area.y, area.width, area.height, GL_RGBA, GL_UNSIGNED_BYTE, to);
            for (int y = 0; y < area.height; y++, to += pixels_.stride) {
                // Red and blue are the other way round.
                std::transform(to, to + area.width, to, [](std::uint32_t pixel) {
                    return (pixel & 0xff00ff00) | (pixel & 0xff) << 16 | (pixel >> 16 & 0xff);
                });
            }
        }
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    }
    cancel();
    if (layers_.size() > layers_used_) {
        layers_.resize(layers_used_);
    }
    textures_.end_frame();

    note_errors();
    const GLenum problem = std::exchange(error_, GL_NO_ERROR);
    if (still_there != nullptr && !still_there(device)) {
        return failure("The graphics driver has reset the GPU");
    }
    if (!problem_.empty()) {
        return failure(std::exchange(problem_, {}));
    }
    if (problem == GL_OUT_OF_MEMORY) {
        return failure("There is not enough graphics memory");
    }
    if (problem != GL_NO_ERROR) {
        return failure("The graphics driver reported error " + std::to_string(problem));
    }
    return {};
}

void GlCanvas::cancel() noexcept {
    target_ = nullptr;
    pixels_ = {};
    state_ = {};
    states_.clear();
    damage_.clear();
}

void GlCanvas::note_errors() noexcept {
    if (const GLenum found = first_error(); error_ == GL_NO_ERROR) {
        error_ = found;
    }
}

void GlCanvas::copy(const Picture &from, std::span<const Area> areas) {
    const auto &picture = static_cast<const GlPicture &>(from);
    if (is_empty(state_.bounds)) {
        return;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, picture.framebuffer());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, state_.framebuffer);
    for (const Area &area : areas) {
        const int right = area.x + area.width, bottom = area.y + area.height;
        glBlitFramebuffer(area.x, area.y, right, bottom, area.x, area.y, right, bottom,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    bind_target();
}

void GlCanvas::bind_target() const {
    glBindFramebuffer(GL_FRAMEBUFFER, state_.framebuffer);
    glViewport(0, 0, state_.width, state_.height);
}

void GlCanvas::push_clip(const Rect &rect, const Corners &corners) {
    states_.push_back(state_);
    const Sides sides = sides_of(rect);
    state_.group = false;
    state_.bounds = intersection(state_.bounds, sides.pixels());
    if (is_empty(state_.bounds)) {
        return;
    }
    const RoundedBox box(sides, radii_of(sides, corners));
    // Whole pixels without corners are taken care of by the bounds.
    if (box.covers(state_.bounds)) {
        return;
    }
    if (state_.clips - state_.first_clip == most_clips) {
        // The shader has no room for more. The earlier ones wait for the finished group.
        begin_group(255);
        if (is_empty(state_.bounds)) {
            return;
        }
    }
    clips_.push_back(box);
    state_.clips = clips_.size();
}

void GlCanvas::push_opacity(const Rect &bounds, float opacity) {
    states_.push_back(state_);
    state_.group = false;
    state_.bounds = intersection(state_.bounds, sides_of(bounds).pixels());
    const int level = to_level(opacity);
    if (level == 0) {
        state_.bounds = {};
    }
    if (level < 255 && !is_empty(state_.bounds)) {
        begin_group(level);
    }
}

void GlCanvas::begin_group(int level) {
    // Only as large as what will be seen of it.
    state_.bounds = visible();
    if (is_empty(state_.bounds)) {
        return;
    }
    if (layers_open_ == layers_.size()) {
        layers_.emplace_back();
    }
    const int width = state_.bounds.width, height = state_.bounds.height;
    Surface &layer = layers_[layers_open_];
    if (layer.width < width || layer.height < height ||
        layer.width / 4 * (layer.height / 4) > width * height) {
        layer = {};
        layer = make_surface(width, height);
    }
    layers_open_++;
    layers_used_ = std::max(layers_used_, layers_open_);
    state_.group = true;
    state_.level = level;
    state_.framebuffer = layer.framebuffer.get();
    state_.width = layer.width;
    state_.height = layer.height;
    state_.area = state_.bounds;
    state_.first_clip = state_.clips;
    bind_target();
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
}

Area GlCanvas::visible() const {
    int left = state_.bounds.x + state_.bounds.width, top = state_.bounds.y + state_.bounds.height;
    int right = 0, bottom = 0;
    each_part(state_.bounds, [&](const Area &part) {
        left = std::min(left, part.x);
        top = std::min(top, part.y);
        right = std::max(right, part.x + part.width);
        bottom = std::max(bottom, part.y + part.height);
    });
    return {left, top, std::max(0, right - left), std::max(0, bottom - top)};
}

void GlCanvas::pop() {
    if (states_.empty()) {
        return;
    }
    const State done = state_;
    state_ = states_.back();
    states_.pop_back();
    if (done.group) {
        bind_target();
        const auto x = static_cast<float>(done.area.x), y = static_cast<float>(done.area.y);
        set(value::from, x, y, 1, 1);
        set(value::item, 0, 0);
        set(value::level, static_cast<float>(done.level) / 255);
        add_parts(done.bounds);
        draw({.source = Source::pixels, .picture = layers_[layers_open_ - 1].texture.get()});
        layers_open_--;
    }
    clips_.resize(state_.clips);
}

template <class Use> void GlCanvas::each_part(const Area &area, const Use &use) const {
    const Area visible = intersection(area, state_.bounds);
    if (is_empty(visible)) {
        return;
    }
    for (const Area &damaged : damage_) {
        const Area part = intersection(visible, damaged);
        if (!is_empty(part)) {
            use(part);
        }
    }
}

void GlCanvas::add_rectangle(const Area &area, float u, float v) {
    const auto x0 = static_cast<float>(area.x), y0 = static_cast<float>(area.y);
    const auto width = static_cast<float>(area.width), height = static_cast<float>(area.height);
    const Corner a{x0, y0, u, v}, b{x0 + width, y0, u + width, v};
    const Corner c{x0, y0 + height, u, v + height},
        d{x0 + width, y0 + height, u + width, v + height};
    corners_.insert(corners_.end(), {a, b, c, c, b, d});
}

void GlCanvas::add_parts(const Area &area, float u, float v) {
    each_part(area, [&](const Area &part) {
        add_rectangle(part, u + static_cast<float>(part.x - area.x),
                      v + static_cast<float>(part.y - area.y));
    });
}

// Sends the clips that matter somewhere in this area.
int GlCanvas::send_clips(const Area &area) {
    int count = 0;
    for (std::size_t i = state_.first_clip; i < state_.clips; i++) {
        if (!clips_[i].covers(area)) {
            set_box(value::clips + 3 * count, clips_[i]);
            count++;
        }
    }
    return count;
}

void GlCanvas::draw_corners() {
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, corners_.data());
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(corners_.size()));
    corners_.clear();
}

void GlCanvas::draw(const Drawing &drawing) {
    if (!corners_.empty()) {
        const auto [left, right] = std::ranges::minmax(corners_, {}, &Corner::x);
        const auto [top, bottom] = std::ranges::minmax(corners_, {}, &Corner::y);
        const Area around{static_cast<int>(left.x), static_cast<int>(top.y),
                          static_cast<int>(right.x - left.x), static_cast<int>(bottom.y - top.y)};
        const int clips = send_clips(around);
        glUseProgram(main_.get());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, drawing.mask);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, drawing.picture);
        glUniform4f(main_places_.place, static_cast<float>(state_.area.x),
                    static_cast<float>(state_.area.y), 2 / static_cast<float>(state_.width),
                    2 / static_cast<float>(state_.height));
        glUniform4i(main_places_.kind, static_cast<int>(drawing.shape),
                    static_cast<int>(drawing.source), clips, drawing.tinted ? 1 : 0);
        glUniform4fv(main_places_.values, values_used_, values_[0]);
        draw_corners();
    }
    values_used_ = 0;
}

void GlCanvas::replace(const Drawing &drawing) {
    if (state_.clips == state_.first_clip && drawing.shape == Shape::everything) {
        glDisable(GL_BLEND);
        draw(drawing);
        glEnable(GL_BLEND);
        return;
    }
    // First make room, then add.
    const std::vector<Corner> corners = corners_;
    const int used = values_used_;
    float color[4];
    std::copy_n(values_[value::color], 4, color);
    set_color(0xff000000);
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
    draw({.shape = drawing.shape});
    corners_ = corners;
    std::copy_n(color, 4, values_[value::color]);
    values_used_ = used;
    glBlendFunc(GL_ONE, GL_ONE);
    draw(drawing);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

void GlCanvas::set(int place, float a, float b, float c, float d) noexcept {
    float *to = values_[place];
    to[0] = a;
    to[1] = b;
    to[2] = c;
    to[3] = d;
    values_used_ = std::max(values_used_, place + 1);
}

void GlCanvas::set_box(int place, const RoundedBox &box) noexcept {
    set(place, box.sides.x0, box.sides.y0, box.sides.x1, box.sides.y1);
    const float *x = box.radii.x, *y = box.radii.y;
    set(place + 1, x[0], x[1], x[2], x[3]);
    set(place + 2, y[0], y[1], y[2], y[3]);
}

void GlCanvas::set_color(std::uint32_t premultiplied) noexcept {
    const auto part = [&](int shift) {
        return static_cast<float>(premultiplied >> shift & 255) / 255;
    };
    set(value::color, part(16), part(8), part(0), part(24));
}

void GlCanvas::clear(const Area &area, Color color) {
    add_parts(area);
    set_color(premultiplied(color));
    set(value::level, 1);
    replace({});
}

bool GlCanvas::set_fill(const Fill &fill, const Sides &sides, Drawing &drawing) {
    if (sides.empty() || fill.kind == Fill::Kind::none) {
        return false;
    }
    set(value::level, 1);
    if (fill.kind == Fill::Kind::solid || fill.stops.size() == 1) {
        const Color color = fill.kind == Fill::Kind::solid ? fill.color : fill.stops[0].color;
        set_color(premultiplied(color));
        return color.alpha > 0;
    }
    if (fill.stops.empty()) {
        return false;
    }
    const Gradient gradient = gradient_of(fill, sides, parts_);
    // Nobody can see what is lost if there are too many.
    const int leap = (gradient.count + most_parts - 1) / most_parts;
    int count = 0;
    for (int i = 0; i < gradient.count; i += leap, count++) {
        const GradientPart &part = gradient.parts[i];
        const GradientPart &last = gradient.parts[std::min(i + leap, gradient.count) - 1];
        const int place = value::parts + 3 * count;
        constexpr float endless = 1e30F;
        const float begin = std::max(part.begin, -endless), end = std::min(last.end, endless);
        const float scale = leap == 1 ? part.scale : 1 / (end - begin);
        set(place, begin, end, scale);
        set(place + 1, part.from[0] / 255, part.from[1] / 255, part.from[2] / 255,
            part.from[3] / 255);
        set(place + 2, last.to[0] / 255, last.to[1] / 255, last.to[2] / 255, last.to[3] / 255);
    }
    drawing.source = gradient.kind == Gradient::Kind::linear   ? Source::linear
                     : gradient.kind == Gradient::Kind::radial ? Source::radial
                                                               : Source::conic;
    set(value::from, gradient.x, gradient.y, gradient.scale_x, gradient.scale_y);
    set(value::item, gradient.start, static_cast<float>(count));
    return true;
}

void GlCanvas::box(const Rect &rect, const Corners &corners, const Fill &fill) {
    const Sides sides = sides_of(rect);
    Drawing drawing{.shape = Shape::box};
    if (set_fill(fill, sides, drawing)) {
        const RoundedBox box(sides, radii_of(sides, corners));
        set_box(value::box, box);
        add_parts(sides.pixels());
        draw(drawing);
    }
}

void GlCanvas::border(const Rect &rect, const Corners &corners, const Border &border) {
    const Sides sides = sides_of(rect);
    const Edges &width = border.width;
    if (sides.empty() || border.color.alpha == 0 ||
        !(width.top > 0 || width.right > 0 || width.bottom > 0 || width.left > 0)) {
        return;
    }
    const RoundedBox outer(sides, radii_of(sides, corners));
    set_box(value::box, outer);
    set_box(value::other, inside_of(outer, width));
    set_color(premultiplied(border.color));
    set(value::level, 1);
    add_parts(sides.pixels());
    draw({.shape = Shape::border});
}

void GlCanvas::shadow(const Rect &rect, const Corners &corners, const Shadow &shadow) {
    const Sides sides = sides_of(rect);
    if (sides.empty() || shadow.color.alpha == 0) {
        return;
    }
    const RoundedBox box(sides, radii_of(sides, corners));
    const RoundedBox caster = caster_of(box, shadow);
    const float deviation = deviation_of(shadow);
    set_box(value::box, box);
    set_box(value::other, caster);
    set_color(premultiplied(shadow.color));
    set(value::level, 1, deviation);
    add_parts(shadow_area(box, caster, deviation, shadow.inside));
    draw({.shape = shadow.inside ? Shape::inner_shadow : Shape::outer_shadow});
}

void GlCanvas::glyphs(std::span<const PlacedGlyph> glyphs, Color color) {
    if (color.alpha == 0) {
        return;
    }
    textures_.next_drawing();
    GLuint texture = 0;
    const auto draw_collected = [&] {
        set(value::level, 1);
        set_color(premultiplied(color));
        draw({.shape = Shape::mask, .mask = texture});
    };
    for (const auto &[image, x, y] : glyphs) {
        constexpr int far = 1 << 20;
        if (image == nullptr || image->data == nullptr || image->width <= 0 || image->height <= 0 ||
            image->width > far || image->height > far || x < -far || x > far || y < -far ||
            y > far) {
            continue;
        }
        const Area area{x, y, image->width, image->height};
        bool visible = false;
        each_part(area, [&](const Area &) { visible = true; });
        if (!visible) {
            continue;
        }
        const Textures::Item item = textures_.glyph(*image);
        const auto u = static_cast<float>(item.x), v = static_cast<float>(item.y);
        if (image->colored) {
            draw_collected();
            set(value::from, static_cast<float>(x), static_cast<float>(y), 1, 1);
            set(value::item, u, v);
            set(value::level, static_cast<float>(color.alpha) / 255);
            add_parts(area);
            draw({.source = Source::pixels, .picture = item.texture});
            continue;
        }
        if (item.texture != texture) {
            draw_collected();
            texture = item.texture;
        }
        add_parts(area, u, v);
    }
    draw_collected();
}

void GlCanvas::draw_picture(GLuint texture, int x, int y, int width, int height, const Rect &rect,
                            const Corners &corners, float opacity, const Color *tint) {
    const Sides sides = sides_of(rect);
    const auto level = static_cast<unsigned>(to_level(opacity));
    set_box(value::box, RoundedBox(sides, radii_of(sides, corners)));
    set(value::from, sides.x0, sides.y0, static_cast<float>(width) / width_of(sides),
        static_cast<float>(height) / height_of(sides));
    set(value::item, static_cast<float>(x), static_cast<float>(y), static_cast<float>(width),
        static_cast<float>(height));
    set(value::level, tint != nullptr ? 1 : static_cast<float>(level) / 255);
    if (tint != nullptr) {
        set_color(premultiplied(*tint, level));
    }
    const bool same_size = sides.x0 == std::floor(sides.x0) && sides.y0 == std::floor(sides.y0) &&
                           width_of(sides) == static_cast<float>(width) &&
                           height_of(sides) == static_cast<float>(height);
    add_parts(sides.pixels());
    draw({.shape = Shape::box,
          .source = same_size ? Source::pixels : Source::scaled,
          .tinted = tint != nullptr,
          .picture = texture});
}

void GlCanvas::image(const Image &image, const Rect &rect, const Corners &corners, float opacity,
                     const Color *tint) {
    GLint largest = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &largest);
    if (to_level(opacity) == 0 || image.pixels == nullptr || image.width <= 0 ||
        image.height <= 0 || image.stride < image.width || image.width > largest ||
        image.height > largest) {
        return;
    }
    bool visible = false;
    each_part(sides_of(rect).pixels(), [&](const Area &) { visible = true; });
    if (visible) {
        textures_.next_drawing();
        const Textures::Item item = textures_.image(image);
        draw_picture(item.texture, item.x, item.y, image.width, image.height, rect, corners,
                     opacity, tint);
    }
}

void GlCanvas::picture(const Picture &picture, const Rect &rect, const Corners &corners,
                       float opacity) {
    if (to_level(opacity) > 0 && !sides_of(rect).empty()) {
        draw_picture(static_cast<const GlPicture &>(picture).texture(), 0, 0, picture.width(),
                     picture.height(), rect, corners, opacity, nullptr);
    }
}

void GlCanvas::draw_curve(Curve &curve, Drawing drawing) {
    drawing.shape = Shape::mask;
    const auto values = values_used_;
    each_part(curve.pixels(), [&](const Area &part) {
        const std::ptrdiff_t stride = part.width + spare;
        mask_.assign(static_cast<std::size_t>(stride * part.height), 0);
        curve.draw(best_kernels(), {mask_.data(), stride, part});
        glActiveTexture(GL_TEXTURE0);
        const Texture mask = make_texture();
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(stride));
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, part.width, part.height, 0, GL_RED, GL_UNSIGNED_BYTE,
                     mask_.data());
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        add_rectangle(part, 0, 0);
        drawing.mask = mask.get();
        values_used_ = values;
        draw(drawing);
    });
    values_used_ = 0;
}

void GlCanvas::line(std::span<const Point> points, float width, Color color) {
    if (color.alpha > 0) {
        Line line(points, width);
        set_color(premultiplied(color));
        set(value::level, 1);
        draw_curve(line, {});
    }
}

void GlCanvas::area_below(std::span<const Point> points, float base, const Fill &fill) {
    Graph graph(points, base, sums_);
    Drawing drawing;
    if (set_fill(fill, graph.sides(), drawing)) {
        draw_curve(graph, drawing);
    }
}

void GlCanvas::arc(Point center, float radius, float width, float from, float sweep,
                   bool round_ends, Color color) {
    if (color.alpha > 0) {
        Arc arc(center, radius, width, from, sweep, round_ends);
        set_color(premultiplied(color));
        set(value::level, 1);
        draw_curve(arc, {});
    }
}

void GlCanvas::shader(const Rect &rect, const Corners &corners, const Shader &shader,
                      std::span<const Input> inputs, float opacity) {
    const auto &with = static_cast<const GlShader &>(shader);
    const Sides sides = sides_of(rect);
    add_parts(sides.pixels());
    if (corners_.empty()) {
        return;
    }
    set_box(value::box, RoundedBox(sides, radii_of(sides, corners)));
    set(value::level, static_cast<float>(to_level(opacity)) / 255);
    const int clips = send_clips(state_.bounds);
    glUseProgram(with.program_.get());
    glUniform4f(with.place_, static_cast<float>(state_.area.x), static_cast<float>(state_.area.y),
                2 / static_cast<float>(state_.width), 2 / static_cast<float>(state_.height));
    glUniform4i(with.kind_, 0, 0, clips, 0);
    glUniform4fv(with.values_, values_used_, values_[0]);
    glUniform2f(with.size_, width_of(sides), height_of(sides));
    for (std::size_t i = 0; i < with.declared_.size(); i++) {
        const auto &declared = with.declared_[i];
        const auto given = std::ranges::find(inputs, declared.name, &Input::name);
        const GLint place = with.places_[i];
        if (declared.color) {
            const auto *color = given != inputs.end() ? std::get_if<Color>(&given->value) : nullptr;
            const Color now = color != nullptr ? *color : Color{0, 0, 0, 0};
            glUniform4f(place, static_cast<float>(now.red) / 255,
                        static_cast<float>(now.green) / 255, static_cast<float>(now.blue) / 255,
                        static_cast<float>(now.alpha) / 255);
        } else {
            const auto *number =
                given != inputs.end() ? std::get_if<float>(&given->value) : nullptr;
            glUniform1f(place, number != nullptr && std::isfinite(*number) ? *number : 0);
        }
    }
    draw_corners();
    values_used_ = 0;
}

void GlCanvas::blur(const Rect &rect, const Corners &corners, float deviation) {
    const Sides sides = sides_of(rect);
    deviation = tame(deviation, 0, most_blur);
    const Area visible = intersection(sides.pixels(), state_.bounds);
    if (deviation < 0.1F || is_empty(visible)) {
        return;
    }
    if (!blur_) {
        std::string problem;
        blur_ = make_program({fragment_start, blur_shader}, problem);
        if (!blur_) {
            problem_ = refused + problem;
            return;
        }
        blur_places_ = {glGetUniformLocation(blur_.get(), "minnow_place"), -1,
                        glGetUniformLocation(blur_.get(), "values")};
        glUseProgram(blur_.get());
        glUniform1i(glGetUniformLocation(blur_.get(), "picture"), 1);
    }
    // What matters for the pixels that are visible. Blurring a smaller copy looks
    // the same and is much faster.
    int halvings = 0;
    while (deviation / static_cast<float>(2 << halvings) >= 2) {
        halvings++;
    }
    const int cell = 1 << halvings, reach = round_up(3 * deviation) + 1 + cell;
    const auto down = [&](int value) {
        return static_cast<int>(std::floor(static_cast<float>(value) / static_cast<float>(cell))) *
               cell;
    };
    // Whole cells of the window, or the picture would shake when something moves. All
    // of this is within blur_reach().
    const int left = down(visible.x - reach), top = down(visible.y - reach);
    const Area from =
        intersection({left, top, down(visible.x + visible.width + reach) + cell - left,
                      down(visible.y + visible.height + reach) + cell - top},
                     state_.area);
    glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE1);
    Surface now = make_surface(from.width, from.height, GL_LINEAR);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, state_.framebuffer);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, from.x - state_.area.x, from.y - state_.area.y,
                        from.width, from.height);
    glUseProgram(blur_.get());
    // Draws into a new picture. One of its pixels is `scale` pixels of the last one.
    const auto step = [&](int width, int height, float scale, float x, float y, float with) {
        Surface next = make_surface(width, height, GL_LINEAR);
        glViewport(0, 0, width, height);
        glBindTexture(GL_TEXTURE_2D, now.texture.get());
        const float values[2][4] = {
            {x / static_cast<float>(now.width), y / static_cast<float>(now.height), 0, 0},
            {with, 0, 0, 0}};
        glUniform4fv(blur_places_.values, 2, values[0]);
        const auto w = static_cast<float>(width), h = static_cast<float>(height);
        glUniform4f(blur_places_.place, 0, 0, 2 / w, 2 / h);
        add_rectangle({0, 0, width, height}, 0, 0);
        for (Corner &corner : corners_) {
            corner.u *= scale / static_cast<float>(now.width);
            corner.v *= scale / static_cast<float>(now.height);
        }
        draw_corners();
        now = std::move(next);
    };
    for (int i = 0; i < halvings; i++) {
        step((now.width + 1) / 2, (now.height + 1) / 2, 2, 0, 0, 0);
    }
    // Making it smaller and larger again blurs a little as well.
    const auto size = static_cast<float>(cell);
    const float extra = halvings == 0 ? 0 : (size * size - 1) / 12 + size * size / 6;
    const float rest = std::sqrt(std::max(deviation * deviation - extra, 0.01F)) / size;
    step(now.width, now.height, 1, 1, 0, rest);
    step(now.width, now.height, 1, 0, 1, rest);
    glEnable(GL_BLEND);

    bind_target();
    set_box(value::box, RoundedBox(sides, radii_of(sides, corners)));
    set(value::level, 1);
    set(value::from, static_cast<float>(from.x), static_cast<float>(from.y),
        1 / (static_cast<float>(now.width) * size), 1 / (static_cast<float>(now.height) * size));
    add_parts(visible);
    replace({.shape = Shape::box, .source = Source::smooth_scaled, .picture = now.texture.get()});
}

std::size_t GlCanvas::memory() const noexcept {
    std::size_t total = textures_.memory() + bytes_of(copy_);
    for (const Surface &layer : layers_) {
        total += bytes_of(layer);
    }
    return total;
}

void GlCanvas::trim() noexcept {
    cancel();
    textures_.clear();
    layers_.clear();
    copy_ = {};
    corners_ = {};
    mask_ = {};
    sums_ = {};
}

void GlCanvas::shut_down() noexcept {
    trim();
    main_ = {};
    blur_ = {};
}

} // namespace minnow::gpu
