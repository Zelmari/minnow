#include "fixture.hpp"

#include "api/shelf.hpp"
#include "api/test_types.hpp"

namespace minnow::script {
namespace {

class PaperBook final : public api::Book {
  public:
    PaperBook(std::int64_t id, api::ShelfAddOptions options)
        : id_(id), options_(std::move(options)) {}

    std::int64_t id() override { return id_; }
    std::string title() override { return options_.title; }
    Result<void> set_title(std::string_view value) override {
        options_.title = value;
        changed(title_field);
        return {};
    }
    std::optional<std::string> author() override {
        return options_.authors.empty() ? std::nullopt : std::optional(options_.authors.front());
    }
    api::BookKind kind() override { return options_.kind; }
    bool marked() override { return marked_; }
    Result<void> set_marked(bool value) override {
        marked_ = value;
        changed(marked_field);
        return {};
    }
    Result<void> open(std::int64_t page) override {
        if (page > options_.pages) {
            return failure("There are only " + std::to_string(options_.pages) + " pages");
        }
        return {};
    }
    void lend(const api::BookLendOptions &options) override { lent = options; }
    void lock(const api::BookLockOptions & /*options*/) override {}

    api::BookLendOptions lent;

  private:
    std::int64_t id_;
    api::ShelfAddOptions options_;
    bool marked_ = marked_default;
};

class WoodShelf final : public api::Shelf {
  public:
    std::vector<api::Book *> books() override {
        std::vector<api::Book *> result;
        for (const auto &book : all) {
            result.push_back(book.get());
        }
        return result;
    }
    api::Book *current() override { return nullptr; }
    std::vector<std::string> labels() override { return {"A to F", "broken \xff text"}; }
    Data note() override { return note_; }
    Result<void> set_note(const Data &value) override {
        note_ = value;
        changed(note_field);
        return {};
    }
    double width() override { return width_; }
    Result<void> set_width(double value) override {
        width_ = value;
        changed(width_field);
        return {};
    }
    Result<api::Book *> add(const api::ShelfAddOptions &options) override {
        if (all.size() == 3) {
            return failure("The shelf is full");
        }
        auto place = all.end();
        for (auto entry = all.begin(); entry != all.end(); ++entry) {
            if (entry->get() == options.after) {
                place = entry + 1;
            }
        }
        const auto added = all.insert(place, std::make_unique<PaperBook>(++last_id_, options));
        changed(books_field);
        return added->get();
    }
    void weigh(const std::vector<api::Book *> &books,
               std::function<void(const api::Weight &)> done) override {
        done({.grams = 100.5 * static_cast<double>(books.size()),
              .heaviest = books.empty() ? std::nullopt : std::optional(books[0]->title()),
              .exact = true});
    }
    Result<void> unlock(api::Password /*password*/) override { return {}; }
    void burn(std::size_t index) {
        all.erase(all.begin() + static_cast<std::ptrdiff_t>(index));
        changed(books_field);
    }

