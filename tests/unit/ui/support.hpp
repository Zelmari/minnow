#pragma once

#include "text/unicode.hpp"
#include "ui/tree.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A pretend window for the tests: text where every letter is half as wide as
// the font size, a canvas that keeps pixels, and a host that notes everything.
namespace minnow::ui::test {

using namespace std::chrono_literals;

// Every character is size / 2 wide and every line size * 5 / 4 high. Hebrew
// letters make the whole text run from right to left. Of the style of a span, only the
// colors and lines are drawn.
class FakeLayout final : public text::Layout {
  public:
    FakeLayout(std::string_view text, const text::Style &style, const text::Options &options,
               std::span<const text::Span> spans = {})
        : advance_(style.size / 2), line_(style.size * 1.25F), ascent_(style.size),
          spans_(spans.begin(), spans.end()) {
        std::vector<Letter> letters;
        for (std::size_t at = 0; at < text.size();) {
            const text::Decoded decoded = text::decode(text, at);
            const auto span = std::ranges::find_if(
                spans, [at](const text::Span &one) { return one.begin <= at && at < one.end; });
            letters.push_back({at, decoded.character,
                               span != spans.end() ? static_cast<int>(span - spans.begin()) : -1});
            at += decoded.length;
        }
        size_ = text.size();
        reversed_ =
            !letters.empty() && letters[0].character >= 0x590 && letters[0].character < 0x700;
        const std::size_t room =
            options.max_width > 0
                ? std::max(static_cast<std::size_t>(options.max_width / advance_ + 0.01F),
                           std::size_t{1})
                : SIZE_MAX;
        std::vector<Letter> line;
        const auto finish = [&] { lines_.push_back(std::exchange(line, {})); };
        for (std::size_t i = 0; i < letters.size(); ++i) {
            if (letters[i].character == '\n') {
                finish();
                continue;
            }
            if (options.wrap != text::Wrap::none && line.size() >= room) {
                std::size_t cut = line.size();
                while (cut != 0 && line[cut - 1].character != ' ') {
                    --cut;
                }
                std::vector<Letter> rest;
                if (options.wrap == text::Wrap::word && cut != 0) {
                    rest.assign(line.begin() + static_cast<std::ptrdiff_t>(cut), line.end());
                    line.resize(cut);
                }
                finish();
                line = std::move(rest);
            }
            line.push_back(letters[i]);
        }
        finish();
        if (options.max_lines > 0 && lines_.size() > static_cast<std::size_t>(options.max_lines)) {
            lines_.resize(static_cast<std::size_t>(options.max_lines));
            shortened_ = true;
        }
        if (options.wrap == text::Wrap::none && options.shorten != text::Shorten::none) {
            for (auto &one : lines_) {
                if (one.size() > room) {
                    one.resize(room);
                    one.back().character = 0x2026;
                    shortened_ = true;
                }
            }
        }
        for (const auto &one : lines_) {
            width_ = std::max(width_, advance_ * static_cast<float>(one.size()));
        }
        const float box = options.max_width > 0 ? options.max_width : width_;
        for (const auto &one : lines_) {
            const float spare = box - advance_ * static_cast<float>(one.size());
            const bool right = options.align == text::Align::right ||
                               (options.align == text::Align::start && reversed_) ||
                               (options.align == text::Align::end && !reversed_);
            starts_.push_back(options.align == text::Align::center ? spare / 2 : right ? spare : 0);
        }
    }

    float width() const noexcept override { return width_; }
    float height() const noexcept override { return line_ * static_cast<float>(lines_.size()); }
    float baseline() const noexcept override { return ascent_; }
    int lines() const noexcept override { return static_cast<int>(lines_.size()); }
    bool shortened() const noexcept override { return shortened_; }

