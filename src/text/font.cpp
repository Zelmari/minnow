#include "text/font.hpp"

#include "base/short_text.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <utility>

#include <fcntl.h>
#include <hb-ot.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace minnow::text {

namespace {

constexpr std::uint32_t no_font = FontRange::none;
// Fonts at different sizes that stay open although nothing uses them.
constexpr std::size_t most_idle_fonts = 32;
constexpr std::size_t most_idle_families = 32;
// Without any font there is nothing to show, so the first search may take long. All
// others hold up a shell that is in use. Usual ones take less than 10 ms.
constexpr int first_search_ms = 60'000, search_ms = 2'000;

float pixels(hb_position_t value) {
    return static_cast<float>(value) * Font::unit;
}

std::int64_t nanoseconds(const struct statx_timestamp &time) {
    return time.tv_sec * 1'000'000'000 + time.tv_nsec;
}

// When the file was changed last, in whatever way. 0 if it does not exist.
std::int64_t last_change(const std::string &path) {
    struct statx info{};
    return statx(AT_FDCWD, path.c_str(), AT_STATX_DONT_SYNC, STATX_CTIME, &info) == 0
               ? nanoseconds(info.stx_ctime)
               : 0;
}

} // namespace

std::uint64_t coarse_time() noexcept {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC_COARSE, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1000 +
           static_cast<std::uint64_t>(now.tv_nsec) / 1'000'000;
}

