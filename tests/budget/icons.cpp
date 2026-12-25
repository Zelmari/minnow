// What a cache with 40 icons costs. Uses icons of its own, or those on the
// command line: icons THEME SIZE NAME...
// Reports times and memory. With its own icons, it then stays idle until it is
// stopped, so that tools/measure can watch it.

#include "base/loop.hpp"
#include "image/cache.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <malloc.h>
#include <string>
#include <vector>

namespace {

using namespace minnow;
using Clock = std::chrono::steady_clock;

int private_kib() {
    int total = 0;
    if (std::FILE *file = std::fopen("/proc/self/smaps_rollup", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), file) != nullptr) {
            int value = 0;
            if (std::sscanf(line, "Private_Clean: %d", &value) == 1 ||
                std::sscanf(line, "Private_Dirty: %d", &value) == 1) {
                total += value;
            }
        }
        std::fclose(file);
    }
    return total;
}

void write_icons(const std::string &folder, std::vector<std::string> &names) {
    for (int i = 0; i < 40; ++i) {
        names.push_back(folder + "/icon-" + std::to_string(i) + ".svg");
        if (std::FILE *file = std::fopen(names.back().c_str(), "w")) {
            std::fprintf(file,
                         "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'>"
                         "<circle cx='12' cy='12' r='%d' fill='#%02x80ff'/></svg>",
                         i % 12 + 1, i * 6);
            std::fclose(file);
        }
    }
}

class Program {
  public:
    explicit Program(Loop &loop) : loop_(loop), cache_(loop, {.helper = MINNOW_IMAGE}) {}

    // Returns the milliseconds until everything is there.
    double load(const std::vector<std::string> &names, int size) {
        const auto start = Clock::now();
        for (const auto &name : names) {
            handles_.push_back(cache_.request({.source = name, .width = size}, [] {}));
        }
        const auto loading = [this] {
            for (const auto &handle : handles_) {
                if (handle.state() == image::State::loading) {
                    return true;
                }
            }
            return false;
        };
        while (loading()) {
            loop_.turn();
        }
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }
    void drop() { handles_.clear(); }
    int broken() const {
        int count = 0;
        for (const auto &handle : handles_) {
            count += handle.state() == image::State::ready ? 0 : 1;
            if (handle.state() == image::State::failed) {
                std::fprintf(stderr, "%s\n", handle.error().c_str());
            }
        }
        return count;
    }
    image::Cache &cache() { return cache_; }

  private:
    Loop &loop_;
    image::Cache cache_;
    std::vector<image::Handle> handles_;
};

} // namespace

int main(int argc, char **argv) {
    auto loop = Loop::create();
    if (!loop) {
        return EXIT_FAILURE;
    }
    const auto signals = Signals::create(**loop, {SIGTERM, SIGINT}, [&](int) { (*loop)->quit(); });
    std::string folder = "/tmp/minnow-icons-XXXXXX";
    if (mkdtemp(folder.data()) == nullptr) {
        return EXIT_FAILURE;
    }
    std::vector<std::string> names;
    const bool own = argc <= 3;
    const int size = own ? 24 : std::atoi(argv[2]);
    if (own) {
        write_icons(folder, names);
    } else {
        names.assign(argv + 3, argv + argc);
    }
    setenv("XDG_CACHE_HOME", folder.c_str(), 1);
    int broken = 0;
    {
        Program program(**loop);
        const auto wait_for_helper = [&] {
            while (program.cache().usage().helper_running) {
                (*loop)->turn();
            }
        };
        if (!own) {
            program.cache().set_icon_theme(argv[1]);
        }
        const auto count = names.size();
        const int before = private_kib();
        std::fprintf(stderr, "%zu icons, first time: %.1f ms\n", count, program.load(names, size));
        const int loaded = private_kib();
        broken = program.broken();
        std::fprintf(stderr, "not shown: %d\n", broken);
        std::fprintf(stderr, "again, from memory: %.2f ms\n", program.load(names, size));
        wait_for_helper();
        std::fprintf(stderr, "memory: %d KiB, %.1f KiB for each icon\n", loaded - before,
                     static_cast<double>(loaded - before) / static_cast<double>(count));
        program.drop();
        program.cache().shrink();
        malloc_trim(0);
        std::fprintf(stderr, "memory after shrink(): %d KiB\n", private_kib() - before);
        std::fprintf(stderr, "with a new helper, from disk: %.1f ms\n", program.load(names, size));
        wait_for_helper();
        std::fprintf(stderr, "no helper left\n");
        if (own) {
            (*loop)->run();
        }
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    return own && broken != 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
