#include "script/doc.hpp"

#include "base/loop.hpp"
#include "script/check.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>

namespace minnow::script {
namespace {

constexpr const char *reference = R"(# Minnow
Intro.
## Looks
Colors.
```lua
# not a heading
- `gap`: not an entry
```
## `minnow.battery`
The battery.
- `percent`: number. How full it is.
- `gap`: number. Another one.
### `battery.limit(percent)`
Stops charging.
## `minnow.ui`
### `ui.text { ... }`
Shows text.
### Options
- `gap`: number. Space between.
)";

std::string find(std::string_view name) {
    const auto found = find_in_reference(reference, name);
    return found ? *found : "error: " + found.error().message;
}

TEST(Doc, FindsPartsByName) {
    EXPECT_EQ(find(""), reference);
    EXPECT_EQ(find("looks"), "## Looks\nColors.\n```lua\n# not a heading\n- `gap`: not an entry\n"
                             "```\n");
    EXPECT_EQ(find("ui.text"), "### `ui.text { ... }`\nShows text.\n");
    EXPECT_EQ(find("battery.limit"), "### `battery.limit(percent)`\nStops charging.\n");
    EXPECT_EQ(find("minnow.battery"), find("battery"));
    EXPECT_TRUE(find("battery").ends_with("Stops charging.\n")) << find("battery");
}

TEST(Doc, FindsLinesAndSaysWhereTheyAre) {
    EXPECT_EQ(find("battery.percent"),
              "Minnow > minnow.battery\n- `percent`: number. How full it is.\n");
    EXPECT_EQ(find("ui.gap"), "Minnow > minnow.ui > Options\n- `gap`: number. Space between.\n");
    EXPECT_EQ(find("gap"), "Minnow > minnow.battery\n- `gap`: number. Another one.\n\n"
                           "Minnow > minnow.ui > Options\n- `gap`: number. Space between.\n");
}

TEST(Doc, SuggestsNames) {
    EXPECT_EQ(find("batery"),
              "error: The reference has nothing about 'batery'. Did you mean 'minnow.battery'?");
    EXPECT_EQ(find("zzzzzz"), "error: The reference has nothing about 'zzzzzz'.");
}

TEST(Doc, KnowsTheRealReference) {
    for (const auto *name : {"minnow", "time", "ui", "ui.row", "ui.bar", "gap", "ui.color",
                             "minnow.after", "time.format"}) {
        const auto found = find_doc(MINNOW_DATA, name);
        ASSERT_TRUE(found) << found.error().message;
        EXPECT_FALSE(found->empty());
    }
    // One agent should be able to read it in one go.
    EXPECT_LT(find_doc(MINNOW_DATA, "")->size(), 150'000U);
    EXPECT_FALSE(find_doc("/nowhere", "ui"));
}

class Init : public testing::Test {
  protected:
    Init() {
        std::string name = std::filesystem::temp_directory_path() / "minnow-init-XXXXXX";
        folder = mkdtemp(name.data());
    }
    ~Init() override { std::filesystem::remove_all(folder); }
    static std::string read(const std::string &path) {
        std::ifstream file(path);
        return {std::istreambuf_iterator<char>(file), {}};
    }
    std::string folder;
};

TEST_F(Init, WritesAConfigThatWorks) {
    const auto config = folder + "/new/minnow";
    const auto done = init_config(MINNOW_DATA, config);
    ASSERT_TRUE(done) << done.error().message;
    ASSERT_EQ(done->size(), 3U);
    EXPECT_EQ((*done)[0], "Wrote " + config + "/init.lua");
    EXPECT_NE(read(config + "/AGENTS.md").find("minnow check"), std::string::npos);
    EXPECT_NE(read(config + "/.luarc.json").find(MINNOW_DATA "/library"), std::string::npos);
    const auto loop = Loop::create().value();
    const Reactor reactor(*loop);
    const auto text = check_file(*loop, config, "init.lua").text();
    EXPECT_TRUE(text.starts_with("No problems. Tried 1 window")) << text;
}

TEST_F(Init, KeepsWhatIsThere) {
    std::ofstream(folder + "/init.lua") << "print('mine')";
    const auto done = init_config(MINNOW_DATA, folder);
    ASSERT_TRUE(done) << done.error().message;
    EXPECT_EQ((*done)[0], "Kept " + folder + "/init.lua");
    EXPECT_EQ(read(folder + "/init.lua"), "print('mine')");
    EXPECT_FALSE(init_config(MINNOW_DATA, folder + "/init.lua/x"));
}

} // namespace
} // namespace minnow::script
