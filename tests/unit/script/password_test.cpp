#include "stage.hpp"

#include "api/shelf.hpp"
#include "api/test_types.hpp"

namespace minnow::script {
namespace {

// Only its lock works.
class Safe final : public api::Shelf {
  public:
    std::vector<api::Book *> books() override { return {}; }
    api::Book *current() override { return nullptr; }
    std::vector<std::string> labels() override { return {}; }
    Data note() override { return {}; }
    Result<void> set_note(const Data & /*value*/) override { return {}; }
    double width() override { return 80; }
    Result<void> set_width(double /*value*/) override { return {}; }
    Result<api::Book *> add(const api::ShelfAddOptions & /*options*/) override {
        return failure("There is no room");
    }
    void weigh(const std::vector<api::Book *> & /*books*/,
               std::function<void(const api::Weight &)> /*done*/) override {}
    Result<void> unlock(api::Password password) override {
        tried += std::string(password.bytes.begin(), password.bytes.end()) +
                 (password.known ? " known, " : " unseen, ");
        if (broken) {
            return failure("The lock is broken");
        }
        return {};
    }

    std::string tried;
    bool broken = false;

  protected:
    void start() override {}
    void stop() noexcept override {}
};

class PasswordTest : public Stage {
  protected:
    void SetUp() override {
        Stage::SetUp();
        modules->provide(Shelf_type, [this] {
            auto created = std::make_unique<Safe>();
            safe = created.get();
            return created;
        });
    }
    // An entry whose on_submit runs this code with the value as "it".
    void show_entry(const std::string &code, const std::string &options = "password = true") {
        show_content("local shelf = require('minnow.shelf') shelf.unlock('') shared = {}\n" +
                         ("helper = function(it) " + code + " end"),
                     "ui.entry { id = 'e', width = 100, autofocus = true, " + options +
                         ", on_submit = function(it) helper(it) end }");
        safe->tried.clear();
        update();
        node("e").focus();
        for (const char *letter : {"a", "b", "c"}) {
            press("panel", static_cast<ui::Key>(*letter), letter);
        }
        press("panel", ui::Key::enter);
    }
    // What is left in the entry.
    std::string rest() {
        const auto &entry = node("e");
        return std::string(entry.secret().begin(), entry.secret().end()) +
               std::string(entry.text());
    }

    Safe *safe = nullptr;
};

TEST_F(PasswordTest, GoesToTheFunctionAndLeavesTheEntry) {
    show_entry("shelf.unlock(it)");
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(safe->tried, "abc unseen, ");
    EXPECT_EQ(rest(), "");
}

TEST_F(PasswordTest, StaysInTheEntryIfNobodyTookIt) {
    show_entry("print(it, type(it))");
    EXPECT_EQ(printed, "(password)\tuserdata\n");
    EXPECT_EQ(rest(), "abc");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(PasswordTest, CannotBeRead) {
    for (const char *code : {"return it .. ''", "return #it", "return it.text", "return it:sub(1)",
                             "it.x = 1", "return it()"}) {
        problems.clear();
        show_entry(code);
        ASSERT_EQ(problems.size(), 1U) << code;
        EXPECT_NE(problems[0].message.find("a password cannot be read"), std::string::npos)
            << problems[0].message;
        EXPECT_EQ(rest(), "abc");
        restart_with_windows();
    }
}

TEST_F(PasswordTest, IsGoneAfterwards) {
    show_entry("shared.it = it");
    EXPECT_EQ(all_problems(), "");
    EXPECT_FALSE(run(globals + std::string("require('minnow.shelf').unlock(shared.it)"), "l.lua"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("'password' is gone"), std::string::npos)
        << problems[0].message;
    problems.clear();
    // The next one is not the old one.
    then("local old = shared.it helper = function() require('minnow.shelf').unlock(old) end");
    press("panel", ui::Key::enter);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(safe->tried, "");
    EXPECT_EQ(rest(), "abc");
}

TEST_F(PasswordTest, SurvivesClearingAndErrors) {
    show_entry("ui.find('e'):clear() shelf.unlock(it)");
    EXPECT_EQ(safe->tried, " unseen, ");
    restart_with_windows();
    show_entry("shelf.unlock(it) shelf.unlock(it)");
    EXPECT_EQ(safe->tried, "abc unseen, abc unseen, ");
    EXPECT_EQ(all_problems(), "");
    safe->broken = true;
    press("panel", static_cast<ui::Key>('x'), "x");
    press("panel", ui::Key::enter);
    EXPECT_EQ(rest(), "");
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("The lock is broken"), std::string::npos);
}

TEST_F(PasswordTest, OrdinaryEntriesGiveText) {
    show_entry("shelf.unlock(it .. 'd')", "password = false");
    EXPECT_EQ(safe->tried, "abcd known, ");
    EXPECT_EQ(rest(), "abc");
    EXPECT_EQ(all_problems(), "");
    EXPECT_FALSE(run(globals + std::string("require('minnow.shelf').unlock({})"), "l.lua"));
    EXPECT_NE(all_problems().find("must be a password from an entry, or a string"),
              std::string::npos)
        << all_problems();
}

} // namespace
} // namespace minnow::script
