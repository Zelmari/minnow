#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace minnow::ui {
namespace {

using Move = text::Layout::Move;
using Unit = EditBuffer::Unit;

// As much text around the caret as an input method gets to see.
constexpr std::size_t surrounding_limit = 4000;

bool starts_character(char byte) noexcept {
    return (static_cast<unsigned char>(byte) & 0xc0) != 0x80;
}

// The start of the character that a position is in.
std::size_t character_start(std::string_view text, std::size_t at) noexcept {
    at = std::min(at, text.size());
    while (at != 0 && at < text.size() && !starts_character(text[at])) {
        --at;
    }
    return at;
}

} // namespace

text::Layout &Tree::edit_layout(Node &node) {
    auto &edit = node.part<EditPart>();
    if (edit.layout != nullptr && !edit.stale) {
        return *edit.layout;
    }
    edit.stale = false;
    if (edit.buffer.secret() != nullptr) {
        edit.buffer.set_dot(node.get(Prop::password_character).text());
    }
    std::string text = edit.buffer.shown();
    std::vector<text::Span> spans;
    const text::Style style = text_style(node);
    if (!edit.composition.empty()) {
        const std::size_t at = edit.buffer.to_shown(edit.buffer.caret());
        text.insert(at, edit.composition);
        text::Span span;
        span.begin = at;
        span.end = at + edit.composition.size();
        span.style = style;
        span.style.underline = true;
        spans.push_back(span);
    }
    edit.placeholder = edit.buffer.size() == 0 && edit.composition.empty();
    if (edit.placeholder) {
        text = node.get(Prop::placeholder).text();
    }
    edit.layout = context_.text().layout(text, style, {}, spans);
    return *edit.layout;
}

// In real pixels. Never less than one, unless there is no caret.
float Tree::caret_width(const Node &node) const noexcept {
    const float width = node.get(Prop::caret_width).number();
    return width > 0 ? std::fmax(std::round(width * scale_), 1.F) : 0;
}

// Scrolls sideways so that the caret can be seen.
void Tree::show_caret(Node &node) {
    auto &edit = node.part<EditPart>();
    text::Layout &layout = edit_layout(node);
    const float room = content_box(node).width;
    const float line = caret_width(node);
    if (edit.placeholder || layout.width() + line <= room) {
        edit.offset = 0;
        return;
    }
    const float at =
        layout.caret(edit.buffer.to_shown(edit.buffer.caret()) + edit.composition_cursor).x;
    edit.offset = std::fmin(edit.offset, at);
    edit.offset = std::fmax(edit.offset, at + line - room);
    edit.offset = std::round(std::clamp(edit.offset, 0.F, layout.width() + line - room));
}

// Where the text begins, in real pixels.
float Tree::edit_left(const Node &node, const text::Layout &layout) const {
    const auto &edit = node.part<EditPart>();
    const paint::Rect box = content_box(node);
    const float spare = box.width - layout.width() - caret_width(node);
    // Right-to-left text starts on the right.
    const bool reversed = layout.caret(0).x > 0;
    return box.x - edit.offset + (reversed && spare > 0 ? std::floor(spare) : 0);
}

void Tree::paint_entry(paint::Canvas &canvas, Node &node) {
    auto &edit = node.part<EditPart>();
    show_caret(node);
    text::Layout &layout = edit_layout(node);
    const paint::Rect box = content_box(node);
    if (box.width <= 0 || box.height <= 0) {
        return;
    }
    const float top = box.y + std::round(std::fmax(box.height - layout.height(), 0.F) / 2);
    const float left = edit_left(node, layout);
    const paint::Color color = node.get(Prop::color).color();
    const bool focus = focused() == &node && has_keyboard_;
    // Accents may be higher than the line, but stay inside of the entry.
    canvas.push_clip(
        {box.x, static_cast<float>(node.box_.y), box.width, static_cast<float>(node.box_.height)},
        {});
    if (edit.buffer.selected() && !edit.placeholder && edit.composition.empty()) {
        const paint::Fill fill = node.get(Prop::selection_color).fill();
        for (paint::Rect part : layout.selection(edit.buffer.to_shown(edit.buffer.begin()),
                                                 edit.buffer.to_shown(edit.buffer.end()))) {
            part.x = std::round(part.x + left);
            part.y += top;
            part.width = std::round(part.width);
            canvas.box(part, {}, fill);
        }
    }
    if (edit.placeholder) {
        paint::Color faint = color;
        faint.alpha = static_cast<std::uint8_t>(faint.alpha / 2);
        const Value &own = node.get(Prop::placeholder_color);
        layout.draw(canvas, {left, top}, own ? own.color() : faint);
    } else {
        layout.draw(canvas, {left, top}, color);
    }
    if (focus && !node.get(Prop::read_only).boolean()) {
        paint::Rect caret =
            edit.placeholder
                ? layout.caret(0)
                : layout.caret(edit.buffer.to_shown(edit.buffer.caret()) + edit.composition_cursor);
        caret.x = std::round(caret.x + left);
        caret.y += top;
        caret.width = caret_width(node);
        // The place after the last letter is still inside.
        caret.x = std::fmin(caret.x, box.x + box.width - caret.width);
        const Value &own = node.get(Prop::caret_color);
        const paint::Color line = own ? own.color() : color;
        canvas.box(caret, {},
                   {.kind = paint::Fill::Kind::solid, .color = line, .angle = 0, .stops = {}});
    }
    canvas.pop();
}

