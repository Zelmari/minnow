#include "base/loop.hpp"
#include "wayland/activation.hpp"
#include "wayland/connection.hpp"
#include "wayland/window.hpp"

#include <cstdio>
#include <memory>
#include <string>
#include <sys/epoll.h>
#include <systemd/sd-bus.h>

// A program with a window and a tray icon with a menu, for tests of the tray in a
// real session. A click on the icon brings the window to the front, with the
// token that came along, and a middle click does so with a wrong one. It writes a
// line for everything that it is told.
namespace {

using namespace minnow;

constexpr const char *item_path = "/StatusNotifierItem";
constexpr const char *item_interface = "org.kde.StatusNotifierItem";
constexpr const char *menu_path = "/Menu";
constexpr const char *menu_interface = "com.canonical.dbusmenu";
constexpr const char *watcher = "org.kde.StatusNotifierWatcher";

class Window final : public wayland::WindowOwner {
  public:
    explicit Window(wayland::Connection &connection)
        : window(connection, *this,
                 {.title = "Tray app", .app_id = "tray-app", .size = {300, 200}}) {}
    void prepare(wayland::Changes &changes) override { changes.solid = 0xff305090; }
    void paint(const wayland::Frame & /*frame*/) override {}
    wayland::Toplevel window;
};

struct App {
    wayland::Connection &connection;
    std::unique_ptr<Window> window;
    std::string token;
};

void say(const std::string &text) {
    std::printf("%s\n", text.c_str());
    std::fflush(stdout);
}

int take_token(sd_bus_message *call, void *data, sd_bus_error * /*error*/) {
    const char *token = "";
    sd_bus_message_read(call, "s", &token);
    static_cast<App *>(data)->token = token;
    say(*token == '\0' ? "no token" : "token");
    return sd_bus_reply_method_return(call, "");
}
int activate(sd_bus_message *call, void *data, sd_bus_error * /*error*/) {
    const auto &app = *static_cast<App *>(data);
    wayland::activate(app.window->window, app.token);
    say("activate");
    return sd_bus_reply_method_return(call, "");
}
int activate_wrongly(sd_bus_message *call, void *data, sd_bus_error * /*error*/) {
    const auto &app = *static_cast<App *>(data);
    wayland::activate(app.window->window, "a-token-that-nobody-has-given");
    app.connection.after_sync([] { say("used a wrong token"); });
    return sd_bus_reply_method_return(call, "");
}
int nothing(sd_bus_message *call, void * /*data*/, sd_bus_error * /*error*/) {
    return sd_bus_reply_method_return(call, "");
}
int text(sd_bus *, const char *, const char *, const char *property, sd_bus_message *reply, void *,
         sd_bus_error *) {
    const std::string name(property);
    return sd_bus_message_append(reply, "s",
                                 name == "Id"         ? "tray-app"
                                 : name == "Title"    ? "Tray app"
                                 : name == "Category" ? "ApplicationStatus"
                                 : name == "Status"   ? "Active"
                                                      : "utilities-terminal");
}
int menu_of_item(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *,
                 sd_bus_error *) {
    return sd_bus_message_append(reply, "o", menu_path);
}
int no(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *,
       sd_bus_error *) {
    return sd_bus_message_append(reply, "b", 0);
}

int layout(sd_bus_message *call, void * /*data*/, sd_bus_error * /*error*/) {
    sd_bus_message *reply = nullptr;
    sd_bus_message_new_method_return(call, &reply);
    sd_bus_message_append(reply, "u(ia{sv}av)", 1U, 0, 0U, 3U, "(ia{sv}av)", 1, 1U, "label", "s",
                          "_Open the window", 0U, "(ia{sv}av)", 2, 1U, "type", "s", "separator", 0U,
                          "(ia{sv}av)", 3, 1U, "label", "s", "_Say hello", 0U);
    const int result = sd_bus_send(nullptr, reply, nullptr);
    sd_bus_message_unref(reply);
    return result;
}
int event(sd_bus_message *call, void * /*data*/, sd_bus_error * /*error*/) {
    int id = 0;
    const char *what = "";
    sd_bus_message_read(call, "is", &id, &what);
    say(std::string(what) + " " + std::to_string(id));
    return sd_bus_reply_method_return(call, "");
}
int about_to_show(sd_bus_message *call, void * /*data*/, sd_bus_error * /*error*/) {
    return sd_bus_reply_method_return(call, "b", 0);
}

constexpr std::uint64_t open = SD_BUS_VTABLE_UNPRIVILEGED;
const sd_bus_vtable item_table[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Id", "s", text, 0, 0),
    SD_BUS_PROPERTY("Title", "s", text, 0, 0),
    SD_BUS_PROPERTY("Category", "s", text, 0, 0),
    SD_BUS_PROPERTY("Status", "s", text, 0, 0),
    SD_BUS_PROPERTY("IconName", "s", text, 0, 0),
    SD_BUS_PROPERTY("Menu", "o", menu_of_item, 0, 0),
    SD_BUS_PROPERTY("ItemIsMenu", "b", no, 0, 0),
    SD_BUS_METHOD("ProvideXdgActivationToken", "s", "", take_token, open),
    SD_BUS_METHOD("Activate", "ii", "", activate, open),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", activate_wrongly, open),
    SD_BUS_METHOD("Scroll", "is", "", nothing, open),
    SD_BUS_VTABLE_END,
};
const sd_bus_vtable menu_table[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", layout, open),
    SD_BUS_METHOD("Event", "isvu", "", event, open),
    SD_BUS_METHOD("AboutToShow", "i", "b", about_to_show, open),
    SD_BUS_VTABLE_END,
};

} // namespace

int main() {
    const auto loop = Loop::create();
    auto connection = loop ? wayland::Connection::connect(**loop) : std::unexpected(loop.error());
    sd_bus *bus = nullptr;
    if (!connection || sd_bus_open_user(&bus) < 0) {
        std::fputs("tray-app: no compositor or no session bus\n", stderr);
        return 1;
    }
    App app{.connection = **connection, .window = {}, .token = {}};
    const auto start = [&] {
        app.window = std::make_unique<Window>(**connection);
        (void)app.window->window.show();
        const char *name = "";
        sd_bus_get_unique_name(bus, &name);
        sd_bus_call_method_async(bus, nullptr, watcher, "/StatusNotifierWatcher", watcher,
                                 "RegisterStatusNotifierItem", nullptr, nullptr, "s", name);
    };
    const auto ready = (*connection)->on_ready.listen(start);
    const auto lost = (*connection)->on_lost.listen([&](const Error &) { (*loop)->quit(1); });
    if (sd_bus_add_object_vtable(bus, nullptr, item_path, item_interface, item_table, &app) < 0 ||
        sd_bus_add_object_vtable(bus, nullptr, menu_path, menu_interface, menu_table, &app) < 0) {
        std::fputs("tray-app: cannot offer the icon\n", stderr);
        return 1;
    }
    const auto process = [&] {
        while (sd_bus_process(bus, nullptr) > 0) {
        }
        sd_bus_flush(bus);
    };
    const auto hook = (*loop)->on_prepare(process);
    const auto watch = (*loop)->watch(sd_bus_get_fd(bus), EPOLLIN, [](std::uint32_t) {});
    const int code = (*loop)->run();
    sd_bus_flush_close_unref(bus);
    return code;
}
