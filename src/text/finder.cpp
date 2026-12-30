#include "text/finder.hpp"
#include "base/pidfd.hpp"

#include "base/fd.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include <dlfcn.h>
#include <fontconfig/fontconfig.h>
#include <hb.h>
#include <poll.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow::text {

namespace {

constexpr std::uint32_t largest_message = 16U << 20;
constexpr std::size_t most_matches = 4;
constexpr std::chrono::seconds longest_work{60};
constexpr std::chrono::seconds while_asked_often{2};
constexpr int message_timeout_ms = 1000; // for the rest of an answer that has begun
constexpr int kill_timeout_ms = 1000;    // usually it takes less than one

class Writer {
  public:
    template <typename T> void number(T value) {
        static_assert(std::is_trivially_copyable_v<T>);
        data_.append(reinterpret_cast<const char *>(&value), sizeof value);
    }
    void string(std::string_view value) {
        number(static_cast<std::uint32_t>(value.size()));
        data_ += value;
    }
    std::string take() { return std::move(data_); }

  private:
    std::string data_;
};

class Reader {
  public:
    explicit Reader(std::string_view data) : data_(data) {}
    template <typename T> T number() {
        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        if (data_.size() < sizeof value) {
            data_ = {};
            return value;
        }
        std::memcpy(&value, data_.data(), sizeof value);
        data_.remove_prefix(sizeof value);
        return value;
    }
    std::string_view string() {
        const auto size = std::min<std::size_t>(number<std::uint32_t>(), data_.size());
        const auto value = data_.substr(0, size);
        data_.remove_prefix(size);
        return value;
    }
    bool empty() const { return data_.empty(); }