    // Each letter is a box in the color of the text, with a gap that depends on
    // the letter, so that another text gives other pixels.
    void draw(paint::Canvas &canvas, paint::Point top_left, paint::Color color) override {
        for (std::size_t row = 0; row < lines_.size(); ++row) {
            const auto &line = lines_[row];
            for (std::size_t i = 0; i < line.size(); ++i) {
                const std::size_t place = reversed_ ? line.size() - 1 - i : i;
                const text::Span *span =
                    line[i].span >= 0 ? &spans_[static_cast<std::size_t>(line[i].span)] : nullptr;
                const auto fill = [&](paint::Color with, float from, float height) {
                    canvas.box(
                        {std::round(top_left.x + starts_[row] +
                                    advance_ * static_cast<float>(place)),
                         std::round(top_left.y + line_ * static_cast<float>(row) + from),
                         std::max(std::floor(advance_), 1.F), height},
                        {},
                        {.kind = paint::Fill::Kind::solid, .color = with, .angle = 0, .stops = {}});
                };
                const paint::Color own = span != nullptr && span->has_color ? span->color : color;
                if (span != nullptr && span->background.alpha != 0) {
                    fill(span->background, 0, ascent_);
                }
                if (span != nullptr && span->style.underline) {
                    fill(own, ascent_, 1);
                }
                if (line[i].character == ' ') {
                    continue;
                }
                const auto gap = static_cast<float>(line[i].character % 7);
                canvas.box(
                    {std::round(top_left.x + starts_[row] + advance_ * static_cast<float>(place)),
                     std::round(top_left.y + line_ * static_cast<float>(row) + gap / 2),
                     std::max(std::floor(advance_) - 1, 1.F), std::max(ascent_ - gap, 1.F)},
                    {}, {.kind = paint::Fill::Kind::solid, .color = own, .angle = 0, .stops = {}});
            }
        }
    }

    int span_at(paint::Point point) const noexcept override {
        if (point.x < 0 || point.y < 0 || point.y >= height()) {
            return -1;
        }
        const auto row = static_cast<std::size_t>(point.y / line_);
        const auto &line = lines_[row];
        const float place = std::floor((point.x - starts_[row]) / advance_);
        if (place < 0 || place >= static_cast<float>(line.size())) {
            return -1;
        }
        const auto index = static_cast<std::size_t>(place);
        return line[reversed_ ? line.size() - 1 - index : index].span;
    }
    std::size_t offset_at(paint::Point point) const override {
        const auto &line = lines_[std::min(static_cast<std::size_t>(std::max(point.y / line_, 0.F)),
                                           lines_.size() - 1)];
        const float place = (point.x - starts_[0]) / advance_;
        const auto count = static_cast<float>(line.size());
        const auto index = static_cast<std::size_t>(
            std::clamp(std::round(reversed_ ? count - place : place), 0.F, count));
        return index < line.size() ? line[index].offset : size_;
    }
    paint::Rect caret(std::size_t offset) const override {
        const auto &line = lines_[0];
        std::size_t index = 0;
        while (index < line.size() && line[index].offset < offset) {
            ++index;
        }
        const std::size_t place = reversed_ ? line.size() - index : index;
        return {starts_[0] + advance_ * static_cast<float>(place), 0, 1, line_};
    }
    std::vector<paint::Rect> selection(std::size_t begin, std::size_t end) const override {
        const float a = caret(begin).x;
        const float b = caret(end).x;
        return {{std::min(a, b), 0, std::abs(b - a), line_}};
    }
    std::size_t moved(std::size_t offset, Move move) const override {
        const auto &line = lines_[0];
        std::size_t index = 0;
        while (index < line.size() && line[index].offset < offset) {
            ++index;
        }
        const auto at = [&](std::size_t i) { return i < line.size() ? line[i].offset : size_; };
        const bool back = (move == Move::left || move == Move::word_left) != reversed_;
        const bool word = move == Move::word_left || move == Move::word_right;
        const auto space = [&](std::size_t i) { return line[i].character == ' '; };
        if (back) {
            if (word) {
                while (index != 0 && space(index - 1)) {
                    --index;
                }
                while (index != 0 && !space(index - 1)) {
                    --index;
                }
                return at(index);
            }
            return at(index != 0 ? index - 1 : 0);
        }
        if (word) {
            while (index < line.size() && space(index)) {
                ++index;
            }
            while (index < line.size() && !space(index)) {
                ++index;
            }
            return at(index);
        }
        return at(std::min(index + 1, line.size()));
    }

