// How much private memory text costs, step by step. Fails if a step takes more
// than was accepted. Lower the numbers when the code gets better.
//
// With the argument "wait" it shows some text and then does nothing until it is
// told to end, so that tools/measure can see whether anything keeps running.

#include "text/text.hpp"

#include <array>
#include <csignal>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace minnow;

// Glyphs only count here; nothing is drawn.
class NoCanvas final : public paint::Canvas {
    void push_clip(const paint::Rect &, const paint::Corners &) override {}
    void push_opacity(const paint::Rect &, float) override {}
    void pop() override {}
    void clear(const paint::Area &, paint::Color) override {}
    void box(const paint::Rect &, const paint::Corners &, const paint::Fill &) override {}
    void border(const paint::Rect &, const paint::Corners &, const paint::Border &) override {}
    void shadow(const paint::Rect &, const paint::Corners &, const paint::Shadow &) override {}
    void glyphs(std::span<const paint::PlacedGlyph>, paint::Color) override {}
    void image(const paint::Image &, const paint::Rect &, const paint::Corners &, float,
               const paint::Color *) override {}
    void line(std::span<const paint::Point>, float, paint::Color) override {}
    void area_below(std::span<const paint::Point>, float, const paint::Fill &) override {}
    void arc(paint::Point, float, float, float, float, bool, paint::Color) override {}
};

// Memory with data of its own. Pages of files, such as fonts, are left out. The
// kernel can drop them at any time, and other programs share them.
long own_kib() {
    long total = 0, value = 0;
    std::array<char, 256> line{};
    std::FILE *file = std::fopen("/proc/self/smaps_rollup", "r");
    if (file == nullptr)
        return 0;
    while (std::fgets(line.data(), line.size(), file) != nullptr)
        if (std::sscanf(line.data(), "Anonymous: %ld", &value) == 1)
            total += value;
    std::fclose(file);
    return total;
}

} // namespace

int main(int argc, char **) {
    NoCanvas canvas;
    std::vector<std::unique_ptr<text::Layout>> labels;
    const long start = own_kib();
    auto created = text::Engine::create();
    if (!created) {
        std::fprintf(stderr, "%s\n", created.error().message.c_str());
        return 1;
    }
    auto &engine = **created;
    const auto show = [&](std::initializer_list<std::string_view> texts) {
        for (const auto text : texts)
            labels.push_back(engine.layout(text, {}, {}));
        for (const auto &label : labels)
            label->draw(canvas, {0, 0}, {});
    };
    if (argc > 1) {
        show({"Thu 24 Dec  10:31", "漢字", "\U0001F389"});
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGTERM);
        sigprocmask(SIG_BLOCK, &signals, nullptr);
        int received = 0;
        return sigwait(&signals, &received);
    }
    bool passed = true;
    const auto report = [&](const char *what, long accepted) {
        const long cost = own_kib() - start;
        std::printf("%-44s %4ld KiB, accepted %4ld\n", what, cost, accepted);
        passed = passed && cost <= accepted;
    };

    show({"1", "2", "3", "4", "5", "main.cpp - editor", "Thu 24 Dec  10:31", "Volume 40%", "Wi-Fi",
          "82%", "Terminal", "Firefox"});
    report("a bar with 12 Latin labels", 370);
    engine.shrink();
    engine.shrink();
    report("  after a quiet while", 150);
    show({"Party \U0001F389"});
    report("one emoji", 385);
    show({"漢字かな交じり文 中文标题", "السلام عليكم ورحمة الله"});
    report("Chinese and Arabic", 660);
    engine.shrink();
    engine.shrink();
    report("  after a quiet while", 250);
    std::string long_text;
    while (long_text.size() < 4096)
        long_text += "Words and more words. ";
    engine.layout(long_text, {}, {.max_width = 300, .wrap = text::Wrap::word});
    engine.shrink();
    engine.shrink();
    report("  after a notification with 4096 letters", 260);
    return passed ? 0 : 1;
}