  private:
    std::string_view data_;
};

bool send_all(int socket, const char *data, std::size_t size) {
    while (size > 0) {
        const auto sent = send(socket, data, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR)
            continue;
        if (sent <= 0)
            return false;
        data += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return true;
}

bool wait_for_data(int socket, int timeout_ms) {
    while (true) {
        pollfd ready{socket, POLLIN, 0};
        const int count = poll(&ready, 1, timeout_ms);
        if (count < 0 && errno == EINTR)
            continue;
        if (count == 0)
            errno = ETIMEDOUT;
        return count > 0;
    }
}

bool receive_all(int socket, char *data, std::size_t size, int timeout_ms) {
    while (size > 0) {
        if (!wait_for_data(socket, timeout_ms))
            return false;
        const auto received = recv(socket, data, size, 0);
        if (received < 0 && errno == EINTR)
            continue;
        if (received == 0)
            errno = ECONNRESET;
        if (received <= 0)
            return false;
        data += received;
        size -= static_cast<std::size_t>(received);
    }
    return true;
}

bool send_message(int socket, std::string_view message) {
    const auto size = static_cast<std::uint32_t>(message.size());
    return send_all(socket, reinterpret_cast<const char *>(&size), sizeof size) &&
           send_all(socket, message.data(), message.size());
}

std::optional<std::string> receive_message(int socket, int timeout_ms) {
    std::uint32_t size = 0;
    if (!receive_all(socket, reinterpret_cast<char *>(&size), sizeof size, timeout_ms) ||
        size > largest_message)
        return std::nullopt;
    std::string message(size, '\0');
    if (!receive_all(socket, message.data(), size, timeout_ms))
        return std::nullopt;
    return message;
}

// Everything below runs in the child process.

struct Fontconfig {
#define MINNOW_FONTCONFIG(name) decltype(&Fc##name) name = nullptr
    MINNOW_FONTCONFIG(InitLoadConfigAndFonts);
    MINNOW_FONTCONFIG(PatternCreate);
    MINNOW_FONTCONFIG(PatternDestroy);
    MINNOW_FONTCONFIG(PatternAddString);
    MINNOW_FONTCONFIG(PatternAddBool);
    MINNOW_FONTCONFIG(PatternAddDouble);
    MINNOW_FONTCONFIG(PatternAddInteger);
    MINNOW_FONTCONFIG(PatternGetString);
    MINNOW_FONTCONFIG(PatternGetInteger);
    MINNOW_FONTCONFIG(PatternGetBool);
    MINNOW_FONTCONFIG(PatternGetMatrix);
    MINNOW_FONTCONFIG(PatternGetCharSet);
    MINNOW_FONTCONFIG(ConfigSubstitute);
    MINNOW_FONTCONFIG(DefaultSubstitute);
    MINNOW_FONTCONFIG(FontSort);
    MINNOW_FONTCONFIG(FontSetDestroy);
    MINNOW_FONTCONFIG(FontRenderPrepare);
    MINNOW_FONTCONFIG(CharSetFirstPage);
    MINNOW_FONTCONFIG(CharSetNextPage);
    MINNOW_FONTCONFIG(WeightFromOpenTypeDouble);
#undef MINNOW_FONTCONFIG
    FcConfig *config = nullptr;

    bool load() {
        void *library = dlopen("libfontconfig.so.1", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr)
            return false;
        bool complete = true;
        const auto find = [&](auto &function, const char *name) {
            function =
                reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
            complete = complete && function != nullptr;
        };
#define MINNOW_FONTCONFIG(name) find(name, "Fc" #name)
        MINNOW_FONTCONFIG(InitLoadConfigAndFonts);
        MINNOW_FONTCONFIG(PatternCreate);
        MINNOW_FONTCONFIG(PatternDestroy);
        MINNOW_FONTCONFIG(PatternAddString);
        MINNOW_FONTCONFIG(PatternAddBool);
        MINNOW_FONTCONFIG(PatternAddDouble);
        MINNOW_FONTCONFIG(PatternAddInteger);
        MINNOW_FONTCONFIG(PatternGetString);
        MINNOW_FONTCONFIG(PatternGetInteger);
        MINNOW_FONTCONFIG(PatternGetBool);
        MINNOW_FONTCONFIG(PatternGetMatrix);
        MINNOW_FONTCONFIG(PatternGetCharSet);
        MINNOW_FONTCONFIG(ConfigSubstitute);
        MINNOW_FONTCONFIG(DefaultSubstitute);
        MINNOW_FONTCONFIG(FontSort);
        MINNOW_FONTCONFIG(FontSetDestroy);
        MINNOW_FONTCONFIG(FontRenderPrepare);
        MINNOW_FONTCONFIG(CharSetFirstPage);
        MINNOW_FONTCONFIG(CharSetNextPage);
        MINNOW_FONTCONFIG(WeightFromOpenTypeDouble);
#undef MINNOW_FONTCONFIG
        if (complete)
            config = InitLoadConfigAndFonts();
        return config != nullptr;
    }
};

const FcChar8 *fc_string(const std::string &text) {
    return reinterpret_cast<const FcChar8 *>(text.c_str());
}

// Adds each name of "Inter, 'Noto Sans', sans-serif".
void add_families(const Fontconfig &fc, FcPattern *pattern, std::string_view families) {
    while (!families.empty()) {
        const auto comma = families.find(',');
        auto name = families.substr(0, comma);
        families = comma == std::string_view::npos ? "" : families.substr(comma + 1);
        constexpr std::string_view around = " \t\n\"'";
        const auto first = name.find_first_not_of(around);
        if (first == std::string_view::npos)
            continue;
        name = name.substr(first, name.find_last_not_of(around) - first + 1);
        fc.PatternAddString(pattern, FC_FAMILY, fc_string(std::string(name)));
    }
}

class Answerer {
  public:
    explicit Answerer(const Fontconfig &fc) : fc_(fc) {}
    ~Answerer() {
        if (fonts_ != nullptr)
            fc_.FontSetDestroy(fonts_);
        if (pattern_ != nullptr)
            fc_.PatternDestroy(pattern_);
    }
    Answerer(const Answerer &) = delete;
    Answerer &operator=(const Answerer &) = delete;

    std::string answer(std::string_view request) {
        Reader reader(request);
        FontQuery query;
        query.family = reader.string();
        query.language = reader.string();
        query.weight = reader.number<int>();
        query.italic = reader.number<bool>();
        const auto character = reader.number<char32_t>();
        sort(query);
        if (character == 0)
            match();
        else
            cover(character);

        Writer writer;
        writer.number(static_cast<std::uint32_t>(sources_.size()));
        for (const auto &source : sources_) {
            writer.string(source.path);
            writer.number(source.index);
            writer.number(source.instance);
            writer.number(static_cast<std::uint32_t>(source.variations.size()));
            for (const auto &variation : source.variations)
                writer.number(variation);
            writer.number(source.embolden);
            writer.number(source.slant);
            writer.number(source.colored);
        }
        for (const auto &range : ranges_)
            writer.number(range);
        return writer.take();
    }

  private:
    void sort(const FontQuery &query) {
        pattern_ = fc_.PatternCreate();
        add_families(fc_, pattern_, query.family);
        fc_.PatternAddDouble(pattern_, FC_WEIGHT, fc_.WeightFromOpenTypeDouble(query.weight));
        fc_.PatternAddInteger(pattern_, FC_SLANT, query.italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        // Without this, Fontconfig rounds the weight of variable fonts to one with a name.
        fc_.PatternAddBool(pattern_, FC_VARIABLE, FcDontCare);
        if (!query.language.empty())
            fc_.PatternAddString(pattern_, FC_LANG, fc_string(std::string(query.language)));
        fc_.ConfigSubstitute(fc_.config, pattern_, FcMatchPattern);
        fc_.DefaultSubstitute(pattern_);
        FcResult result = FcResultMatch;
        fonts_ = fc_.FontSort(fc_.config, pattern_, FcFalse, nullptr, &result);
    }

    std::span<FcPattern *> fonts() const {
        return fonts_ == nullptr
                   ? std::span<FcPattern *>()
                   : std::span(fonts_->fonts, static_cast<std::size_t>(fonts_->nfont));
    }

    // HarfBuzz reads TrueType and OpenType fonts only.
    bool usable(FcPattern *font) const {
        FcChar8 *format = nullptr;
        if (fc_.PatternGetString(font, FC_FONTFORMAT, 0, &format) != FcResultMatch)
            return false;
        const std::string_view name(reinterpret_cast<const char *>(format));
        return name == "TrueType" || name == "CFF" || name == "CFF2";
    }

    bool colored(FcPattern *font) const {
        FcBool value = FcFalse;
        return fc_.PatternGetBool(font, FC_COLOR, 0, &value) == FcResultMatch && value == FcTrue;
    }

    void match() {
        for (auto *font : fonts()) {
            if (sources_.size() == most_matches)
                break;
            if (usable(font))
                add(font);
        }
    }

    // The first font that has a character shows it, as in Pango. Colored ones
    // come last, because emoji are looked up on their own.
    void cover(char32_t character) {
        const auto [begin, end] = script_range(character);
        std::vector<std::uint32_t> chosen(end - begin, FontRange::none);
        for (const bool want_color : {false, true}) {
            for (auto *font : fonts()) {
                FcCharSet *characters = nullptr;
                if (colored(font) != want_color || !usable(font) ||
                    fc_.PatternGetCharSet(font, FC_CHARSET, 0, &characters) != FcResultMatch)
                    continue;
                std::uint32_t source = FontRange::none;
                std::array<FcChar32, FC_CHARSET_MAP_SIZE> bits{};
                FcChar32 next = 0;
                for (auto page = fc_.CharSetFirstPage(characters, bits.data(), &next);
                     page != FC_CHARSET_DONE && page < end;
                     page = fc_.CharSetNextPage(characters, bits.data(), &next)) {
                    if (page + 256 <= begin)
                        continue;
                    for (std::uint32_t i = 0; i < 256; ++i) {
                        const auto at = page + i;
                        if (((bits[i / 32] >> (i % 32)) & 1U) == 0 || at < begin || at >= end ||
                            chosen[at - begin] != FontRange::none)
                            continue;
                        if (source == FontRange::none) {
                            source = add(font);
                            if (source == FontRange::none)
                                break;
                        }
                        chosen[at - begin] = source;
                    }
                }
            }
        }
        for (auto at = begin; at < end; ++at) {
            const auto font = chosen[at - begin];
            if (ranges_.empty() || ranges_.back().font != font)
                ranges_.push_back({at, at, font});
            ranges_.back().end = at + 1;
        }
    }

    std::uint32_t add(FcPattern *font) {
        // Applies the rules for one font, such as making it bold artificially.
        auto *ready = fc_.FontRenderPrepare(fc_.config, pattern_, font);
        if (ready == nullptr)
            return FontRange::none;
        FontSource source;
        FcChar8 *text = nullptr;
        int index = 0;
        if (fc_.PatternGetString(ready, FC_FILE, 0, &text) == FcResultMatch)
            source.path = reinterpret_cast<const char *>(text);
        if (fc_.PatternGetInteger(ready, FC_INDEX, 0, &index) == FcResultMatch) {
            source.index = static_cast<std::uint32_t>(index) & 0xffff;
            source.instance = (static_cast<std::uint32_t>(index) >> 16) & 0x7fff;
        }
        if (fc_.PatternGetString(ready, FC_FONT_VARIATIONS, 0, &text) == FcResultMatch)
            source.variations = variations(reinterpret_cast<const char *>(text));
        FcBool flag = FcFalse;
        source.embolden =
            fc_.PatternGetBool(ready, FC_EMBOLDEN, 0, &flag) == FcResultMatch && flag == FcTrue;
        FcMatrix *matrix = nullptr;
        if (fc_.PatternGetMatrix(ready, FC_MATRIX, 0, &matrix) == FcResultMatch && matrix->yy != 0)
            source.slant = static_cast<float>(matrix->xy / matrix->yy);
        source.colored = colored(font);
        fc_.PatternDestroy(ready);
        if (source.path.empty())
            return FontRange::none;
        sources_.push_back(std::move(source));
        return static_cast<std::uint32_t>(sources_.size() - 1);
    }

    // "wght=620,wdth=100"
    static std::vector<Variation> variations(std::string_view text) {
        std::vector<Variation> result;
        while (!text.empty()) {
            const auto part = std::string(text.substr(0, text.find(',')));
            text.remove_prefix(std::min(part.size() + 1, text.size()));
            hb_variation_t parsed{};
            if (hb_variation_from_string(part.c_str(), static_cast<int>(part.size()), &parsed) != 0)
                result.push_back({parsed.tag, parsed.value});
        }
        return result;
    }

    const Fontconfig &fc_;
    FcPattern *pattern_ = nullptr;
    FcFontSet *fonts_ = nullptr;
    std::vector<FontSource> sources_;
    std::vector<FontRange> ranges_;
};

[[noreturn]] void run_child(int socket, pid_t parent) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent)
        _exit(0);
    // The other files of this process must close when it closes them.
    dup2(socket, 3);
    close_range(4, ~0U, 0);
    // With too few files, Fontconfig would leave out fonts without an error.
    rlimit files{};
    if (getrlimit(RLIMIT_NOFILE, &files) == 0) {
        files.rlim_cur = files.rlim_max;
        setrlimit(RLIMIT_NOFILE, &files);
    }
    Fontconfig fc;
    if (!fc.load())
        _exit(1);
    while (const auto request = receive_message(3, -1))
        if (!send_message(3, Answerer(fc).answer(*request)))
            break;
    _exit(0);
}

std::string make_request(const FontQuery &query, char32_t character) {
    Writer writer;
    writer.string(query.family);
    writer.string(query.language);
    writer.number(query.weight);
    writer.number(query.italic);
    writer.number(character);
    return writer.take();
}

FontAnswer read_answer(std::string_view message) {
    FontAnswer answer;
    Reader reader(message);
    for (auto count = reader.number<std::uint32_t>(); count > 0 && !reader.empty(); --count) {
        FontSource source;
        source.path = reader.string();
        source.index = reader.number<std::uint32_t>();
        source.instance = reader.number<std::uint32_t>();
        for (auto left = reader.number<std::uint32_t>(); left > 0 && !reader.empty(); --left)
            source.variations.push_back(reader.number<Variation>());
        source.embolden = reader.number<bool>();
        source.slant = reader.number<float>();
        source.colored = reader.number<bool>();
        answer.fonts.push_back(std::move(source));
    }
    while (!reader.empty()) {
        auto range = reader.number<FontRange>();
        if (range.font >= answer.fonts.size())
            range.font = FontRange::none;
        answer.ranges.push_back(range);
    }
    return answer;
}

} // namespace