  private:
    struct Letter {
        std::size_t offset;
        char32_t character;
        int span = -1;
    };
    float advance_, line_, ascent_;
    std::vector<text::Span> spans_;
    float width_ = 0;
    std::size_t size_ = 0;
    bool shortened_ = false, reversed_ = false;
    std::vector<std::vector<Letter>> lines_;
    std::vector<float> starts_;
};

class FakeText final : public text::Engine {
  public:
    std::unique_ptr<text::Layout> layout(std::string_view text, const text::Style &style,
                                         const text::Options &options,
                                         std::span<const text::Span> spans) override {
        ++layouts;
        seen.emplace_back(text);
        tab_width = options.tab_width;
        last_spans.assign(spans.begin(), spans.end());
        return std::make_unique<FakeLayout>(text, style, options, spans);
    }
    void shrink() noexcept override {}
    void fonts_changed() override {}

    int layouts = 0;
    std::vector<std::string> seen;
    float tab_width = 0; // of the last one
    std::vector<text::Span> last_spans;
};

// Draws without smoothing. Good enough to see whether two pictures are equal.
class FakeCanvas final : public paint::Canvas {
  public:
    using Pixel = std::array<float, 4>; // premultiplied

    FakeCanvas(int width, int height)
        : width(width), height(height),
          pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), Pixel{}) {}

    void push_clip(const paint::Rect &rect, const paint::Corners &corners) override {
        log.push_back("clip");
        stack_.push_back({rect, corners, false, 1, {}});
    }
    void push_opacity(const paint::Rect &bounds, float opacity) override {
        log.push_back("opacity");
        stack_.push_back({bounds, {}, true, opacity, std::exchange(pixels, {})});
        pixels.assign(stack_.back().below.size(), Pixel{});
    }
    void pop() override {
        Layer layer = std::move(stack_.back());
        stack_.pop_back();
        if (!layer.group) {
            return;
        }
        std::vector<Pixel> above = std::exchange(pixels, std::move(layer.below));
        for (std::size_t i = 0; i < above.size(); ++i) {
            for (float &channel : above[i]) {
                channel *= layer.opacity;
            }
            blend(pixels[i], above[i]);
        }
    }
    void clear(const paint::Area &area, paint::Color color) override {
        each(rect_of(area), {}, [&](Pixel &pixel, int, int) {
            pixel = premultiplied(color);
            ++cleared;
        });
    }
    void box(const paint::Rect &rect, const paint::Corners &corners,
             const paint::Fill &fill) override {
        log.push_back("box");
        boxes.push_back(rect);
        fills.push_back(fill.color);
        const bool gradient = fill.kind != paint::Fill::Kind::solid && !fill.stops.empty();
        each(rect, corners, [&](Pixel &pixel, int x, int) {
            const std::size_t stop = gradient ? static_cast<std::size_t>(x) % fill.stops.size() : 0;
            blend(pixel, premultiplied(gradient ? fill.stops[stop].color : fill.color));
        });
    }
    void border(const paint::Rect &rect, const paint::Corners &corners,
                const paint::Border &border) override {
        log.push_back("border");
        borders.push_back(border);
        each(rect, corners, [&](Pixel &pixel, int x, int y) {
            const float at_x = static_cast<float>(x) + 0.5F;
            const float at_y = static_cast<float>(y) + 0.5F;
            if (at_x < rect.x + border.width.left ||
                at_x > rect.x + rect.width - border.width.right ||
                at_y < rect.y + border.width.top ||
                at_y > rect.y + rect.height - border.width.bottom) {
                blend(pixel, premultiplied(border.color));
            }
        });
    }
    void shadow(const paint::Rect &rect, const paint::Corners &corners,
                const paint::Shadow &shadow) override {
        log.push_back("shadow");
        const auto draw = [&](Pixel &pixel, int, int) {
            blend(pixel, premultiplied(shadow.color));
        };
        if (shadow.inside) {
            each(rect, corners, draw);
            return;
        }
        const float reach = shadow.blur * 1.5F + shadow.spread;
        each({rect.x + shadow.x - reach, rect.y + shadow.y - reach, rect.width + 2 * reach,
              rect.height + 2 * reach},
             corners, draw);
    }
    void glyphs(std::span<const paint::PlacedGlyph> /*glyphs*/, paint::Color /*color*/) override {}
    void image(const paint::Image &image, const paint::Rect &rect, const paint::Corners &corners,
               float opacity, const paint::Color *tint) override {
        log.push_back("image");
        images.push_back(rect);
        each(rect, corners, [&](Pixel &pixel, int, int) {
            Pixel color = premultiplied(
                tint != nullptr ? *tint
                                : paint::Color{static_cast<std::uint8_t>(image.id), 90, 200, 255});
            for (float &channel : color) {
                channel *= opacity;
            }
            blend(pixel, color);
        });
    }
    void line(std::span<const paint::Point> points, float width, paint::Color color) override {
        log.push_back("line");
        for (const paint::Point &point : points) {
            each({point.x - width / 2, point.y - width / 2, width, width}, {},
                 [&](Pixel &pixel, int, int) { blend(pixel, premultiplied(color)); });
        }
    }
    void area_below(std::span<const paint::Point> points, float base,
                    const paint::Fill &fill) override {
        log.push_back("area_below");
        each({points.front().x, points.front().y, points.back().x - points.front().x,
              base - points.front().y},
             {}, [&](Pixel &pixel, int, int) { blend(pixel, premultiplied(fill.color)); });
    }
    void arc(paint::Point center, float radius, float width, float from, float sweep,
             bool /*round_ends*/, paint::Color color) override {
        log.push_back("arc");
        sweeps.push_back(sweep);
        const float outer = radius + width / 2;
        each({center.x - outer, center.y - outer, 2 * outer, 2 * outer}, {},
             [&](Pixel &pixel, int x, int y) {
                 const float dx = static_cast<float>(x) + 0.5F - center.x;
                 const float dy = static_cast<float>(y) + 0.5F - center.y;
                 float angle = std::atan2(dx, -dy) * 57.29578F - from;
                 while (angle < 0) {
                     angle += 360;
                 }
                 if (std::abs(std::hypot(dx, dy) - radius) <= width / 2 && angle <= sweep) {
                     blend(pixel, premultiplied(color));
                 }
             });
    }

    // Straight color of a pixel, rounded.
    paint::Color at(int x, int y) const {
        const Pixel &pixel = pixels[index(x, y)];
        const auto channel = [&](std::size_t i) {
            return static_cast<std::uint8_t>(
                std::lround(pixel[3] > 0 ? pixel[i] / pixel[3] * 255 : 0));
        };
        return {channel(0), channel(1), channel(2),
                static_cast<std::uint8_t>(std::lround(pixel[3] * 255))};
    }
    bool open() const { return !stack_.empty(); }
    int count(std::string_view name) const {
        return static_cast<int>(std::ranges::count(log, name));
    }

    int width, height;
    std::vector<Pixel> pixels;
    std::vector<std::string> log;
    std::vector<paint::Rect> boxes, images;
    std::vector<paint::Color> fills;
    std::vector<paint::Border> borders;
    std::vector<float> sweeps;
    std::size_t cleared = 0; // pixels

  private:
    struct Layer {
        paint::Rect rect;
        paint::Corners corners;
        bool group;
        float opacity;
        std::vector<Pixel> below;
    };

    std::size_t index(int x, int y) const {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
               static_cast<std::size_t>(x);
    }
    static paint::Rect rect_of(const paint::Area &area) {
        return {static_cast<float>(area.x), static_cast<float>(area.y),
                static_cast<float>(area.width), static_cast<float>(area.height)};
    }
    static Pixel premultiplied(paint::Color color) {
        const float alpha = static_cast<float>(color.alpha) / 255;
        return {static_cast<float>(color.red) / 255 * alpha,
                static_cast<float>(color.green) / 255 * alpha,
                static_cast<float>(color.blue) / 255 * alpha, alpha};
    }
    static void blend(Pixel &below, const Pixel &above) {
        for (std::size_t i = 0; i < 4; ++i) {
            below[i] = above[i] + below[i] * (1 - above[3]);
        }
    }
    static bool within(const paint::Rect &rect, const paint::Corners &corners, float x, float y) {
        const float left = x - rect.x;
        const float top = y - rect.y;
        const float right = rect.width - left;
        const float bottom = rect.height - top;
        const auto cut = [](float radius, float a, float b) {
            return a < radius && b < radius && std::hypot(radius - a, radius - b) > radius;
        };
        return left >= 0 && top >= 0 && right > 0 && bottom > 0 &&
               !cut(corners.top_left, left, top) && !cut(corners.top_right, right, top) &&
               !cut(corners.bottom_right, right, bottom) && !cut(corners.bottom_left, left, bottom);
    }
    void each(const paint::Rect &rect, const paint::Corners &corners,
              const std::function<void(Pixel &, int, int)> &use) {
        float x0 = rect.x;
        float y0 = rect.y;
        float x1 = rect.x + rect.width;
        float y1 = rect.y + rect.height;
        for (const Layer &layer : stack_) {
            x0 = std::max(x0, layer.rect.x);
            y0 = std::max(y0, layer.rect.y);
            x1 = std::min(x1, layer.rect.x + layer.rect.width);
            y1 = std::min(y1, layer.rect.y + layer.rect.height);
        }
        const int left = std::max(static_cast<int>(std::floor(x0)), 0);
        const int top = std::max(static_cast<int>(std::floor(y0)), 0);
        const int right = std::min(static_cast<int>(std::ceil(x1)), width);
        const int bottom = std::min(static_cast<int>(std::ceil(y1)), height);
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                const float at_x = static_cast<float>(x) + 0.5F;
                const float at_y = static_cast<float>(y) + 0.5F;
                if (within(rect, corners, at_x, at_y) &&
                    std::ranges::all_of(stack_, [&](const Layer &layer) {
                        return within(layer.rect, layer.corners, at_x, at_y);
                    })) {
                    use(pixels[index(x, y)], x, y);
                }
            }
        }
    }

    std::vector<Layer> stack_;
};

