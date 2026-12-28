#pragma once

#include "ui/secret.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::ui {

// The text of an entry with its caret, selection and history. It knows nothing
// about fonts or keys. Positions are byte offsets and always lie between two
// characters as a reader sees them.
//
// While it is secret, the text lives in a Secret, there is no history, and
// shown() has the same text for each character, usually a dot.
class EditBuffer {
  public:
    enum class Unit : std::uint8_t { character, word, all };

    std::size_t size() const noexcept { return content().size(); }
    // Empty while secret.
    std::string_view text() const noexcept { return secret_ ? std::string_view() : text_; }
    const Secret *secret() const noexcept { return secret_.get(); }
    // Wipes the text when it changes.
    void set_secret(bool on);
    // What to draw, and how positions in it belong to positions in the text.
    std::string shown() const;
    void set_dot(std::string_view dot);
    std::size_t to_shown(std::size_t at) const noexcept;
    std::size_t from_shown(std::size_t at) const noexcept;

    std::size_t caret() const noexcept { return caret_; }
    // Where the selection started. The same as the caret if there is none.
    std::size_t anchor() const noexcept { return anchor_; }
    std::size_t begin() const noexcept { return caret_ < anchor_ ? caret_ : anchor_; }
    std::size_t end() const noexcept { return caret_ < anchor_ ? anchor_ : caret_; }
    bool selected() const noexcept { return caret_ != anchor_; }
    std::string_view selection() const noexcept;
    void select(std::size_t anchor, std::size_t caret);
    // The word around a position.
    void select_word(std::size_t at);

    // The next place from a position, in the order the text is stored.
    std::size_t next(std::size_t at, Unit unit) const;
    std::size_t previous(std::size_t at, Unit unit) const;

    // Replaces the selection. Line breaks and other control characters become
    // spaces, broken UTF-8 is repaired, and what is too long is cut off. Typed
    // letters are undone together. Returns whether anything changed.
    bool insert(std::string_view text, bool typed = false);
    // Erases whole characters, also if only a part of them is in the range.
    bool erase(std::size_t begin, std::size_t end);
    // Replaces everything and forgets the history.
    bool set(std::string_view text);
    bool undo();
    bool redo();

    // The most characters it takes.
    void set_limit(std::size_t characters) noexcept { limit_ = characters; }

  private:
    struct Change {
        std::size_t at;
        std::string removed, inserted;
        std::size_t caret_before, anchor_before;
        bool typed;
    };

    std::string_view content() const noexcept;
    bool replace(std::size_t begin, std::size_t end, std::string_view text, bool typed);
    void remember(Change change);
    std::vector<std::uint8_t> bounds(std::vector<char32_t> &characters,
                                     std::vector<std::size_t> &offsets) const;
    std::size_t aligned(std::size_t at) const;

    std::string text_;
    std::string dot_;
    std::unique_ptr<Secret> secret_;
    std::size_t caret_ = 0, anchor_ = 0;
    std::size_t limit_ = 4096;
    std::vector<Change> history_;
    std::size_t done_ = 0; // how many changes in the history have not been undone
};

} // namespace minnow::ui
