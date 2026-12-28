#include "base/fd.hpp"
#include "files.hpp"
#include "image/program/disk_cache.hpp"
#include "support/mounting.hpp"

#include <algorithm>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <vector>

namespace minnow::image {
namespace {

DiskCache::Picture picture(int side, std::uint32_t color) {
    auto pixels = Pixels::create(side, side);
    std::ranges::fill(std::span(pixels->data(), pixels->size()), color);
    return {.pixels = std::move(*pixels), .natural_width = 5, .natural_height = 6, .flags = 1};
}

std::vector<std::filesystem::path> list(const std::string &folder) {
    std::vector<std::filesystem::path> files;
    for (const auto &entry : std::filesystem::directory_iterator(folder)) {
        files.push_back(entry.path());
    }
    return files;
}

class DiskCacheTest : public ::testing::Test {
  protected:
    TemporaryFolder files;
    std::string folder = files.path() + "/a/b";
};

TEST_F(DiskCacheTest, ReturnsWhatWasStored) {
    {
        DiskCache cache(folder);
        EXPECT_FALSE(cache.load("key"));
        cache.store("key", picture(24, 0xff123456));
    }
    const DiskCache cache(folder);
    const auto found = cache.load("key");
    ASSERT_TRUE(found);
    EXPECT_EQ(found->pixels.width(), 24);
    EXPECT_EQ(found->pixels.data()[24 * 24 - 1], 0xff123456U);
    EXPECT_EQ(found->natural_width, 5);
    EXPECT_EQ(found->natural_height, 6);
    EXPECT_EQ(found->flags, 1);
    EXPECT_FALSE(cache.load("other"));
}

TEST_F(DiskCacheTest, FindsWhatIsInMemoryWhileOthersMountSomething) {
    // Unlike /tmp, this is on a disk everywhere, and only disks can say what is in memory.
    const TemporaryFolder disk("/var/tmp");
    const Fd probe(open(disk.write("probe", "x").c_str(), O_RDONLY | O_CLOEXEC));
    char letter = 0;
    const iovec part{.iov_base = &letter, .iov_len = 1};
    if (preadv2(probe.get(), &part, 1, 0, RWF_NOWAIT) != 1) {
        GTEST_SKIP() << "This needs files that can be read from memory";
    }
    DiskCache cache(disk.path() + "/cache");
    cache.store("key", picture(24, 1));
    std::filesystem::create_directory(files.path() + "/mounted");
    const minnow::testing::Mounting mounting(files.path() + "/mounted");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (int disturbed = 0;
         mounting.running() && disturbed < 500 && std::chrono::steady_clock::now() < end;) {
        disturbed += minnow::testing::Mounting::disturbs(disk.path().c_str()) ? 1 : 0;
        ASSERT_TRUE(cache.load("key", false)) << disturbed;
    }
    if (!mounting.running()) {
        GTEST_SKIP() << "This needs user namespaces";
    }
}

TEST_F(DiskCacheTest, StoringAgainReplaces) {
    DiskCache cache(folder);
    cache.store("key", picture(24, 1));
    cache.store("key", picture(48, 2));
    EXPECT_EQ(cache.load("key")->pixels.width(), 48);
    EXPECT_EQ(list(folder).size(), 1U);
}

TEST_F(DiskCacheTest, DamagedFilesCountAsMissing) {
    DiskCache cache(folder);
    cache.store("key", picture(8, 0xff123456));
    ASSERT_EQ(list(folder).size(), 1U);
    const auto file = list(folder)[0];
    std::ifstream in(file, std::ios::binary);
    const std::string good((std::istreambuf_iterator<char>(in)), {});
    const auto write = [&](std::string_view content) {
        std::ofstream(file, std::ios::binary)
            .write(content.data(), static_cast<std::streamsize>(content.size()));
    };
    for (std::size_t i = 0; i < good.size(); ++i) {
        auto bad = good;
        bad[i] = static_cast<char>(bad[i] ^ 0x55);
        write(bad);
        EXPECT_FALSE(cache.load("key")) << i;
        write(good.substr(0, i));
        EXPECT_FALSE(cache.load("key")) << i;
    }
    write(good + "x");
    EXPECT_FALSE(cache.load("key"));
    write(good);
    EXPECT_TRUE(cache.load("key"));
}

TEST_F(DiskCacheTest, FilesOfOtherKeysAreNotMistaken) {
    DiskCache cache(folder);
    cache.store("one", picture(8, 1));
    const auto one = list(folder)[0];
    cache.store("two", picture(8, 2));
    const auto all = list(folder);
    const auto two = all[0] == one ? all[1] : all[0];
    std::filesystem::rename(one, two);
    EXPECT_FALSE(cache.load("two"));
}

TEST_F(DiskCacheTest, StaysBelowItsLimit) {
    constexpr std::size_t limit = 200 << 10;
    DiskCache cache(folder, limit);
    for (int i = 0; i < 40; ++i) {
        cache.store("key" + std::to_string(i), picture(48, 1));
        if (i == 0) {
            // Unused for years.
            const timespec old[2]{{.tv_sec = 1000, .tv_nsec = 0}, {.tv_sec = 1000, .tv_nsec = 0}};
            ASSERT_EQ(utimensat(AT_FDCWD, list(folder)[0].c_str(), old, 0), 0);
        }
    }
    files.write("a/b/new-1-1", "left behind by a crash");
    cache.clean();
    std::size_t bytes = 0;
    for (const auto &file : list(folder)) {
        struct stat info;
        ASSERT_EQ(stat(file.c_str(), &info), 0);
        bytes += static_cast<std::size_t>(info.st_blocks) * 512;
    }
    EXPECT_LE(bytes, limit);
    EXPECT_GE(bytes, limit / 2);
    EXPECT_FALSE(cache.load("key0"));
}

TEST_F(DiskCacheTest, WorksWithoutAFolder) {
    for (const auto &path :
         {std::string(), files.write("file", "x") + "/below", std::string("/proc/nothing/here")}) {
        DiskCache cache(path);
        cache.store("key", picture(8, 1));
        EXPECT_FALSE(cache.load("key"));
        cache.clean();
    }
}

} // namespace
} // namespace minnow::image