class FakePicture final : public Picture {
  public:
    const paint::Image *image() const noexcept override {
        return ready && !gone ? &pixels : nullptr;
    }
    paint::Point natural_size() const noexcept override { return ready ? natural : paint::Point{}; }
    bool single_color() const noexcept override { return single; }
    bool lost() const noexcept override { return gone; }
    paint::Image pixels;
    paint::Point natural;
    bool ready = false, single = false, gone = false;
};

class FakePictures final : public Pictures {
  public:
    std::unique_ptr<Picture> request(const Request &request, Handle element) override {
        requests.push_back({std::string(request.source), request.width, request.height, element});
        auto picture = std::make_unique<FakePicture>();
        picture->ready = ready;
        picture->single = single;
        picture->gone = lost;
        picture->natural = natural;
        const auto side = [&](int size, float natural_side) {
            return static_cast<int>(
                std::lround((size != 0 ? static_cast<float>(size) : natural_side) * request.scale));
        };
        picture->pixels.width = side(request.width, natural.x);
        picture->pixels.height = side(request.height, natural.y);
        picture->pixels.id = requests.size();
        last = picture.get();
        return picture;
    }
    struct Seen {
        std::string source;
        int width, height;
        Handle element;
    };
    std::vector<Seen> requests;
    FakePicture *last = nullptr;
    paint::Point natural{40, 20};
    bool ready = true, single = false, lost = false;
};

