#include "stage.hpp"

#include "api/shelf.hpp"
#include "api/test_types.hpp"

#include <array>
#include <memory>

namespace minnow::script {
namespace {

// Only its lock works.
class Diary final : public api::Book {
  public:
    Diary(std::int64_t number, std::string &written) : number_(number), written_(written) {}
    std::int64_t id() override { return number_; }
    std::string title() override { return ""; }
    Result<void> set_title(std::string_view /*value*/) override { return {}; }
    std::optional<std::string> author() override { return std::nullopt; }
    api::BookKind kind() override { return {}; }
    bool marked() override { return false; }
    Result<void> set_marked(bool /*value*/) override { return {}; }
    Result<void> open(std::int64_t /*page*/) override { return {}; }
    void lend(const api::BookLendOptions & /*options*/) override {}
    void lock(const api::BookLockOptions &options) override {
        const auto bytes = options.password.bytes;
        written_ += std::to_string(number_) + ":" + std::string(bytes.begin(), bytes.end()) + ", ";
    }

  private:
    std::int64_t number_;
    std::string &written_;
};

// Only its lock works, and those of its books.
class Safe final : public api::Shelf {
  public:
    std::vector<api::Book *> books() override { return {diaries[0].get(), diaries[1].get()}; }
    api::Book *current() override { return reads < 0 ? nullptr : diaries[reads].get(); }
    // Someone else takes the current book.
    void read_next(int next) {
        reads = next;
        changed(current_field);
    }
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
    std::array<std::unique_ptr<Diary>, 2> diaries{std::make_unique<Diary>(0, tried),
                                                  std::make_unique<Diary>(1, tried)};
    int reads = 0;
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

// What is typed for one thing must not reach another, even by mistake.
TEST_F(PasswordTest, GoesOnlyToTheObjectItIsFor) {
    const std::string mine = "password = true, password_for = shelf.books[1]";
    show_entry("shelf.books[1]:lock { password = it }", mine);
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(safe->tried, "0:abc, ");
    EXPECT_EQ(rest(), "");
    for (const char *code : {"shelf.books[2]:lock { password = it }", "shelf.unlock(it)"}) {
        restart_with_windows();
        show_entry(code, mine);
        ASSERT_EQ(problems.size(), 1U) << code;
        EXPECT_NE(problems[0].message.find("is for something else"), std::string::npos)
            << problems[0].message;
        EXPECT_EQ(safe->tried, "");
        EXPECT_EQ(rest(), "abc");
    }
    restart_with_windows();
    show_entry("shelf.books[1]:lock { password = it }");
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("password_for = THE_BOOK"), std::string::npos)
        << problems[0].message;
    EXPECT_EQ(safe->tried, "");
    // Gone, but the config still has it.
    restart_with_windows();
    show_entry("shared.ready = true", mine);
    then("local book = require('minnow.shelf').books[1] helper = function(it) "
         "book:lock { password = it } end");
    safe->diaries[0].reset();
    problems.clear();
    press("panel", ui::Key::enter);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("this book is gone"), std::string::npos)
        << problems[0].message;
}

TEST_F(PasswordTest, IsWipedWhenItIsForAnother) {
    show_entry("shelf.current:lock { password = it }",
               "password = true, password_for = function() return shelf.current end");
    EXPECT_EQ(safe->tried, "0:abc, ");
    press("panel", static_cast<ui::Key>('x'), "x");
    safe->read_next(0);
    update();
    EXPECT_EQ(rest(), "x") << "still the same one";
    safe->read_next(1);
    update();
    EXPECT_EQ(rest(), "");
    press("panel", static_cast<ui::Key>('y'), "y");
    press("panel", ui::Key::enter);
    EXPECT_EQ(safe->tried, "0:abc, 1:y, ");
    press("panel", static_cast<ui::Key>('z'), "z");
    safe->read_next(-1);
    update();
    EXPECT_EQ(rest(), "");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(PasswordTest, IsForAnObject) {
    for (const char *wrong :
         {"'book'", "true", "shelf", "{ shelf.current }", "function() return 'book' end"}) {
        restart_with_windows();
        show_entry("", std::string("password = true, password_for = ") + wrong);
        EXPECT_NE(all_problems().find("must be the object whose function gets the password"),
                  std::string::npos)
            << wrong << all_problems();
    }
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