CharacterRange script_range(char32_t character) noexcept {
    constexpr char32_t farthest = 0x8000;
    auto *const unicode = hb_unicode_funcs_get_default();
    const auto script = [&](char32_t at) {
        const auto value = hb_unicode_script(unicode, at);
        return value == HB_SCRIPT_INHERITED || value == HB_SCRIPT_UNKNOWN ? HB_SCRIPT_COMMON
                                                                          : value;
    };
    character = std::min(character, char32_t{0x10ffff});
    const auto own = script(character);
    const auto belongs = [&](char32_t at) {
        const auto value = script(at);
        return value == own || value == HB_SCRIPT_COMMON;
    };
    char32_t begin = character, end = character + 1;
    while (begin > 0 && character - begin < farthest && belongs(begin - 1))
        --begin;
    while (end < 0x110000 && end - character < farthest && belongs(end))
        ++end;
    while (script(begin) != own)
        ++begin;
    while (script(end - 1) != own)
        --end;
    return {begin, end};
}

bool FontFinder::start() {
    if (socket_ >= 0)
        return true;
    // Too many files or processes may be a matter of moments too.
    busy_ = true;
    std::array<int, 2> sockets{};
    if (stuck() || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) != 0)
        return false;
    often_ = asked_ != Clock::time_point() && Clock::now() - asked_ < while_asked_often;
    const auto parent = getpid();
    child_ = fork();
    if (child_ == 0)
        run_child(sockets[1], parent);
    ::close(sockets[1]);
    socket_ = sockets[0];
    if (child_ < 0)
        end();
    busy_ = child_ < 0;
    return child_ > 0;
}