// A window that draws into memory, with its own clock.
class Window final : public Host {
  public:
    explicit Window(int width = 200, int height = 100, float scale = 1)
        : context(text, &pictures), tree(context, *this), canvas(width, height) {
        tree.resize(width, height, scale);
        tree.keyboard_enter();
        tree.show();
    }

    // One frame: layout and drawing of what changed.
    const Damage &frame(Clock::duration later = 0ms) {
        now += later;
        frame_wanted = false;
        const int before = text.layouts;
        const Damage &damage = tree.update(now);
        measured = text.layouts - before;
        tree.paint(canvas, damage.areas());
        EXPECT_FALSE(canvas.open());
        return damage;
    }
    // Frames until nothing moves any more.
    void settle() {
        for (int i = 0; i < 1000 && (frame_wanted || i == 0); ++i) {
            frame(i < 200 ? 16ms : 1000ms);
        }
        EXPECT_FALSE(frame_wanted);
    }
    // The damage was enough if drawing everything again gives the same picture.
    void check_picture() {
        FakeCanvas fresh(canvas.width, canvas.height);
        const paint::Area all{0, 0, canvas.width, canvas.height};
        tree.paint(fresh, {&all, 1});
        // Asking GoogleTest about each of them would take most of the time.
        const auto width = static_cast<std::size_t>(canvas.width);
        for (std::size_t i = 0; i < fresh.pixels.size(); ++i) {
            for (std::size_t channel = 0; channel < 4; ++channel) {
                const float shown = canvas.pixels[i][channel];
                const float right = fresh.pixels[i][channel];
                if (!(std::abs(shown - right) <= 1e-3F)) {
                    FAIL() << shown << " instead of " << right << " in channel " << channel
                           << " at " << i % width << ", " << i / width;
                }
            }
        }
    }