std::shared_ptr<FontFile> FontFile::open(FontSource source, bool *passing) {
    const auto failed = [&] {
        if (passing != nullptr)
            *passing = errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == EAGAIN ||
                       errno == EINTR;
        return nullptr;
    };
    std::shared_ptr<FontFile> file(new FontFile(std::move(source)));
    file->fd_.reset(::open(file->source_.path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (!file->fd_)
        return failed();
    struct statx info{};
    if (statx(file->fd_.get(), "", AT_EMPTY_PATH, STATX_BASIC_STATS, &info) != 0 ||
        !S_ISREG(info.stx_mode) || info.stx_size == 0)
        return nullptr;
    const auto size = static_cast<std::size_t>(info.stx_size);
    void *const data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, file->fd_.get(), 0);
    if (data == MAP_FAILED)
        return failed();
    file->data_ = {static_cast<const std::byte *>(data), size};
    file->written_ = nanoseconds(info.stx_mtime);
    file->changed_ = nanoseconds(info.stx_ctime);
    auto *const face = file->face();
    if (hb_face_get_glyph_count(face) == 0)
        return nullptr;
    file->tinted_ = file->source_.colored &&
                    (hb_ot_color_has_paint(face) != 0 || hb_ot_color_has_layers(face) != 0);
    return file;
}

bool FontFile::check() noexcept {
    struct statx info{};
    // The file is open, so not even a network drive that is gone makes this wait.
    if (intact_ &&
        statx(fd_.get(), "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC, STATX_BASIC_STATS, &info) == 0)
        // A package manager puts a new file in place of the old one, which nobody
        // can write to from then on.
        intact_ = info.stx_size == data_.size() && nanoseconds(info.stx_mtime) == written_ &&
                  (nanoseconds(info.stx_ctime) == changed_ || info.stx_nlink == 0);
    return intact_;
}

hb_face_t *FontFile::face() const {
    if (!face_) {
        const HarfBuzzPointer<hb_blob_t> blob(hb_blob_create(
            reinterpret_cast<const char *>(data_.data()), static_cast<unsigned>(data_.size()),
            HB_MEMORY_MODE_READONLY, nullptr, nullptr));
        face_.reset(hb_face_create(blob.get(), source_.index));
    }
    return face_.get();
}

FontFile::~FontFile() {
    face_.reset();
    if (!data_.empty())
        munmap(const_cast<std::byte *>(data_.data()), data_.size());
}

void FontFile::rest() const noexcept {
    face_.reset();
    madvise(const_cast<std::byte *>(data_.data()), data_.size(), MADV_DONTNEED);
}

Font::Font(std::shared_ptr<FontFile> file, float size)
    : file_(std::move(file)), size_(size), slant_(file_->source().slant) {
    static std::uint32_t last_id = 0;
    id_ = ++last_id;
    choose_axes();
    measure();
    covers_ascii_ = true;
    for (char32_t c = ' '; c <= '~' && covers_ascii_; ++c)
        covers_ascii_ = covers(c);
}

hb_font_t *Font::shaper() const {
    if (!file_->intact())
        return hb_font_get_empty();
    if (!font_) {
        font_.reset(hb_font_create(file_->face()));
        // FreeType counts sizes in 1/64 of a pixel, and both have to agree.
        const auto scale = static_cast<int>(std::lround(size_ * 64)) * 16;
        hb_font_set_scale(font_.get(), scale, scale);
        if (!axes_.empty())
            hb_font_set_var_coords_design(font_.get(), axes_.data(),
                                          static_cast<unsigned>(axes_.size()));
        if (slant_ != 0)
            hb_font_set_synthetic_slant(font_.get(), slant_);
        if (file_->source().embolden)
            hb_font_set_synthetic_bold(font_.get(), 1.0F / 24, 1.0F / 24, 1);
    }
    return font_.get();
}

void Font::choose_axes() {
    auto *const face = file_->face();
    auto count = hb_ot_var_get_axis_count(face);
    if (count == 0)
        return;
    const auto &source = file_->source();
    std::vector<hb_ot_var_axis_info_t> infos(count);
    hb_ot_var_get_axis_infos(face, 0, &count, infos.data());
    infos.resize(count);
    axes_.reserve(count);
    for (const auto &info : infos)
        axes_.push_back(info.default_value);
    if (source.instance > 0) {
        auto length = count;
        hb_ot_var_named_instance_get_design_coords(face, source.instance - 1, &length,
                                                   axes_.data());
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto &info = infos[i];
        const auto set = [&](float value) {
            axes_[i] = std::clamp(value, info.min_value, info.max_value);
        };
        // Like CSS, letters get the shapes made for their size.
        if (info.tag == HB_OT_TAG_VAR_AXIS_OPTICAL_SIZE)
            set(size_);
        for (const auto &variation : source.variations)
            if (variation.tag == info.tag && info.tag != HB_OT_TAG_VAR_AXIS_OPTICAL_SIZE)
                set(variation.value);
        // A real italic looks better than leaning letters.
        if (slant_ == 0)
            continue;
        if (info.tag == HB_OT_TAG_VAR_AXIS_ITALIC && info.max_value > 0) {
            set(1);
            slant_ = 0;
        } else if (info.tag == HB_OT_TAG_VAR_AXIS_SLANT && info.min_value < 0) {
            set(-12);
            slant_ = 0;
        }
    }
}

void Font::measure() {
    auto *const font = shaper();
    hb_font_extents_t extents{};
    hb_font_get_h_extents(font, &extents);
    metrics_.ascent = std::round(std::clamp(pixels(extents.ascender), 0.0F, 4 * size_));
    metrics_.descent = std::round(std::clamp(-pixels(extents.descender), 0.0F, 4 * size_));
    metrics_.gap = std::round(std::clamp(pixels(extents.line_gap), 0.0F, size_));
    if (metrics_.ascent + metrics_.descent < 1) {
        metrics_.ascent = std::round(size_ * 0.8F);
        metrics_.descent = std::max(1.0F, std::round(size_ * 0.2F));
    }
    hb_codepoint_t glyph = 0;
    metrics_.space = hb_font_get_nominal_glyph(font, ' ', &glyph) != 0
                         ? pixels(hb_font_get_glyph_h_advance(font, glyph))
                         : size_ / 4;
    const auto metric = [&](hb_ot_metrics_tag_t tag) {
        hb_position_t value = 0;
        hb_ot_metrics_get_position_with_fallback(font, tag, &value);
        return std::clamp(pixels(value), -4 * size_, 4 * size_);
    };
    const auto thickness = [&](hb_ot_metrics_tag_t tag) {
        return std::clamp(std::round(metric(tag)), 1.0F, std::max(1.0F, size_ / 4));
    };
    metrics_.underline_size = thickness(HB_OT_METRICS_TAG_UNDERLINE_SIZE);
    metrics_.underline = std::max(1.0F, std::round(-metric(HB_OT_METRICS_TAG_UNDERLINE_OFFSET)));
    metrics_.strikethrough_size = thickness(HB_OT_METRICS_TAG_STRIKEOUT_SIZE);
    metrics_.strikethrough = -std::round(metric(HB_OT_METRICS_TAG_STRIKEOUT_OFFSET));
}

bool Font::covers(char32_t character) const {
    hb_codepoint_t glyph = 0;
    return hb_font_get_nominal_glyph(shaper(), character, &glyph) != 0;
}

class FontFamily {
  public:
    std::string names;
    int weight = 400;
    bool italic = false;
    std::uint32_t primary = no_font;
    bool undecided = false; // primary is only for now, Fontconfig has not answered yet
    // Takes its place while its file cannot be read.
    std::optional<std::uint32_t> substitute;
    // Sorted by language, then by character.
    struct Range {
        std::uint32_t language; // a hash; only Chinese, Japanese and Korean differ
        char32_t begin, end;
        std::uint32_t slot;
    };
    std::vector<Range> ranges;
    std::uint32_t used = 0;
};

FontBook::FontBook() : finder_(first_search_ms) {}
FontBook::~FontBook() = default;

std::uint32_t FontBook::slot(const FontSource &source) {
    const auto place = std::ranges::find(slots_, source, &Slot::source) - slots_.begin();
    if (std::cmp_equal(place, slots_.size()))
        slots_.push_back({source, {}, {}});
    return static_cast<std::uint32_t>(place);
}

std::shared_ptr<FontFile> FontBook::file(std::uint32_t slot) {
    if (slot == no_font)
        return nullptr;
    auto &known = slots_[slot];
    if (auto file = known.file.lock(); file && file->intact())
        return file;
    const auto change = last_change(known.source.path);
    if (known.broken == change)
        return nullptr;
    const bool failed_before = known.broken || known.waiting;
    known.broken.reset();
    known.waiting = false;
    auto file = FontFile::open(known.source, &known.waiting);
    known.file = file;
    if (file) {
        files_.push_back(file);
        if (failed_before)
            tell();
    } else if (!known.waiting) {
        known.broken = change;
    }
    return file;
}

void FontBook::check_files(std::uint64_t now) noexcept {
    if (now == checked_)
        return;
    checked_ = now;
    bool changed = false;
    std::erase_if(files_, [&](const std::weak_ptr<FontFile> &known) {
        const auto file = known.lock();
        if (file && file->check())
            return false;
        changed = changed || file;
        return true;
    });
    if (!changed)
        return;
    ++changes_;
    tell();
    std::erase_if(fonts_, [](const Sized &sized) { return !sized.font->file()->intact(); });
}

void FontBook::watch(Loop &loop, std::function<void()> outdated) {
    loop_ = &loop;
    outdated_ = std::make_shared<std::function<void()>>(std::move(outdated));
    telling_ = false;
    finder_.watch(loop, [this] { tell(); });
}

void FontBook::stop_watching() noexcept {
    finder_.stop_watching();
    outdated_.reset();
}

void FontBook::tell() {
    if (!outdated_ || std::exchange(telling_, true))
        return;
    // Later, because this can come in the middle of drawing.
    loop_->defer([this, weak = std::weak_ptr(outdated_)] {
        if (const auto outdated = weak.lock()) {
            telling_ = false;
            (*outdated)();
        }
    });
}

std::shared_ptr<const Font> FontBook::font(std::uint32_t slot, float size) {
    ++clock_;
    for (auto &sized : fonts_)
        if (sized.slot == slot && sized.font->size() == size) {
            sized.used = clock_;
            return sized.font;
        }
    auto opened = file(slot);
    if (!opened)
        return nullptr;
    if (fonts_.size() >= most_idle_fonts) {
        const auto idle = [](const Sized &sized) { return sized.font.use_count() == 1; };
        auto oldest = fonts_.end();
        for (auto it = fonts_.begin(); it != fonts_.end(); ++it)
            if (idle(*it) && (oldest == fonts_.end() || it->used < oldest->used))
                oldest = it;
        if (oldest != fonts_.end())
            fonts_.erase(oldest);
    }
    fonts_.push_back({slot, std::make_shared<const Font>(std::move(opened), size), clock_});
    return fonts_.back().font;
}

std::optional<std::uint32_t> FontBook::first_usable(const FontQuery &query, bool colored) {
    const auto sources = finder_.match(query);
    check_files(coarse_time());
    if (finder_.busy())
        return std::nullopt;
    for (const auto &source : sources) {
        if (colored && !source.colored)
            continue;
        const auto place = slot(source);
        if (file(place) || waiting(place))
            return place;
    }
    return no_font;
}

std::optional<std::uint32_t> FontBook::first_usable(const FontFamily &family) {
    return first_usable(
        {.family = family.names, .language = {}, .weight = family.weight, .italic = family.italic},
        false);
}

void FontBook::choose_primary(FontFamily &family) {
    const auto found = first_usable(family);
    family.undecided = !found;
    family.primary = found.value_or(no_font);
    if (family.primary == no_font &&
        (family.names != "sans-serif" || family.weight != 400 || family.italic))
        family.primary = any_family().primary;
}

FontFamily &FontBook::any_family() {
    return family("sans-serif", 400, false);
}

bool FontBook::ready() {
    return any_family().primary != no_font;
}

FontFamily &FontBook::family(std::string_view names, int weight, bool italic) {
    ++clock_;
    for (const auto &known : families_)
        if (known->weight == weight && known->italic == italic && known->names == names) {
            known->used = clock_;
            if (known->undecided)
                choose_primary(*known);
            return *known;
        }
    auto added = std::make_unique<FontFamily>();
    added->names = names;
    added->weight = weight;
    added->italic = italic;
    added->used = clock_;
    choose_primary(*added);
    families_.push_back(std::move(added));
    finder_.set_timeout(search_ms);
    return *families_.back();
}

std::shared_ptr<const Font> FontBook::primary(FontFamily &family, float size) {
    if (auto found = font(family.primary, size))
        return found;
    if (waiting(family.primary))
        return font(any_family().primary, size);
    if (!family.substitute)
        family.substitute = first_usable(family);
    auto found = font(family.substitute.value_or(no_font), size);
    return found ? found : font(any_family().primary, size);
}

std::shared_ptr<const Font> FontBook::emoji(float size) {
    if (!emoji_font_)
        emoji_font_ = first_usable({.family = "emoji", .language = "und-zsye"}, true);
    return font(emoji_font_.value_or(no_font), size);
}

std::shared_ptr<const Font> FontBook::fallback(FontFamily &family, float size, char32_t character,
                                               hb_script_t script, std::string_view language) {
    // Only Chinese characters look different from language to language.
    std::uint32_t key = 0;
    if (script == HB_SCRIPT_HAN)
        for (const char c : language.substr(0, 5))
            key = key * 31 + static_cast<unsigned char>(c);
    const auto before = [](const FontFamily::Range &range, std::pair<std::uint32_t, char32_t> at) {
        return std::pair(range.language, range.end - 1) < at;
    };
    auto place = std::lower_bound(family.ranges.begin(), family.ranges.end(),
                                  std::pair(key, character), before);
    if (place == family.ranges.end() || place->language != key || place->begin > character) {
        const auto answer = finder_.cover({.family = family.names,
                                           .language = language,
                                           .weight = family.weight,
                                           .italic = family.italic},
                                          character);
        check_files(coarse_time());
        if (answer.ranges.empty())
            return nullptr;
        // Keep what was known before, so that a character never changes its font.
        const char32_t next_begin =
            place != family.ranges.end() && place->language == key ? place->begin : 0x110000;
        const char32_t last_end =
            place != family.ranges.begin() && (place - 1)->language == key ? (place - 1)->end : 0;
        std::vector<FontFamily::Range> added;
        for (const auto &range : answer.ranges) {
            const auto begin = std::max(range.begin, last_end);
            const auto end = std::min(range.end, next_begin);
            if (begin < end)
                added.push_back(
                    {key, begin, end,
                     range.font == FontRange::none ? no_font : slot(answer.fonts[range.font])});
        }
        family.ranges.insert(place, added.begin(), added.end());
        place = std::lower_bound(family.ranges.begin(), family.ranges.end(),
                                 std::pair(key, character), before);
    }
    return place == family.ranges.end() ? nullptr : font(place->slot, size);
}

void FontBook::shrink() noexcept {
    finder_.rest();
    std::erase_if(fonts_, [](const Sized &sized) { return sized.font.use_count() == 1; });
    fonts_.shrink_to_fit();
    for (const auto &sized : fonts_)
        if (sized.used <= last_shrink_)
            sized.font->rest();
    for (const auto &sized : fonts_) {
        const auto &file = sized.font->file();
        if (std::ranges::none_of(fonts_, [&](const Sized &other) {
                return other.font->file() == file && other.used > last_shrink_;
            }))
            file->rest();
    }
    // Finding the fonts for a style again takes long, so a few are kept.
    if (families_.size() > most_idle_families)
        std::erase_if(families_, [&](const auto &family) { return family->used <= last_shrink_; });
    last_shrink_ = clock_;
}

void FontBook::forget() noexcept {
    finder_.close();
    finder_.set_timeout(first_search_ms);
    fonts_.clear();
    families_.clear();
    slots_.clear();
    emoji_font_.reset();
}

const std::string &user_language() {
    static const std::string language = [] {
        for (const char *name : {"LC_ALL", "LC_CTYPE", "LANG"}) {
            const char *value = std::getenv(name);
            if (value == nullptr || *value == '\0')
                continue;
            std::string text(value);
            text.resize(std::min(text.find_first_of(".@"), text.size()));
            if (text == "C" || text == "POSIX")
                break;
            for (char &c : text)
                c = c == '_' ? '-' : static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
            return text;
        }
        return std::string();
    }();
    return language;
}

std::string_view language_of(hb_script_t script) {
    // Languages by script, the most common one first.
    struct Entry {
        hb_script_t script;
        ShortText<32> languages;
    };
    static constexpr auto entries = std::to_array<Entry>({
        {HB_SCRIPT_ARABIC, "ar fa ur ps sd ug ku ckb pa-pk"},
        {HB_SCRIPT_ARMENIAN, "hy"},
        {HB_SCRIPT_BENGALI, "bn as"},
        {HB_SCRIPT_BOPOMOFO, "zh-tw"},
        {HB_SCRIPT_CYRILLIC, "ru uk bg sr mk be kk ky mn tg tt"},
        {HB_SCRIPT_DEVANAGARI, "hi mr ne sa"},
        {HB_SCRIPT_ETHIOPIC, "am ti"},
        {HB_SCRIPT_GEORGIAN, "ka"},
        {HB_SCRIPT_GREEK, "el"},
        {HB_SCRIPT_GUJARATI, "gu"},
        {HB_SCRIPT_GURMUKHI, "pa"},
        {HB_SCRIPT_HANGUL, "ko"},
        {HB_SCRIPT_HEBREW, "he yi"},
        {HB_SCRIPT_HIRAGANA, "ja"},
        {HB_SCRIPT_KANNADA, "kn"},
        {HB_SCRIPT_KATAKANA, "ja"},
        {HB_SCRIPT_KHMER, "km"},
        {HB_SCRIPT_LAO, "lo"},
        {HB_SCRIPT_MALAYALAM, "ml"},
        {HB_SCRIPT_MONGOLIAN, "mn"},
        {HB_SCRIPT_MYANMAR, "my"},
        {HB_SCRIPT_ORIYA, "or"},
        {HB_SCRIPT_SINHALA, "si"},
        {HB_SCRIPT_SYRIAC, "syr"},
        {HB_SCRIPT_TAMIL, "ta"},
        {HB_SCRIPT_TELUGU, "te"},
        {HB_SCRIPT_THAANA, "dv"},
        {HB_SCRIPT_THAI, "th"},
        {HB_SCRIPT_TIBETAN, "bo dz"},
    });
    const std::string_view user = user_language();
    const auto found = std::ranges::find(entries, script, &Entry::script);
    if (found == entries.end())
        return user;
    const auto main_part = user.substr(0, user.find('-'));
    const std::string_view languages = found->languages;
    auto rest = languages;
    while (!rest.empty()) {
        const auto name = rest.substr(0, rest.find(' '));
        if (!user.empty() && (name == user || name == main_part))
            return user;
        rest.remove_prefix(std::min(name.size() + 1, rest.size()));
    }
    return languages.substr(0, languages.find(' '));
}

} // namespace minnow::text