// The text, caret or selection is another one.
void Tree::edit_changed(Node &node, bool by_user) {
    node.part<EditPart>().stale = true;
    text_input_stale_ = true;
    damage(node);
    request_frame();
    if (by_user) {
        Event event{.handler = Prop::on_change, .text = node.text()};
        emit(node, event);
    }
}

// Puts the caret where the pointer is.
void Tree::edit_press(Node &node, int clicks, bool extend) {
    auto &edit = node.part<EditPart>();
    if (node.yoga_ == nullptr) {
        return;
    }
    text::Layout &layout = edit_layout(node);
    std::size_t at = 0;
    if (!edit.placeholder && edit.composition.empty()) {
        at = edit.buffer.from_shown(layout.offset_at(
            {to_pixels(pointer_).x - edit_left(node, layout), layout.height() / 2}));
    }
    if (extend) {
        edit.buffer.select(edit.buffer.anchor(), at);
    } else if (clicks == 2) {
        edit.buffer.select_word(at);
    } else if (clicks > 2) {
        edit.buffer.select(0, edit.buffer.size());
    } else {
        edit.buffer.select(at, at);
    }
    edit_changed(node, false);
}

bool Tree::edit_key(Node &node, const KeyInput &input) {
    auto &edit = node.part<EditPart>();
    EditBuffer &buffer = edit.buffer;
    const bool shift = input.modifiers.shift;
    const bool control = input.modifiers.control;
    const bool secret = buffer.secret() != nullptr;
    const bool writable = !node.get(Prop::read_only).boolean() && node.enabled();
    buffer.set_limit(static_cast<std::size_t>(node.get(Prop::max_length).number()));

    const auto go = [&](std::size_t to) {
        buffer.select(shift ? buffer.anchor() : to, to);
        edit_changed(node, false);
        return true;
    };
    // Left and right are where the arrows point, also in right-to-left text.
    const auto move = [&](Move step, Unit unit) {
        if (buffer.selected() && !shift && unit == Unit::character) {
            const text::Layout &layout = edit_layout(node);
            const float begin = layout.caret(buffer.to_shown(buffer.begin())).x;
            const float end = layout.caret(buffer.to_shown(buffer.end())).x;
            return go((begin <= end) == (step == Move::left) ? buffer.begin() : buffer.end());
        }
        if (secret) {
            const bool back = step == Move::left || step == Move::word_left;
            const Unit by = unit == Unit::word ? Unit::all : unit;
            return go(back ? buffer.previous(buffer.caret(), by) : buffer.next(buffer.caret(), by));
        }
        return go(
            buffer.from_shown(edit_layout(node).moved(buffer.to_shown(buffer.caret()), step)));
    };
    const auto erase = [&](std::size_t begin, std::size_t end) {
        if (writable && (buffer.selected() ? buffer.erase(buffer.begin(), buffer.end())
                                           : buffer.erase(begin, end))) {
            edit_changed(node, true);
        }
        return true;
    };
    const auto copy = [&](bool cut) {
        // A selected password is not text(), so it is never copied.
        if (const std::string text(buffer.selection()); !text.empty()) {
            if (cut) {
                // The entry may be gone after this.
                erase(0, 0);
            }
            host_.copy(text, false);
        }
        return true;
    };
    const auto change = [&](bool changed) {
        if (changed) {
            edit_changed(node, true);
        }
        return true;
    };

    switch (input.key) {
    case Key::left:
        return control ? move(Move::word_left, Unit::word) : move(Move::left, Unit::character);
    case Key::right:
        return control ? move(Move::word_right, Unit::word) : move(Move::right, Unit::character);
    case Key::home:
        return go(0);
    case Key::end:
        return go(buffer.size());
    case Key::backspace:
        return erase(buffer.previous(buffer.caret(), control ? Unit::word : Unit::character),
                     buffer.caret());
    case Key::remove:
        if (shift && buffer.selected()) {
            return copy(true);
        }
        return erase(buffer.caret(),
                     buffer.next(buffer.caret(), control ? Unit::word : Unit::character));
    case Key::insert:
        if (shift && writable) {
            host_.request_paste(false);
        } else if (control) {
            copy(false);
        }
        return shift || control;
    case Key::enter:
    case Key::keypad_enter: {
        Event event{.handler = Prop::on_submit, .modifiers = input.modifiers, .text = node.text()};
        const bool wanted = static_cast<bool>(node.target(Prop::on_submit));
        emit(node, event);
        return wanted;
    }
    default:
        break;
    }
    if (control && !input.modifiers.alt && !input.modifiers.super) {
        // With Shift or Caps Lock the keysym is the capital letter.
        auto letter = static_cast<std::uint32_t>(input.key);
        letter = letter >= 'A' && letter <= 'Z' ? letter + 0x20 : letter;
        switch (static_cast<Key>(letter)) {
        case Key::a:
            buffer.select(0, buffer.size());
            edit_changed(node, false);
            return true;
        case Key::c:
            return copy(false);
        case Key::x:
            return copy(writable);
        case Key::v:
            if (writable) {
                host_.request_paste(false);
            }
            return true;
        case Key::z:
            return change(writable && (shift ? buffer.redo() : buffer.undo()));
        case Key::y:
            return change(writable && buffer.redo());
        default:
            return false;
        }
    }
    if (control || input.modifiers.alt || input.modifiers.super || input.text.empty() ||
        static_cast<unsigned char>(input.text.front()) < 0x20 || input.text.front() == 0x7f) {
        return false;
    }
    return change(writable && buffer.insert(input.text, true));
}