    std::vector<std::unique_ptr<PaperBook>> all;

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    std::int64_t last_id_ = 0;
    Data note_;
    double width_ = width_default;
};

class ShelfTest : public ScriptTest {
  protected:
    void SetUp() override {
        ScriptTest::SetUp();
        modules->provide(Shelf_type, [this] {
            auto created = std::make_unique<WoodShelf>();
            wood = created.get();
            return created;
        });
    }
    void go(const char *command = "go") {
        printed.clear();
        EXPECT_TRUE(engine->run_command(command, {})) << all_problems();
        Reactor::run_effects();
    }
    WoodShelf *wood = nullptr;
    const std::string begin = "local minnow = require('minnow')\n"
                              "local shelf = require('minnow.shelf')\n";
};

TEST_F(ShelfTest, ListsFollowObjects) {
    ASSERT_TRUE(run(begin +
                    "minnow.watch(function()\n"
                    "  local titles = {}\n"
                    "  for i, book in ipairs(shelf.books) do titles[i] = book.title end\n"
                    "  print(#titles .. ': ' .. table.concat(titles, ', '))\n"
                    "end)\n"
                    "minnow.command('go', function()\n"
                    "  local a = shelf.add { title = 'A' }\n"
                    "  local c = shelf.add { title = 'C', pages = 5 }\n"
                    "  shelf.add { title = 'B', after = a }\n"
                    "  assert(shelf.books[1] == a and shelf.books[3] == c)\n"
                    "end)\n"
                    "minnow.command('rename', function() shelf.books[2].title = 'X' end)\n"))
        << all_problems();
    EXPECT_EQ(printed, "0: \n");
    go();
    EXPECT_EQ(printed, "3: A, B, C\n");
    go("rename");
    EXPECT_EQ(printed, "3: A, X, C\n");
    printed.clear();
    wood->burn(0);
    Reactor::run_effects();
    EXPECT_EQ(printed, "2: X, C\n");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(ShelfTest, OptionsAreChecked) {
    EXPECT_EQ(message(begin + "shelf.add { kind = 'novel' }"),
              "shelf.add: the option 'title' is missing");
    const auto found = problem(begin + "shelf.add {\n  title = 'x',\n  page = 5,\n}");
    EXPECT_EQ(found.message, "Unknown option 'page' for shelf.add. Did you mean 'pages'?");
    EXPECT_EQ(found.line, 5);
    EXPECT_EQ(message(begin + "shelf.add { name = 'x' }"),
              "Unknown option 'name' for shelf.add. Did you mean 'title'?");
    EXPECT_EQ(message(begin + "shelf.add { title = 'x', pages = 0 }"),
              "shelf.add: 'pages' must be from 1 to 5000, got 0");
    EXPECT_EQ(message(begin + "shelf.add { title = 'x', kind = 'novell' }"),
              "shelf.add: 'kind' must be 'novel' or 'manual', got 'novell'");
    EXPECT_EQ(message(begin + "shelf.add { title = 'x', after = shelf }"),
              "shelf.add: 'after' must be a book, got a shelf");
    EXPECT_EQ(message(begin + "shelf.add('x')"),
              "shelf.add: 'options' must be a table with named options, got 'x'");
    EXPECT_EQ(message(begin + "shelf.add { 'x' }"),
              "shelf.add: every option needs a name, such as 'title = ...'");
    EXPECT_EQ(message(begin + "shelf.add { title = 'x', authors = { 'a', {} } }"),
              "shelf.add: entry 2 of 'authors' must be a string, got a table");
}

TEST_F(ShelfTest, ObjectsCanVanish) {
    ASSERT_TRUE(
        run(begin +
            "local book = shelf.add { title = 'A', authors = 'Ann' }\n"
            "print(book, book.author, book.kind, book.exists)\n"
            "minnow.watch(function() print('there', book.exists) end)\n"
            "minnow.command('go', function() print(book.title) end)\n"
            "minnow.command('open', function() book:open() end)\n"
            "minnow.command('far', function() book:open(500) end)\n"
            "minnow.command('dot', function() book.open(5) end)\n"
            "minnow.command('after', function() shelf.add { title = 'B', after = book } end)\n"))
        << all_problems();
    EXPECT_EQ(printed, "book\tAnn\tnovel\ttrue\nthere\ttrue\n");
    EXPECT_TRUE(engine->run_command("open", {}));
    EXPECT_EQ(engine->run_command("far", {}).error().message,
              "config.lua:8: There are only 100 pages");
    EXPECT_EQ(engine->run_command("dot", {}).error().message,
              "config.lua:9: write book:open(...) with a colon, not a dot");
    printed.clear();
    wood->burn(0);
    Reactor::run_effects();
    EXPECT_EQ(printed, "there\tfalse\n");
    for (const auto *command : {"go", "open", "after"}) {
        const auto result = engine->run_command(command, {});
        ASSERT_FALSE(result);
        EXPECT_NE(result.error().message.find("this book is gone"), std::string::npos);
    }
}

TEST_F(ShelfTest, CallbacksGetRecordsAndLists) {
    ASSERT_TRUE(run(
        begin + "local a = shelf.add { title = 'A' }\n"
                "shelf.weigh({ a, a }, function(w) print(w.grams, w.heaviest, w.exact) end)\n"
                "shelf.weigh({}, function(w) print(w.grams, w.heaviest, w.exact) end)\n"
                "shelf.on_fall(function(book, places) print(book == a, #places, places[2]) end)\n"
                "a:lend { to = 'Bo', on_return = function(late) print('late', late) end }\n"
                "for i, label in ipairs(shelf.labels) do print(i, #label) end"))
        << all_problems();
    EXPECT_EQ(printed, "201\tA\ttrue\n0\tnil\ttrue\n1\t6\n2\t13\n");
    printed.clear();
    const std::vector<std::int64_t> places{4, 5};
    wood->on_fall.emit(wood->all[0].get(), places);
    wood->all[0]->lent.on_return(true);
    EXPECT_EQ(wood->all[0]->lent.days, 14);
    EXPECT_EQ(printed, "true\t2\t5\nlate\ttrue\n");
    // The config is gone, but the shelf still has its functions.
    engine.reset();
    printed.clear();
    wood->all[0]->lent.on_return(true);
    wood->on_fall.emit(wood->all[0].get(), places);
    EXPECT_EQ(printed, "");
}

TEST_F(ShelfTest, SurvivesWithoutMemory) {
    const auto rounds = refuse_each_allocation(
        [this] {
            restart();
            if (wood) {
                wood->all.clear();
            }
        },
        [this] {
            run(begin + "local a = shelf.add { title = 'A', authors = { 'Ann', 'Bo' } }\n"
                        "local b = shelf.add { title = 'B', after = a }\n"
                        "shelf.on_fall(function(book, places) print(book, #places) end)\n"
                        "a:lend { to = 'Bo', on_return = function(late) print(late) end }\n"
                        "shelf.weigh({ a, b }, function(w) print(w.grams, w.heaviest) end)\n"
                        "shelf.note = { 1, 2.5, 'x', { deep = true } }\n"
                        "print(shelf.labels[1], shelf.note[4].deep, #shelf.books)");
        });
    EXPECT_GT(rounds, 50);
    EXPECT_TRUE(printed.contains("A to F\ttrue\t2\n")) << printed;
}

// A reload loads the new config while the old one is still there.
TEST_F(ShelfTest, SettingsGoBackToTheirDefault) {
    ASSERT_TRUE(run(begin + "local a = shelf.add { title = 'A' }\n"
                            "local b = shelf.add { title = 'B' }\n"
                            "local c = shelf.add { title = 'C' }\n"
                            "print(shelf.width, a.marked)\n"
                            "shelf.width = 120\nshelf.note = 'kept'\n"
                            "a.marked = true\nb.marked = true\nb.marked = true\nc.marked = true"))
        << all_problems();
    EXPECT_EQ(printed, "80\tfalse\n");
    wood->burn(2);
    const auto reload = [&](const std::string &code) {
        const auto previous = std::move(engine);
        restart();
        EXPECT_TRUE(run(begin + code)) << all_problems();
        engine->reset_settings_of(*previous);
        Reactor::run_effects();
    };
    reload("shelf.width = 100 shelf.books[2].marked = true");
    run(begin + "print(shelf.width, shelf.note, shelf.books[1].marked, shelf.books[2].marked)");
    EXPECT_EQ(printed, "100\tkept\tfalse\ttrue\n") << "only what the new one does not set";
    reload("");
    run(begin + "print(shelf.width, shelf.note, shelf.books[2].marked)");
    EXPECT_EQ(printed, "80\tkept\tfalse\n");
}

TEST_F(ShelfTest, PlainDataGoesBothWays) {
    ASSERT_TRUE(run(begin + "shelf.note = { 1, 2.5, 'x', { deep = true } }\n"
                            "local note = shelf.note\n"
                            "print(#note, note[2], note[3], note[4].deep)\n"
                            "shelf.note = minnow.state { list = { 1, 2 }, name = 'state' }\n"
                            "print(#shelf.note.list, shelf.note.name)\n"
                            "shelf.note = nil print(shelf.note)"))
        << all_problems();
    EXPECT_EQ(printed, "4\t2.5\tx\ttrue\n2\tstate\nnil\n");
    EXPECT_NE(message(begin + "shelf.note = print").find("must be a plain value"),
              std::string::npos);
    EXPECT_NE(
        message(begin + "local t = {} t.t = t shelf.note = t").find("does not contain itself"),
        std::string::npos);
}

// The first two need little memory in Lua, but would need gigabytes here.
TEST_F(ShelfTest, RefusesTooMuchData) {
    for (const std::string text : {
             "local t = {} for _ = 1, 30 do t = { t, t } end shelf.note = t",
             "local t, x = {}, ('x'):rep(1000000) for i = 1, 1000 do t[i] = x end shelf.note = t",
             "shelf.note = setmetatable({}, { __len = function() return math.maxinteger end })",
         }) {
        EXPECT_TRUE(message(begin + text).contains("must be at most 16 MiB of data")) << text;
    }
    EXPECT_TRUE(message(begin + "local all = { __len = function() return math.maxinteger end }\n"
                                "shelf.add { title = 'x', authors = setmetatable({}, all) }")
                    .contains("must be a list with at most 100000 entries"));
    EXPECT_TRUE(run(begin + "local t = {} for i = 1, 100000 do t[i] = i end shelf.note = t"))
        << all_problems();
}

TEST_F(ShelfTest, Simulates) {
    restart({.simulate = true, .rehearse = true});
    ASSERT_TRUE(run(begin +
                    "for _, book in ipairs(shelf.books) do\n"
                    "  print(book.id, book.title, book.kind, book.exists)\n"
                    "end\n"
                    "print(shelf.books[1] == shelf.books[1], shelf.current ~= nil)\n"
                    "local new = shelf.add { title = 'x' } new:open(3) new.title = 'y'\n"
                    "shelf.weigh(shelf.books, function(w) print(w.grams, w.exact) end)\n"
                    "shelf.on_fall(function(book, places) print(book.title, #places) end)\n"))
        << all_problems();
    EXPECT_EQ(printed,
              "1\tEmma\tnovel\ttrue\n2\tDracula\tnovel\ttrue\n3\tThe \"Little\" Book\tnovel\ttrue\n"
              "true\ttrue\n");
    printed.clear();
    for (const auto &callback : engine->take_rehearsals()) {
        callback();
    }
    EXPECT_EQ(printed, "1\ttrue\nEmma\t1\n");
    EXPECT_EQ(wood, nullptr);
    EXPECT_EQ(message(begin + "shelf.books[1]:open('x')"),
              "book:open: 'page' must be a whole number, got 'x'");
}

} // namespace
} // namespace minnow::script
