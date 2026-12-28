#include "ui/edit_buffer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace minnow::ui {
namespace {

using Unit = EditBuffer::Unit;

TEST(EditBuffer, TypesAndDeletesWholeCharacters) {
    EditBuffer buffer;
    buffer.insert("ae\u0301\U0001F469\u200d\U0001F469\u200d\U0001F467z");
    EXPECT_EQ(buffer.previous(buffer.size(), Unit::character), buffer.size() - 1);
    const std::size_t family = buffer.previous(buffer.size() - 1, Unit::character);
    EXPECT_EQ(family, 4U);
    EXPECT_EQ(buffer.previous(family, Unit::character), 1U);
    EXPECT_EQ(buffer.next(1, Unit::character), 4U);
    // A position in the middle of a character is moved to its beginning.
    buffer.select(2, 7);
    EXPECT_EQ(buffer.anchor(), 1U);
    EXPECT_EQ(buffer.caret(), 4U);
    EXPECT_EQ(buffer.selection(), "e\u0301");
}

TEST(EditBuffer, MovesByWords) {
    EditBuffer buffer;
    buffer.insert("one, two  three");
    EXPECT_EQ(buffer.next(0, Unit::word), 3U);
    EXPECT_EQ(buffer.next(3, Unit::word), 8U);
    EXPECT_EQ(buffer.previous(15, Unit::word), 10U);
    EXPECT_EQ(buffer.previous(10, Unit::word), 5U);
    EXPECT_EQ(buffer.previous(5, Unit::word), 0U);
    buffer.select_word(6);
    EXPECT_EQ(buffer.selection(), "two");
    buffer.select_word(999);
    EXPECT_EQ(buffer.selection(), "three");
    buffer.set("");
    buffer.select_word(0);
    EXPECT_FALSE(buffer.selected());
}

TEST(EditBuffer, CleansWhatComesIn) {
    EditBuffer buffer;
    buffer.insert("a\nb\tc\x7f\xff\xc3(");
    EXPECT_EQ(buffer.text(), "a b c \ufffd\ufffd(");
    buffer.set("");
    buffer.set_limit(3);
    buffer.insert("\u00e4\u00f6\u00fc\u00df");
    EXPECT_EQ(buffer.text(), "\u00e4\u00f6\u00fc");
    EXPECT_FALSE(buffer.insert("x"));
    buffer.select(0, buffer.size());
    EXPECT_TRUE(buffer.insert("xyz!"));
    EXPECT_EQ(buffer.text(), "xyz");
}

TEST(EditBuffer, UndoesTypingWordByWord) {
    EditBuffer buffer;
    for (const char letter : std::string("one two")) {
        buffer.insert(std::string_view(&letter, 1), true);
    }
    buffer.erase(0, 1);
    EXPECT_EQ(buffer.text(), "ne two");
    EXPECT_TRUE(buffer.undo());
    EXPECT_EQ(buffer.text(), "one two");
    EXPECT_TRUE(buffer.undo());
    EXPECT_EQ(buffer.text(), "one");
    EXPECT_TRUE(buffer.undo());
    EXPECT_EQ(buffer.text(), "");
    EXPECT_FALSE(buffer.undo());
    EXPECT_TRUE(buffer.redo());
    EXPECT_TRUE(buffer.redo());
    EXPECT_EQ(buffer.text(), "one two");
    buffer.undo();
    buffer.insert("X");
    EXPECT_FALSE(buffer.redo());
    EXPECT_EQ(buffer.text(), "oneX");
}

TEST(EditBuffer, HistoryIsLimited) {
    EditBuffer buffer;
    buffer.set_limit(65536);
    const std::string large(30000, 'x');
    for (int i = 0; i < 50; ++i) {
        buffer.select(0, buffer.size());
        buffer.insert(large);
    }
    int steps = 0;
    while (buffer.undo()) {
        ++steps;
    }
    EXPECT_LE(steps, 3);
    EXPECT_GE(steps, 1);
}

// Undoing everything and doing it again must always lead to the same texts.
TEST(EditBuffer, UndoIsExactForAnyChanges) {
    std::uint32_t seed = 1;
    const auto random = [&](std::size_t below) {
        seed = seed * 1664525 + 1013904223;
        return (seed >> 8) % below;
    };
    const std::array<std::string_view, 6> pieces{"a", " ", "e\u0301", "\U0001F600", "word", "\xff"};
    for (int round = 0; round < 50; ++round) {
        EditBuffer buffer;
        std::vector<std::string> texts{""};
        for (int i = 0; i < 40; ++i) {
            buffer.select(random(buffer.size() + 1), random(buffer.size() + 1));
            const bool changed = random(3) != 0 ? buffer.insert(pieces[random(pieces.size())])
                                                : buffer.erase(buffer.begin(), buffer.end());
            if (changed) {
                texts.emplace_back(buffer.text());
            }
        }
        for (std::size_t i = texts.size(); i-- > 1;) {
            ASSERT_EQ(buffer.text(), texts[i]);
            ASSERT_TRUE(buffer.undo());
        }
        for (std::size_t i = 1; i < texts.size(); ++i) {
            ASSERT_TRUE(buffer.redo());
            ASSERT_EQ(buffer.text(), texts[i]);
        }
    }
}

TEST(Secret, WipesWhatIsRemoved) {
    Secret secret;
    ASSERT_TRUE(secret.insert(0, "passwort"));
    ASSERT_TRUE(secret.insert(5, "XY"));
    const char *memory = secret.bytes().data();
    EXPECT_EQ(std::string_view(memory, 10), "passwXYort");
    secret.erase(5, 7);
    EXPECT_EQ(std::string_view(memory, 10), std::string_view("passwort\0\0", 10));
    EXPECT_FALSE(secret.insert(0, std::string(Secret::limit, 'x')));
    EXPECT_FALSE(secret.insert(9, "x"));
    secret.clear();
    EXPECT_TRUE(std::ranges::all_of(std::string_view(memory, Secret::limit),
                                    [](char byte) { return byte == 0; }));
}

TEST(Secret, WipesOrdinaryTextToo) {
    for (const std::size_t size : {5UZ, 200UZ, Secret::limit * 3}) {
        std::string text(size, 'x');
        wipe(text);
        EXPECT_EQ(text, "");
        const auto wiped = std::min(size, Secret::limit);
        EXPECT_TRUE(
            std::all_of(text.data(), text.data() + wiped, [](char byte) { return byte == 0; }));
    }
}

TEST(Secret, StaysOutOfOtherProcesses) {
    Secret secret;
    ASSERT_TRUE(secret.insert(0, "made-up text"));
    const auto page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
    const auto address = reinterpret_cast<std::uintptr_t>(secret.bytes().data()) / page * page;
    const auto is_there = [&] {
        unsigned char state = 0;
        return mincore(reinterpret_cast<void *>(address), page, &state) == 0;
    };
    const pid_t child = fork();
    if (child == 0) {
        _exit(is_there() ? 1 : 0);
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << "the child has the text";
    EXPECT_TRUE(is_there());
    ASSERT_TRUE(secret.insert(0, "a "));
    EXPECT_EQ(std::string_view(secret.bytes().data(), secret.bytes().size()), "a made-up text");
}

// Looks at the flags of the memory: locked, and not part of a core dump.
TEST(Secret, IsEmptyInChildProcesses) {
    Secret secret;
    ASSERT_TRUE(secret.insert(0, "password"));
    const char *memory = secret.bytes().data();
    const pid_t child = fork();
    if (child == 0) {
        const bool wiped = std::ranges::all_of(std::string_view(memory, Secret::limit),
                                               [](char byte) { return byte == 0; });
        _exit(wiped ? 0 : 1);
    }
    int status = -1;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(std::string_view(secret.bytes().data(), secret.bytes().size()), "password");
}

TEST(Secret, StaysOutOfSwapAndCoreDumps) {
#ifdef __SANITIZE_ADDRESS__
    GTEST_SKIP() << "the address sanitizer never locks memory";
#endif
    Secret secret;
    ASSERT_TRUE(secret.insert(0, "x"));
    const auto address = reinterpret_cast<std::uintptr_t>(secret.bytes().data());
    std::ifstream maps("/proc/self/smaps");
    std::string line;
    bool here = false;
    std::string flags;
    while (std::getline(maps, line)) {
        std::uintptr_t begin = 0;
        std::uintptr_t end = 0;
        char dash = 0;
        std::istringstream in(line);
        if (in >> std::hex >> begin >> dash >> end && dash == '-') {
            here = address >= begin && address < end;
        } else if (here && line.starts_with("VmFlags:")) {
            flags = line + " ";
        }
    }
    EXPECT_NE(flags.find(" lo "), std::string::npos) << flags;
    EXPECT_NE(flags.find(" dd "), std::string::npos) << flags;
}

} // namespace
} // namespace minnow::ui