void Tree::paste(std::string_view text) {
    Node *node = focused();
    if (node == nullptr || node->type_ != Type::entry || !node->enabled() ||
        node->get(Prop::read_only).boolean()) {
        return;
    }
    auto &buffer = node->part<EditPart>().buffer;
    buffer.set_limit(static_cast<std::size_t>(node->get(Prop::max_length).number()));
    // A copied line often ends with a line break that nobody wants.
    while (text.ends_with('\n') || text.ends_with('\r')) {
        text.remove_suffix(1);
    }
    if (!text.empty() && buffer.insert(text)) {
        edit_changed(*node, true);
    }
}

void Tree::compose(std::string_view text, std::size_t cursor) {
    Node *node = focused();
    if (node == nullptr || node->type_ != Type::entry) {
        return;
    }
    auto &edit = node->part<EditPart>();
    if (edit.buffer.secret() != nullptr || node->get(Prop::read_only).boolean()) {
        return;
    }
    // Letters that are being composed take the place of the selection.
    const bool erased = !text.empty() && edit.buffer.selected() &&
                        edit.buffer.erase(edit.buffer.begin(), edit.buffer.end());
    edit.composition = text.substr(0, character_start(text, surrounding_limit));
    edit.composition_cursor = character_start(edit.composition, cursor);
    edit_changed(*node, erased);
}

void Tree::commit(std::string_view text) {
    Node *node = focused();
    if (node == nullptr || node->type_ != Type::entry) {
        return;
    }
    auto &edit = node->part<EditPart>();
    const bool composed = !edit.composition.empty();
    edit.composition.clear();
    edit.composition_cursor = 0;
    const bool writable = node->enabled() && !node->get(Prop::read_only).boolean();
    edit.buffer.set_limit(static_cast<std::size_t>(node->get(Prop::max_length).number()));
    if (writable && !text.empty() && edit.buffer.insert(text, true)) {
        edit_changed(*node, true);
    } else if (composed) {
        edit_changed(*node, false);
    }
}

void Tree::delete_around(std::size_t before, std::size_t after) {
    Node *node = focused();
    if (node == nullptr || node->type_ != Type::entry || !node->enabled() ||
        node->get(Prop::read_only).boolean()) {
        return;
    }
    auto &buffer = node->part<EditPart>().buffer;
    const std::size_t caret = buffer.caret();
    const std::size_t end = caret + std::min(after, buffer.size() - caret);
    if (buffer.erase(caret - std::min(before, caret), end)) {
        edit_changed(*node, true);
    }
}

// Tells the input method about the entry with the focus. A password entry has
// none: nothing else may see the letters.
void Tree::refresh_text_input() {
    Node *node = focused();
    TextInput state;
    if (node != nullptr && node->type_ == Type::entry && node->has(flag::placed) && has_keyboard_ &&
        node->part<EditPart>().buffer.secret() == nullptr &&
        !node->get(Prop::read_only).boolean()) {
        auto &edit = node->part<EditPart>();
        show_caret(*node);
        const text::Layout &layout = edit_layout(*node);
        const paint::Rect box = content_box(*node);
        const paint::Rect caret =
            layout.caret(edit.placeholder ? 0 : edit.buffer.caret() + edit.composition_cursor);
        state.active = true;
        state.caret = {(edit_left(*node, layout) + caret.x) / scale_, box.y / scale_, 1,
                       box.height / scale_};
        // Cut between characters.
        const std::string_view text = edit.buffer.text();
        std::size_t begin = edit.buffer.begin();
        begin -= std::min(begin, surrounding_limit / 2);
        while (begin < text.size() && !starts_character(text[begin])) {
            ++begin;
        }
        const std::size_t end = character_start(text, begin + surrounding_limit);
        state.text = text.substr(begin, end - begin);
        state.cursor = std::min(edit.buffer.caret(), end) - begin;
        state.anchor = std::min(edit.buffer.anchor(), end) - begin;
    }
    if (state.active == text_input_active_ &&
        (!state.active || (!text_input_stale_ && state.caret == text_input_caret_))) {
        return;
    }
    text_input_active_ = state.active;
    text_input_caret_ = state.caret;
    text_input_stale_ = false;
    host_.text_input_changed(state);
}

} // namespace minnow::ui
