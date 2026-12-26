#pragma once

#include "api/tray.hpp"
#include "service/bus.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace minnow {

// The menu that a program offers over D-Bus, for tray icons and menu bars. A
// level of it is loaded while something reads its entries, and forgotten soon
// after, because menus are large and rarely open.
class Menu {
  public:
    // failed: there is no menu, although the program said so.
    Menu(Bus &bus, std::string owner, std::string path, std::function<void()> failed);
    ~Menu();
    Menu(const Menu &) = delete;
    Menu &operator=(const Menu &) = delete;

    std::vector<api::MenuEntry *> entries();
    const std::string &path() const noexcept { return path_; }
    // Runs before the program hears about a click.
    std::function<void()> before_click;

  private:
    class Entry;
    struct Level;

    Message method(const char *member);
    void tell(std::int32_t id, const char *event);
    void receive(const Message &signal);
    void change_entries(Reader &reader);

    Bus &bus_;
    std::string owner_;
    std::string path_;
    std::function<void()> failed_;
    // The levels that something shows.
    std::vector<Level *> open_;
    Bus::Handle signals_;
    Loop::Timer reload_;
    std::unique_ptr<Level> root_;
};

} // namespace minnow
