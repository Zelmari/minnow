#include "ctl/protocol.hpp"
#include "fixture.hpp"
#include "shell/control.hpp"

#include <cstdio>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace minnow::shell {
namespace {

class ControlTest : public ShellTest {
  protected:
    void listen() {
        auto created = Control::create(
            *loop, path(), [this](Control::Request request) { shell->handle(std::move(request)); });
        ASSERT_TRUE(created) << created.error().message;
        control = std::move(*created);
    }
    std::string path() const { return (folder / "run" / "test.sock").string(); }
    void TearDown() override {
        control.reset();
        ShellTest::TearDown();
    }

    Fd connect() const {
        Fd fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        path().copy(address.sun_path, sizeof(address.sun_path) - 1);
        if (::connect(fd.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) !=
            0) {
            fd.reset();
        }
        return fd;
    }
    static void send(const Fd &fd, std::string_view text) {
        EXPECT_EQ(::send(fd.get(), text.data(), text.size(), MSG_NOSIGNAL),
                  static_cast<ssize_t>(text.size()));
    }
    // The next line, or what there was when the other side closed.
    std::string receive(const Fd &fd) {
        std::string line;
        until([&] {
            char letter = 0;
            ssize_t size = 0;
            while ((size = recv(fd.get(), &letter, 1, 0)) == 1) {
                if (letter == '\n') {
                    return true;
                }
                line += letter;
            }
            return size == 0 || errno != EAGAIN;
        });
        return line;
    }
    std::string ask(std::string_view method, std::string_view params = "{}") {
        const auto fd = connect();
        send(fd, R"({"v":1,"id":7,"method":")" + std::string(method) + R"(","params":)" +
                     std::string(params) + "}\n");
        return receive(fd);
    }

    std::unique_ptr<Control> control;
};

constexpr const char *config = R"(
    local minnow = require("minnow")
    local ui = require("minnow.ui")
    ui.bar { id = "main", height = 30,
             content = function() return ui.row { ui.text { "Hello", id = "greeting" } } end }
    minnow.command("join", function(a, b) return a .. "+" .. b end)
    minnow.command("fail", function() error("broken") end)
)";

