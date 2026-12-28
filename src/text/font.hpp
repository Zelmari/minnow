#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"
#include "text/finder.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <hb.h>

namespace minnow::text {

struct HarfBuzzDelete {
    void operator()(hb_blob_t *blob) const noexcept { hb_blob_destroy(blob); }
    void operator()(hb_face_t *face) const noexcept { hb_face_destroy(face); }
    void operator()(hb_font_t *font) const noexcept { hb_font_destroy(font); }
    void operator()(hb_buffer_t *buffer) const noexcept { hb_buffer_destroy(buffer); }
};
template <typename T> using HarfBuzzPointer = std::unique_ptr<T, HarfBuzzDelete>;

// In milliseconds. It moves on only every few of them, but costs almost nothing.
std::uint64_t coarse_time() noexcept;

// A font file, mapped into memory. All sizes share it.
//
// Reading a part of the file that somebody has cut off would end the process with
// SIGBUS, and other bytes in the same place would mislead HarfBuzz and FreeType,
// which have checked the old ones. So check() has to come before the file is used.
class FontFile {
  public:
    // Nothing if the file is missing or not a font. If it only cannot be opened right
    // now, for example because too many files are open, passing becomes true.
    static std::shared_ptr<FontFile> open(FontSource source, bool *passing = nullptr);
    ~FontFile();
    FontFile(const FontFile &) = delete;
    FontFile &operator=(const FontFile &) = delete;

    const FontSource &source() const noexcept { return source_; }
    hb_face_t *face() const;
    std::span<const std::byte> data() const noexcept { return data_; }
    // Whether the font has glyphs that are drawn in the color of the text.
    bool tinted() const noexcept { return tinted_; }
    // Frees everything that can be read again from the file.
    void rest() const noexcept;

    // Looks whether the file was written to since it was opened. If so, it must not
    // be read any more, and has to be opened again.
    bool check() noexcept;
    bool intact() const noexcept { return intact_; } // what check() found

  private:
    explicit FontFile(FontSource source) : source_(std::move(source)) {}

    FontSource source_;
    std::span<const std::byte> data_;
    mutable HarfBuzzPointer<hb_face_t> face_;
    std::int64_t written_ = 0, changed_ = 0; // in nanoseconds, see check()
    Fd fd_;
    bool tinted_ = false, intact_ = true;
};

// In pixels. Ascent and descent are whole, so that lines start on whole pixels.
struct FontMetrics {
    float ascent = 0, descent = 0; // both positive
    float gap = 0;                 // between two lines
    float space = 0;               // the width of a space
    // From the baseline down to the top of the line, and how thick it is.
    float underline = 0, underline_size = 1;
    float strikethrough = 0, strikethrough_size = 1;
};

// A font at one size.
class Font {
  public:
    // HarfBuzz counts in 1/1024 of a pixel.
    static constexpr float unit = 1.0F / 1024;

    Font(std::shared_ptr<FontFile> file, float size);

    std::uint32_t id() const noexcept { return id_; } // never used twice
    const std::shared_ptr<FontFile> &file() const noexcept { return file_; }
    float size() const noexcept { return size_; }
    // Without any glyphs if the file has changed.
    hb_font_t *shaper() const;
    // Frees the shaper until it is needed again.
    void rest() const noexcept { font_.reset(); }
    // For a variable font, one value for each axis in the font's own order.
    std::span<const float> axes() const noexcept { return axes_; }
    // How far italic letters lean if the font has none of its own.
    float slant() const noexcept { return slant_; }
    const FontMetrics &metrics() const noexcept { return metrics_; }
    bool covers(char32_t character) const;
    bool covers_ascii() const noexcept { return covers_ascii_; }

  private:
    void choose_axes();
    void measure();

    std::uint32_t id_;
    std::shared_ptr<FontFile> file_;
    float size_;
    float slant_;
    mutable HarfBuzzPointer<hb_font_t> font_;
    std::vector<float> axes_;
    FontMetrics metrics_;
    bool covers_ascii_ = false;
};

// What is known about one family list, weight and slant.
class FontFamily;

// Finds fonts for styles and characters, and keeps them open while they are used.
class FontBook {
  public:
    FontBook();
    ~FontBook();

    // False if this computer has no usable font at all.
    bool ready();
    // Stays valid until shrink() or forget().
    FontFamily &family(std::string_view names, int weight, bool italic);
    std::shared_ptr<const Font> primary(FontFamily &family, float size);
    // A font that has the character, or nothing.
    std::shared_ptr<const Font> fallback(FontFamily &family, float size, char32_t character,
                                         hb_script_t script, std::string_view language);
    std::shared_ptr<const Font> emoji(float size);

    // Ends the search for fonts for now. The next unknown character starts it again.
    void finish_search() noexcept { finder_.pause(); }
    // Has to be called before fonts are used, with the time in milliseconds. Closes
    // those whose file was written to. The next text opens them again.
    void check_files(std::uint64_t now) noexcept;
    // Goes up when check_files() has closed something. That can also happen while
    // fonts are used, after waiting for Fontconfig. Then the text has to start again.
    std::uint32_t changes() const noexcept { return changes_; }
    // Calls outdated from the loop when texts have to be made again, because a font
    // has changed or can be used again, or because Fontconfig has answered late.
    void watch(Loop &loop, std::function<void()> outdated);
    void stop_watching() noexcept;
    // Closes fonts nobody uses, and frees most of those that no new text used
    // since the last call.
    void shrink() noexcept;
    // Looks for fonts again from the start.
    void forget() noexcept;

  private:
    struct Slot {
        FontSource source;
        std::weak_ptr<FontFile> file;
        // When a file that is not a font was changed last. It gets another chance
        // after the next change.
        std::optional<std::int64_t> broken;
        bool waiting = false; // it could not be opened, but not because of the file
    };

    FontFamily &any_family(); // for when nothing else is found
    std::uint32_t slot(const FontSource &source);
    std::shared_ptr<FontFile> file(std::uint32_t slot);
    bool waiting(std::uint32_t slot) const {
        return slot != FontRange::none && slots_[slot].waiting;
    }
    std::shared_ptr<const Font> font(std::uint32_t slot, float size);
    // Nothing if Fontconfig has no answer yet.
    std::optional<std::uint32_t> first_usable(const FontQuery &query, bool colored);
    std::optional<std::uint32_t> first_usable(const FontFamily &family);
    void choose_primary(FontFamily &family);
    void tell();

    FontFinder finder_;
    std::vector<Slot> slots_;
    std::vector<std::unique_ptr<FontFamily>> families_;
    struct Sized {
        std::uint32_t slot;
        std::shared_ptr<const Font> font;
        std::uint32_t used;
    };
    std::vector<Sized> fonts_;
    std::uint32_t clock_ = 0, last_shrink_ = 0;
    std::optional<std::uint32_t> emoji_font_;
    std::vector<std::weak_ptr<FontFile>> files_; // all that are open
    std::uint64_t checked_ = 0;
    std::uint32_t changes_ = 0;
    Loop *loop_ = nullptr;
    std::shared_ptr<std::function<void()>> outdated_; // null if nobody wants to know
    bool telling_ = false;
};

// The user's language from the environment, such as "pt-br". Empty if unknown.
const std::string &user_language();
// The language to assume for a script: the user's if it is written in it.
std::string_view language_of(hb_script_t script);

} // namespace minnow::text