    Node *add(Type type, Node *parent = nullptr) {
        return (parent != nullptr ? *parent : tree.root()).append(context.create(type));
    }
    // A callback that calls a function.
    Value on(std::function<bool(Node &, const Event &)> function) {
        callbacks.push_back(std::move(function));
        return Value::callback(static_cast<std::uint32_t>(callbacks.size()));
    }
    // A callback that notes the name of the handler and the id of the element.
    Value note() {
        return on([this](Node &node, const Event &event) {
            log.push_back(std::string(info(event.handler).name) + " " +
                          std::string(node.get(Prop::id).text()));
            return true;
        });
    }
    std::string take_log() {
        std::string all;
        for (const std::string &line : std::exchange(log, {})) {
            all += all.empty() ? line : ", " + line;
        }
        return all;
    }

    void move(float x, float y) { tree.pointer_move({x, y}, now); }
    void button(bool pressed, Button which = Button::left, Modifiers modifiers = {}) {
        tree.pointer_button(which, pressed, modifiers, now);
    }
    void click(float x, float y, Button which = Button::left) {
        move(x, y);
        button(true, which);
        button(false, which);
    }
    // No frame will come any more.
    void hide() {
        tree.hide();
        frame_wanted = false;
    }
    // The time that the tree asked for has come, or some other time.
    void wake() {
        timer.reset();
        tree.wake(now);
    }
    bool key(Key which, Modifiers modifiers = {}, bool repeat = false) {
        return tree.key_press({.key = which, .text = {}, .modifiers = modifiers, .repeat = repeat},
                              now);
    }
    void type(std::string_view letters) {
        for (std::size_t at = 0; at < letters.size();) {
            const std::size_t length = text::decode(letters, at).length;
            tree.key_press({.key = static_cast<Key>(static_cast<unsigned char>(letters[at])),
                            .text = letters.substr(at, length),
                            .modifiers = {},
                            .repeat = false},
                           now);
            at += length;
        }
    }

    // Host
    void request_frame() override {
        EXPECT_FALSE(frame_wanted);
        frame_wanted = true;
        ++frames_requested;
    }
    void wake_at(std::optional<Time> time) override { timer = time; }
    bool handle(Node &node, std::uint32_t callback, const Event &event) override {
        // A copy, because the function may add callbacks.
        const auto function = callbacks.at(callback - 1);
        return function(node, event);
    }
    void fill_row(Node &list, std::uint32_t /*callback*/, std::size_t index, Node &row) override {
        ++rows_filled;
        if (fill) {
            fill(list, index, row);
        }
    }
    void cursor_changed(Cursor next) override { cursor = next; }
    void tooltip_changed(Node *node) override {
        tooltip = node != nullptr ? std::optional(std::string(node->get(Prop::tooltip).text()))
                                  : std::nullopt;
    }
    void copy(std::string_view copied, bool to_primary) override {
        (to_primary ? primary : clipboard) = copied;
    }
    void request_paste(bool from_primary) override {
        tree.paste(from_primary ? primary : clipboard);
    }
    void text_input_changed(const TextInput &input) override {
        text_input = input;
        text_input_text = input.text;
        ++text_inputs;
    }
    void closed() override { ++times_closed; }

    Time now = Time() + 1000s;
    FakeText text;
    FakePictures pictures;
    Context context;
    bool frame_wanted = false;
    int frames_requested = 0;
    int measured = 0; // texts that had to be laid out for the last frame
    std::vector<std::function<bool(Node &, const Event &)>> callbacks;
    std::vector<std::string> log;
    std::function<void(Node &, std::size_t, Node &)> fill;
    int rows_filled = 0, text_inputs = 0, times_closed = 0;
    std::optional<Time> timer;
    Cursor cursor = Cursor::default_;
    std::optional<std::string> tooltip;
    std::string clipboard, primary, text_input_text;
    TextInput text_input;
    Tree tree;
    FakeCanvas canvas;
};

inline Value px(float number) {
    return Value::number(number);
}

} // namespace minnow::ui::test