TEST_F(ControlTest, OnlyTheUserCanReachIt) {
    start(config);
    listen();
    struct stat info{};
    ASSERT_EQ(stat((folder / "run").c_str(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, 0700U);
    EXPECT_TRUE(connect());
    control.reset();
    EXPECT_FALSE(connect());
    // The folder was left open to others.
    chmod((folder / "run").c_str(), 0777);
    listen();
    ASSERT_EQ(stat((folder / "run").c_str(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, 0700U);
}

TEST_F(ControlTest, ThereIsOneForEachDisplay) {
    start(config);
    listen();
    const auto second = Control::create(*loop, path(), [](const Control::Request &) {});
    ASSERT_FALSE(second);
    EXPECT_EQ(second.error().message, "Minnow is already running on this display");
    EXPECT_TRUE(ask("status").contains(R"("ok":true)")) << "the first one still works";
    // What a crash leaves behind does not matter.
    control.reset();
    std::ofstream(path()) << "";
    listen();
    EXPECT_TRUE(ask("status").contains(R"("ok":true)"));
}

TEST_F(ControlTest, TellsSizesWithoutTheRoomForShadows) {
    start(R"(
        local ui = require("minnow.ui")
        ui.panel { id = "main", width = 100, height = 50, open = true, background = "#ff0000",
                   shadow = { blur = 20, color = "#000000" },
                   content = function() return ui.row {} end }
    )");
    listen();
    EXPECT_GT(window("minnow-main").pixels.width, 100);
    EXPECT_TRUE(ask("status").contains(R"("width":100,"height":50)")) << ask("status");
}

TEST_F(ControlTest, TellsWhyTheGraphicsDriverIsLoaded) {
    gpu = {.module = FAKE_MODULE, .quiet = 1h};
    start(R"(
        local minnow, ui = require("minnow"), require("minnow.ui")
        local state = minnow.state { on = false }
        minnow.command("on", function() state.on = true end)
        minnow.command("off", function() state.on = false end)
        ui.bar { id = "main", height = 30, content = function()
          return ui.shader { code = "yellow", visible = function() return state.on end }
        end }
    )");
    listen();
    const auto says = [&](std::string_view text) {
        const auto status = ask("status");
        EXPECT_TRUE(status.contains(R"("gpu":)" + std::string(text))) << status;
    };
    // As people see it.
    std::filesystem::create_directory(folder / "minnow");
    std::filesystem::create_symlink(path(), folder / "minnow" / "test.sock");
    const auto line = [&] {
        const auto run = "XDG_RUNTIME_DIR=" + folder.string() +
                         " WAYLAND_DISPLAY=test " MINNOWCTL " status 2>&1";
        const std::unique_ptr<std::FILE, int (*)(std::FILE *)> output(popen(run.c_str(), "re"),
                                                                      pclose);
        fcntl(fileno(output.get()), F_SETFL, O_NONBLOCK);
        std::string all;
        until([&] {
            char letter = 0;
            ssize_t size = 0;
            while ((size = read(fileno(output.get()), &letter, 1)) == 1) {
                all += letter;
            }
            return size == 0;
        });
        const auto start = std::min(all.find("Graphics driver: "), all.size());
        return all.substr(start, all.find('\n', start) - start);
    };
    says(R"({"loaded":false,"reasons":[]})");
    EXPECT_EQ(line(), "Graphics driver: not loaded");
    command("on");
    says(R"({"loaded":true,"reasons":[{"need":"a shader","place":"init.lua:7"}]})");
    EXPECT_EQ(line(), "Graphics driver: loaded for a shader (init.lua:7)");
    command("off");
    says(R"({"loaded":true,"reasons":[]})");
    EXPECT_EQ(line(), "Graphics driver: loaded, but not needed now");
}

// A blur that goes away slowly is still the element's own, also without ui.defaults.
class BlurPlaceTest : public ControlTest {
  protected:
    std::string reasons_after_hover(const std::string &defaults) {
        gpu = {.module = FAKE_MODULE, .quiet = 1h};
        start(R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, content = function()
          return ui.row { ui.box { width = 50, height = 30, hover = { blur = 8 }, transition = { blur = 50 } },
                          ui.button { width = 50, height = 30 } }
        end }
        )" + defaults);
        listen();
        auto &bar = window("minnow-main");
        seat().enter(bar, 10, 10);
        settle();
        seat().leave(bar);
        settle();
        const auto status = ask("status");
        const auto start = std::min(status.find(R"("reasons":)"), status.size());
        return status.substr(start, status.find(']', start) + 1 - start);
    }
};

TEST_F(BlurPlaceTest, WithoutDefaults) {
    EXPECT_EQ(reasons_after_hover(""),
              R"("reasons":[{"need":"blur inside a window","place":"init.lua:4"}])");
}

TEST_F(BlurPlaceTest, WithDefaults) {
    EXPECT_EQ(reasons_after_hover("ui.defaults { button = { blur = 4 } }"),
              R"("reasons":[{"need":"blur inside a window","place":"init.lua:4"},)"
              R"({"need":"blur inside a window","place":"init.lua:7"}])");
}

TEST_F(ControlTest, AnswersQuestions) {
    start(config);
    listen();
    const auto status = ctl::parse(ask("status"));
    auto *result = yyjson_obj_get(yyjson_doc_get_root(status.get()), "result");
    EXPECT_TRUE(yyjson_is_true(yyjson_obj_get(result, "loaded")));
    const auto *bar = yyjson_arr_get(yyjson_obj_get(result, "windows"), 0);
    EXPECT_EQ(ctl::text_of(yyjson_obj_get(bar, "id")), "main");
    EXPECT_EQ(ctl::text_of(yyjson_obj_get(bar, "monitor")), "TEST-1");
    EXPECT_EQ(yyjson_get_int(yyjson_obj_get(bar, "width")), 1920);
    EXPECT_EQ(yyjson_arr_size(yyjson_obj_get(result, "commands")), 2U);

    const auto tree = ask("tree");
    EXPECT_TRUE(ctl::parse(tree)) << tree;
    EXPECT_TRUE(tree.contains("greeting")) << tree;
    EXPECT_TRUE(ask("tree", R"({"window":"main"})").contains("greeting"));
    EXPECT_TRUE(ask("tree", R"({"window":"other"})").contains("unknown-window"));

    EXPECT_EQ(ask("call", R"({"name":"join","arguments":["a","é"]})"),
              R"({"v":1,"id":7,"ok":true,"result":{"text":"a+\u00E9"}})");
    EXPECT_TRUE(ask("call", R"({"name":"joni"})").contains("join")) << "a suggestion";
    EXPECT_TRUE(ask("nonsense").contains("unknown-method"));
    EXPECT_EQ(ask("reload"), R"({"v":1,"id":7,"ok":true,"result":{"problems":""}})");

    const auto failed = ask("call", R"({"name":"fail"})");
    EXPECT_TRUE(failed.contains(R"("ok":false)") && failed.contains("broken")) << failed;
    settle();
    expected = messages;
    EXPECT_EQ(messages.size(), 1U);
}

TEST_F(ControlTest, TellsWhyAReloadFailed) {
    start(config);
    listen();
    const int before = shell->reloads();
    write("nonsense");
    const auto answer = ask("reload");
    EXPECT_TRUE(answer.contains("broken-config") && answer.contains("init.lua:1")) << answer;
    // Minnow notices the change by itself as well, a little later.
    until([&] { return shell->reloads() == before + 2; });
    expected = messages;
}

TEST_F(ControlTest, SurvivesBadClients) {
    start(config);
    listen();
    for (const std::string_view text :
         {"\n", "nonsense\n", "[]\n", "{\"v\":1}\n", "{\"v\":1,\"method\":3}\n", "\xff\xfe\n"}) {
        const auto fd = connect();
        send(fd, text);
        EXPECT_TRUE(receive(fd).contains("bad-request")) << text;
    }
    EXPECT_TRUE(ask("status\",\"v\":2,\"x\":\"").contains(R"("ok":)"));
    {
        // Several requests at once, in pieces, and the answers in order.
        const auto fd = connect();
        send(fd, "{\"v\":1,\"id\":1,\"method\":\"nothing\"}\n{\"v\":1,\"id\":\"two\",\"meth");
        EXPECT_TRUE(receive(fd).contains("\"id\":1"));
        send(fd, "od\":\"nothing\"}\n");
        EXPECT_TRUE(receive(fd).contains("\"id\":\"two\""));
        shutdown(fd.get(), SHUT_WR);
        EXPECT_EQ(receive(fd), "") << "it closes when there is nothing left to say";
    }
    {
        // Gone before the answer.
        const auto fd = connect();
        send(fd, "{\"v\":1,\"method\":\"reload\"}\n");
    }
    {
        // Endless text without a line break.
        const auto fd = connect();
        const std::string much(64 * 1024, 'x');
        std::size_t sent = 0;
        until([&] {
            const auto size = ::send(fd.get(), much.data(), much.size(), MSG_NOSIGNAL);
            sent += size > 0 ? static_cast<std::size_t>(size) : 0;
            return size < 0 && errno != EAGAIN;
        });
        EXPECT_LT(sent, 4U << 20);
    }
    {
        // Too many at the same time.
        std::vector<Fd> many;
        for (int i = 0; i < 40; ++i) {
            many.push_back(connect());
            loop->turn(1ms);
        }
    }
    settle();
    EXPECT_TRUE(ask("status").contains(R"("ok":true)"));
}

TEST_F(ControlTest, WaitsQuietlyWithoutFreeFiles) {
    start(config);
    listen();
    const auto fd = connect();
    send(fd, "{\"v\":1,\"id\":1,\"method\":\"status\"}\n");
    rlimit before{};
    ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
    const Fd next(dup(fd.get()));
    const rlimit none{.rlim_cur = static_cast<rlim_t>(next.get()), .rlim_max = before.rlim_max};
    ASSERT_EQ(setrlimit(RLIMIT_NOFILE, &none), 0);
    int turns = 0;
    for (const auto end = Loop::Clock::now() + 500ms; Loop::Clock::now() < end; ++turns) {
        loop->turn(100ms);
    }
    setrlimit(RLIMIT_NOFILE, &before);
    EXPECT_LT(turns, 50);
    EXPECT_TRUE(receive(fd).contains(R"("ok":true)")) << "it gets its answer later";
}

TEST_F(ControlTest, CanEndMinnow) {
    start(config);
    listen();
    const auto fd = connect();
    send(fd, "{\"v\":1,\"id\":1,\"method\":\"quit\"}\n");
    EXPECT_EQ(loop->run(), 0);
    EXPECT_TRUE(receive(fd).contains("\"ok\":true")) << "the answer still arrives";
}

} // namespace
} // namespace minnow::shell