// Sets busy_ if there is no answer yet. If there will be none, the child is gone.
std::optional<std::string> FontFinder::receive(int timeout_ms) {
    if (wait_for_data(socket_, timeout_ms)) {
        if (auto answer = receive_message(socket_, message_timeout_ms))
            return answer;
    } else if (errno == ETIMEDOUT && (late_.empty() || Clock::now() < give_up_)) {
        busy_ = true;
        return std::nullopt;
    }
    end();
    return std::nullopt;
}

std::string FontFinder::ask(std::string_view request) {
    busy_ = false;
    // Something may have ended the child since the last question, such as the
    // kernel when memory ran out. Then a new one gets the question.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!start())
            return {};
        if (!late_.empty()) {
            auto answer = receive(0);
            if (busy_)
                return {};
            if (!answer)
                continue;
            keep_late_answer(std::move(*answer));
        }
        if (!answered_.empty() && answered_ == request) {
            answered_.clear();
            return std::exchange(answer_, {});
        }
        if (!send_message(socket_, request)) {
            end();
            continue;
        }
        asked_ = Clock::now();
        if (auto answer = receive(timeout_ms_))
            return std::move(*answer);
        if (busy_) {
            late_ = request;
            give_up_ = Clock::now() + longest_work;
            if (loop_ != nullptr)
                if (auto watch = loop_->watch(socket_, EPOLLIN,
                                              [this](std::uint32_t) { late_answer_ready(); }))
                    watch_ = std::move(*watch);
            return {};
        }
    }
    return {};
}

