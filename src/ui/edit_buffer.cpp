#include "ui/edit_buffer.hpp"

#include "text/unicode.hpp"

#include <algorithm>
#include <utility>

namespace minnow::ui {
namespace {

constexpr std::size_t history_limit = 100;
constexpr std::size_t history_bytes = std::size_t{64} << 10;

bool starts_character(char byte) noexcept {
    return (static_cast<unsigned char>(byte) & 0xc0) != 0x80;
}

std::size_t count_characters(std::string_view text) noexcept {
    return static_cast<std::size_t>(std::ranges::count_if(text, starts_character));
}

} // namespace

std::string_view EditBuffer::content() const noexcept {
    return secret_ ? std::string_view(secret_->bytes().data(), secret_->bytes().size())
                   : std::string_view(text_);
}

void EditBuffer::set_secret(bool on) {
    if (on == (secret_ != nullptr)) {
        return;
    }
    set("");
    text_ = {};
    history_ = {};
    secret_ = on ? std::make_unique<Secret>() : nullptr;
}

void EditBuffer::set_dot(std::string_view dot) {
    // It is repeated for every character, so it must not be long.
    constexpr std::size_t longest = 32;
    std::size_t size = std::min(dot.size(), longest);
    while (size < dot.size() && size != 0 && !starts_character(dot[size])) {
        --size;
    }
    dot_ = dot.substr(0, size);
}

std::string EditBuffer::shown() const {
    if (!secret_) {
        return text_;
    }
    std::string dots;
    for (std::size_t i = count_characters(content()); i != 0; --i) {
        dots += dot_;
    }
    return dots;
}

std::size_t EditBuffer::to_shown(std::size_t at) const noexcept {
    return secret_ ? count_characters(content().substr(0, at)) * dot_.size() : at;
}

std::size_t EditBuffer::from_shown(std::size_t at) const noexcept {
    if (!secret_) {
        return at;
    }
    const std::string_view text = content();
    std::size_t characters = dot_.empty() ? 0 : at / dot_.size();
    std::size_t offset = 0;
    while (characters != 0 && offset < text.size()) {
        do {
            ++offset;
        } while (offset < text.size() && !starts_character(text[offset]));
        --characters;
    }
    return offset;
}

std::string_view EditBuffer::selection() const noexcept {
    return text().substr(std::min(begin(), text().size()), end() - begin());
}

void EditBuffer::select(std::size_t anchor, std::size_t caret) {
    anchor_ = aligned(anchor);
    caret_ = caret == anchor ? anchor_ : aligned(caret);
}

// The kind of boundary before each character, and where the characters start.
std::vector<std::uint8_t> EditBuffer::bounds(std::vector<char32_t> &characters,
                                             std::vector<std::size_t> &offsets) const {
    const std::string_view text = content();
    for (std::size_t at = 0; at < text.size();) {
        const text::Decoded decoded = text::decode(text, at);
        characters.push_back(decoded.character);
        offsets.push_back(at);
        at += decoded.length;
    }
    offsets.push_back(text.size());
    std::vector<std::uint8_t> flags(characters.size() + 1);
    text::find_graphemes(characters, flags);
    text::find_words(characters, flags);
    return flags;
}

std::size_t EditBuffer::aligned(std::size_t at) const {
    const std::string_view text = content();
    if (at >= text.size()) {
        return text.size();
    }
    if (secret_) {
        while (at != 0 && !starts_character(text[at])) {
            --at;
        }
        return at;
    }
    std::vector<char32_t> characters;
    std::vector<std::size_t> offsets;
    const auto flags = bounds(characters, offsets);
    std::size_t i = characters.size();
    while (i != 0 && (offsets[i] > at || (flags[i] & text::boundary::grapheme) == 0)) {
        --i;
    }
    return offsets[i];
}

std::size_t EditBuffer::next(std::size_t at, Unit unit) const {
    const std::string_view text = content();
    if (unit == Unit::all || at >= text.size()) {
        return text.size();
    }
    if (secret_) {
        // Stopping between words would tell where they are.
        if (unit == Unit::word) {
            return text.size();
        }
        do {
            ++at;
        } while (at < text.size() && !starts_character(text[at]));
        return at;
    }
    std::vector<char32_t> characters;
    std::vector<std::size_t> offsets;
    const auto flags = bounds(characters, offsets);
    std::size_t i = 0;
    while (offsets[i] < at) {
        ++i;
    }
    bool in_word = false;
    while (i < characters.size()) {
        in_word |= text::is_word_character(characters[i]);
        ++i;
        if (unit == Unit::character ? (flags[i] & text::boundary::grapheme) != 0
                                    : in_word && (flags[i] & text::boundary::word) != 0) {
            break;
        }
    }
    return offsets[i];
}

std::size_t EditBuffer::previous(std::size_t at, Unit unit) const {
    const std::string_view text = content();
    if (unit == Unit::all || at == 0) {
        return 0;
    }
    if (secret_) {
        if (unit == Unit::word) {
            return 0;
        }
        do {
            --at;
        } while (at != 0 && !starts_character(text[at]));
        return at;
    }
    std::vector<char32_t> characters;
    std::vector<std::size_t> offsets;
    const auto flags = bounds(characters, offsets);
    std::size_t i = characters.size();
    while (i != 0 && offsets[i] > at) {
        --i;
    }
    bool in_word = false;
    while (i != 0) {
        --i;
        in_word |= text::is_word_character(characters[i]);
        if (unit == Unit::character ? (flags[i] & text::boundary::grapheme) != 0
                                    : in_word && (flags[i] & text::boundary::word) != 0) {
            break;
        }
    }
    return offsets[i];
}

void EditBuffer::select_word(std::size_t at) {
    if (secret_) {
        select(0, size());
        return;
    }
    std::vector<char32_t> characters;
    std::vector<std::size_t> offsets;
    const auto flags = bounds(characters, offsets);
    std::size_t begin = characters.size();
    while (begin != 0 && (offsets[begin] > at || begin == characters.size() ||
                          (flags[begin] & text::boundary::word) == 0)) {
        --begin;
    }
    std::size_t end = begin;
    while (end < characters.size()) {
        ++end;
        if ((flags[end] & text::boundary::word) != 0) {
            break;
        }
    }
    anchor_ = offsets[begin];
    caret_ = offsets[end];
}

bool EditBuffer::replace(std::size_t begin, std::size_t end, std::string_view text, bool typed) {
    if (begin == end && text.empty()) {
        return false;
    }
    if (secret_) {
        // Make sure there is room before anything is removed.
        if (text.size() > Secret::limit - (size() - (end - begin))) {
            return false;
        }
        secret_->erase(begin, end);
        if (!secret_->insert(begin, text)) {
            caret_ = anchor_ = begin;
            return end != begin;
        }
    } else {
        remember(
            {begin, text_.substr(begin, end - begin), std::string(text), caret_, anchor_, typed});
        text_.replace(begin, end - begin, text);
    }
    caret_ = anchor_ = begin + text.size();
    return true;
}

void EditBuffer::remember(Change change) {
    history_.resize(done_);
    if (change.typed && !history_.empty()) {
        Change &last = history_.back();
        // A space starts a new step, so undo goes back word by word.
        if (last.typed && change.removed.empty() && last.at + last.inserted.size() == change.at &&
            !(change.inserted == " " && !last.inserted.ends_with(' '))) {
            last.inserted += change.inserted;
            return;
        }
    }
    history_.push_back(std::move(change));
    std::size_t bytes = 0;
    std::size_t keep = 0;
    while (keep < history_.size() && keep < history_limit) {
        const Change &old = history_[history_.size() - 1 - keep];
        bytes += old.removed.size() + old.inserted.size();
        if (bytes > history_bytes && keep != 0) {
            break;
        }
        ++keep;
    }
    history_.erase(history_.begin(), history_.end() - static_cast<std::ptrdiff_t>(keep));
    done_ = history_.size();
}

bool EditBuffer::insert(std::string_view text, bool typed) {
    const std::size_t left =
        count_characters(content()) - count_characters(content().substr(begin(), end() - begin()));
    std::size_t room = limit_ > left ? limit_ - left : 0;
    if (secret_) {
        // Goes straight into the secret memory. Anything unusual is refused,
        // because repairing it would need a copy.
        std::size_t characters = 0;
        for (std::size_t at = 0; at < text.size(); ++characters) {
            const text::Decoded decoded = text::decode(text, at);
            if (decoded.character < 0x20 || decoded.character == 0x7f ||
                (decoded.character == 0xfffd && text.substr(at, decoded.length) != "\ufffd")) {
                return false;
            }
            at += decoded.length;
        }
        return characters <= room && replace(begin(), end(), text, typed);
    }
    std::string clean;
    clean.reserve(text.size());
    for (std::size_t at = 0; at < text.size() && room != 0; --room) {
        const text::Decoded decoded = text::decode(text, at);
        const char32_t character = decoded.character;
        if (character == 0xfffd) {
            clean += "\ufffd";
        } else if (character < 0x20 || (character >= 0x7f && character < 0xa0) ||
                   character == 0x2028 || character == 0x2029) {
            clean += ' ';
        } else {
            clean += text.substr(at, decoded.length);
        }
        at += decoded.length;
    }
    if (clean.empty() && !text.empty()) {
        return false;
    }
    return replace(begin(), end(), clean, typed);
}

bool EditBuffer::erase(std::size_t begin, std::size_t end) {
    begin = std::min(begin, size());
    end = std::min(end, size());
    if (begin >= end) {
        return false;
    }
    const std::string_view text = content();
    while (begin != 0 && !starts_character(text[begin])) {
        --begin;
    }
    while (end != text.size() && !starts_character(text[end])) {
        ++end;
    }
    return replace(begin, end, {}, false);
}

bool EditBuffer::set(std::string_view text) {
    if (!secret_ && text == text_) {
        return false; // a config often sets what the user has just typed
    }
    const std::size_t old = size();
    if (secret_) {
        secret_->clear();
    } else {
        text_.clear();
    }
    caret_ = anchor_ = 0;
    const bool inserted = insert(text);
    history_.clear();
    done_ = 0;
    return inserted || old != 0;
}

bool EditBuffer::undo() {
    if (done_ == 0) {
        return false;
    }
    const Change &change = history_[--done_];
    text_.replace(change.at, change.inserted.size(), change.removed);
    caret_ = change.caret_before;
    anchor_ = change.anchor_before;
    return true;
}

bool EditBuffer::redo() {
    if (done_ == history_.size()) {
        return false;
    }
    const Change &change = history_[done_++];
    text_.replace(change.at, change.removed.size(), change.inserted);
    caret_ = anchor_ = change.at + change.inserted.size();
    return true;
}

} // namespace minnow::ui
