#pragma once

#include "api/tray.hpp"
#include "service/bus_properties.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace minnow {

// Tray icons (StatusNotifierItem). Programs register them with a "watcher",
// which is a well-known name on the session bus. Minnow offers one if nobody
// else does, but always talks to whoever has the name.
class Tray : public api::Tray {
  public:
    explicit Tray(Bus &session);
    ~Tray() override;

    std::vector<api::TrayItem *> items() override { return shown_; }

    // Returns a token that lets the program bring its window to the front, or
    // an empty text. Asked for each click.
    std::function<std::string()> activation_token;

    static constexpr std::size_t max_items = 128;
    static constexpr std::size_t max_items_of_one = 32;

  private:
    class Item;
    class Watcher;

    void start() override;
    void stop() noexcept override;
    void watcher_changed(const std::string &owner);
    // Whether an icon answers.
    bool works(const std::string &address) const;
    void add(const std::string &address);
    void remove(const std::string &address);
    void update();

    Bus &bus_;
    std::unique_ptr<Watcher> watcher_;
    // A name of our own, which some watchers ask for.
    std::string host_name_;
    std::optional<NameClaim> host_;
    std::optional<NameWatch> watcher_name_;
    Bus::Handle signals_;
    Bus::Handle question_;
    std::vector<std::unique_ptr<Item>> items_;
    std::vector<api::TrayItem *> shown_;
    unsigned added_ = 0;
    Loop::Timer update_;
};

} // namespace minnow
