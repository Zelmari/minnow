#pragma once

#include "base/loop.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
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
    // long with thousands of them, and it never ends if one is on a network drive
    // that is gone. After the timeout there is no answer, and busy() is true. The
    // child goes on for up to a minute. Until it is done, all other questions remain
    // without an answer too, but at once.
    explicit FontFinder(int timeout_ms = 60'000) : timeout_ms_(timeout_ms) {}
    void set_timeout(int timeout_ms) noexcept { timeout_ms_ = timeout_ms; }
    ~FontFinder() { close(); }
    FontFinder(const FontFinder &) = delete;
    FontFinder &operator=(const FontFinder &) = delete;

    // Whether the last question has no answer yet, so that it is worth asking again.
    bool busy() const noexcept { return busy_; }

    // The best fonts for a query, best first. Empty if there are none, or if
    // Fontconfig is missing or does not answer.
    std::vector<FontSource> match(const FontQuery &query);
    // The fonts for a character and for those around it in the same script, so
    // that a text needs one question and not one for each character. The ranges
    // have no gaps and always include the character. While busy there are none.
    FontAnswer cover(const FontQuery &query, char32_t character);
    // Calls found when an answer has come late, from the loop or while another question
    // is asked. The finder keeps the answer until the same question comes again.
    void watch(Loop &loop, std::function<void()> found);
    void stop_watching() noexcept;

    // Ends the child process. The next question starts it again, unless the kernel
    // does not let go of the old one, because a drive with fonts is gone. A new one
    // would get stuck as well, so until then the finder is busy.
    void close() noexcept;
    // The same, unless it still works on an answer.
    void rest() noexcept;
    // The same as rest(), unless questions keep coming, because the start takes about
    // 6 ms. Then a later call has to end it.
    void pause() noexcept;

  private:
    using Clock = std::chrono::steady_clock;

    bool start();
    bool stuck() noexcept;
    std::string ask(std::string_view request);
    std::optional<std::string> receive(int timeout_ms);
    void keep_late_answer(std::string answer);
    void late_answer_ready();
    void end() noexcept;

    int timeout_ms_;
    bool busy_ = false;
    std::string late_; // the question that the child still works on
    // The last question that was answered late.
    std::string answered_, answer_;
    Loop *loop_ = nullptr;
    std::function<void()> found_;
    Loop::Watch watch_; // only while an answer is late
    Clock::time_point give_up_;
    Clock::time_point asked_;
    bool often_ = false; // it was started again soon after the last question
    int socket_ = -1;
    pid_t child_ = -1;
    pid_t stuck_ = -1; // a child that was killed but is still there
};

// The characters around one that have the same script or none.
struct CharacterRange {
    char32_t begin, end;
};
CharacterRange script_range(char32_t character) noexcept;

} // namespace minnow::text