void FontFinder::keep_late_answer(std::string answer) {
    watch_ = {};
    answered_ = std::exchange(late_, {});
    answer_ = std::move(answer);
    if (loop_ != nullptr)
        found_();
}

void FontFinder::late_answer_ready() {
    busy_ = false;
    auto answer = receive(0);
    // If the child is gone instead, asking again could go wrong in the same way each
    // time, so that waits until a text needs it.
    if (answer)
        keep_late_answer(std::move(*answer));
}

void FontFinder::watch(Loop &loop, std::function<void()> found) {
    stop_watching();
    loop_ = &loop;
    found_ = std::move(found);
}

void FontFinder::stop_watching() noexcept {
    watch_ = {};
    loop_ = nullptr;
}

std::vector<FontSource> FontFinder::match(const FontQuery &query) {
    return read_answer(ask(make_request(query, 0))).fonts;
}

FontAnswer FontFinder::cover(const FontQuery &query, char32_t character) {
    auto answer = read_answer(ask(make_request(query, character)));
    if (answer.ranges.empty() && !busy_)
        answer.ranges.push_back({character, character + 1, FontRange::none});
    return answer;
}

void FontFinder::close() noexcept {
    end();
    answered_.clear();
    answer_ = {};
}

void FontFinder::end() noexcept {
    watch_ = {}; // before the socket is closed and its number used again
    if (socket_ >= 0)
        ::close(socket_);
    socket_ = -1;
    if (child_ > 0) {
        kill(child_, SIGKILL);
        const Fd ended(pidfd_open(child_, 0));
        if (ended)
            wait_for_data(ended.get(), kill_timeout_ms);
        stuck_ = child_;
    }
    stuck();
    child_ = -1;
    late_.clear();
}

bool FontFinder::stuck() noexcept {
    if (stuck_ > 0 && waitpid(stuck_, nullptr, WNOHANG) != 0)
        stuck_ = -1;
    return stuck_ > 0;
}

void FontFinder::rest() noexcept {
    stuck();
    if (child_ > 0 && (late_.empty() || Clock::now() >= give_up_))
        end();
}

void FontFinder::pause() noexcept {
    if (child_ > 0 && !(often_ && Clock::now() - asked_ < while_asked_often))
        rest();
}

} // namespace minnow::text
