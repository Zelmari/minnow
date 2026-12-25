#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <sys/types.h>

// Finds font files with Fontconfig.
//
// Fontconfig takes about 2.5 MiB while it is loaded and leaves 0.5 MiB behind
// when it is unloaded again. So it runs in a child process that answers
// questions until close(). Only the short answers stay in Minnow.
namespace minnow::text {

struct Variation {
    std::uint32_t tag = 0;
    float value = 0;
    bool operator==(const Variation &) const = default;
};

struct FontSource {
    std::string path;
    std::uint32_t index = 0;           // the font in a collection
    std::uint32_t instance = 0;        // 0, or 1 + the number of a named instance
    std::vector<Variation> variations; // of a variable font
    bool embolden = false;             // there is no bold one, so make it bolder
    float slant = 0;                   // the same for italic
    bool colored = false;
    bool operator==(const FontSource &) const = default;
};

struct FontQuery {
    std::string_view family;   // "Inter, sans-serif"
    std::string_view language; // "ar"; empty for the user's own
    int weight = 400;
    bool italic = false;
};

// Which font shows the characters from begin to before end.
struct FontRange {
    static constexpr std::uint32_t none = ~std::uint32_t{0};
    char32_t begin = 0, end = 0;
    std::uint32_t font = none; // a place in FontAnswer::fonts
};

struct FontAnswer {
    std::vector<FontSource> fonts;
    std::vector<FontRange> ranges;
};

class FontFinder {
  public:
    // Fontconfig reads every font once after fonts were installed, which can take
    // long with thousands of them. After the timeout there is no answer.
    explicit FontFinder(int timeout_ms = 60'000) : timeout_ms_(timeout_ms) {}
    ~FontFinder() { close(); }
    FontFinder(const FontFinder &) = delete;
    FontFinder &operator=(const FontFinder &) = delete;

    // The best fonts for a query, best first. Empty if there are none, or if
    // Fontconfig is missing or does not answer.
    std::vector<FontSource> match(const FontQuery &query);
    // The fonts for a character and for those around it in the same script, so
    // that a text needs one question and not one for each character. The ranges
    // have no gaps and always include the character.
    FontAnswer cover(const FontQuery &query, char32_t character);
    // Ends the child process. The next question starts it again.
    void close() noexcept;

  private:
    bool start();
    std::string ask(std::string_view request);

    int timeout_ms_;
    int socket_ = -1;
    pid_t child_ = -1;
};

// The characters around one that have the same script or none.
struct CharacterRange {
    char32_t begin, end;
};
CharacterRange script_range(char32_t character) noexcept;

} // namespace minnow::text
