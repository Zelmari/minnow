#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace minnow::desktop {

// Finds out which entries of two window lists are the same window.
//
// zwlr_foreign_toplevel_management_v1 can focus and close windows, but has no
// identifiers. ext_foreign_toplevel_list_v1 has identifiers, but can do
// nothing. No event says which entries belong together, and two windows can
// have the same title.
//
// It works because a compositor changes both lists together. Once both have
// been read up to the same moment, which a wl_display.sync tells, they hold the
// same windows. So the windows that appeared between two such moments are the
// same ones in both lists, and so are those with a certain title. As soon as
// only one window is left on each side, they are the same, and stay so. Windows
// that nothing tells apart are never guessed: they wait until one of them
// changes its title or closes, for example.
class Matcher {
  public:
    // The caller's own number for an entry, unique in its list.
    using Key = std::uint64_t;
    enum class Side : std::uint8_t { windows, identifiers };

    void add(Side side, Key key);
    void set_title(Side side, Key key, std::string title);
    void set_app_id(Side side, Key key, std::string app_id);
    void remove(Side side, Key key);

    // Whether another look could match something.
    bool wants_look() const noexcept {
        return changed_ && !entries_[0].empty() && !entries_[1].empty();
    }
    // All windows have their identifier.
    bool empty() const noexcept { return entries_[0].empty() && entries_[1].empty(); }
    // Call this only when both lists have been read up to the same moment.
    // Returns the new matches, a window and its identifier each, and forgets
    // them.
    std::vector<std::pair<Key, Key>> look();

  private:
    struct Entry {
        Key key;
        std::string title;
        std::string app_id;
        // Entries of the same window are in the same group. 0 while it is new.
        std::uint64_t group = 0;
    };
    struct Row {
        Entry *entry;
        Side side;
    };
    Entry *find(Side side, Key key) noexcept;
    void split(std::vector<Row> &rows, std::string Entry::*text);

    std::vector<Entry> entries_[2];
    std::uint64_t last_group_ = 0;
    bool changed_ = false;
};

} // namespace minnow::desktop
