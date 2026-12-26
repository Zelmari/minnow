#include "desktop/matcher.hpp"

#include <algorithm>
#include <span>
#include <tuple>

namespace minnow::desktop {

namespace {

// Calls back with each run of rows for which the value is the same.
template <typename Row, typename Value, typename Callback>
void each_run(std::span<Row> rows, Value value, Callback callback) {
    while (!rows.empty()) {
        const auto end = std::ranges::find_if(
            rows, [&](const Row &row) { return value(row) != value(rows.front()); });
        const auto size = static_cast<std::size_t>(end - rows.begin());
        callback(rows.first(size));
        rows = rows.subspan(size);
    }
}

} // namespace

Matcher::Entry *Matcher::find(Side side, Key key) noexcept {
    auto &entries = entries_[static_cast<int>(side)];
    const auto entry = std::ranges::find(entries, key, &Entry::key);
    return entry == entries.end() ? nullptr : &*entry;
}

void Matcher::add(Side side, Key key) {
    entries_[static_cast<int>(side)].push_back({.key = key, .title = {}, .app_id = {}});
    changed_ = true;
}

void Matcher::set_title(Side side, Key key, std::string title) {
    if (auto *entry = find(side, key)) {
        entry->title = std::move(title);
        changed_ = true;
    }
}

void Matcher::set_app_id(Side side, Key key, std::string app_id) {
    if (auto *entry = find(side, key)) {
        entry->app_id = std::move(app_id);
        changed_ = true;
    }
}

void Matcher::remove(Side side, Key key) {
    changed_ |= std::erase_if(entries_[static_cast<int>(side)],
                              [&](const Entry &entry) { return entry.key == key; }) != 0;
}

void Matcher::split(std::vector<Row> &rows, std::string Entry::*text) {
    const auto group = [](const Row &row) { return row.entry->group; };
    const auto value = [&](const Row &row) -> const std::string & { return row.entry->*text; };
    std::ranges::sort(rows, [&](const Row &a, const Row &b) {
        return std::tie(a.entry->group, value(a)) < std::tie(b.entry->group, value(b));
    });
    each_run(std::span(rows), group, [&](std::span<Row> members) {
        // The lists can disagree about a text. Sway, for example, names the app
        // of an X11 window in one of them only. Then it tells nothing.
        bool agree = true;
        each_run(members, value, [&](std::span<Row> run) {
            const auto windows = std::ranges::count(run, Side::windows, &Row::side);
            agree &= static_cast<std::size_t>(windows) * 2 == run.size();
        });
        if (agree) {
            each_run(members, value, [&](std::span<Row> run) {
                ++last_group_;
                for (const auto &row : run) {
                    row.entry->group = last_group_;
                }
            });
        }
    });
}

std::vector<std::pair<Matcher::Key, Matcher::Key>> Matcher::look() {
    changed_ = false;
    std::vector<Row> rows;
    std::ptrdiff_t added[2]{};
    for (const auto side : {Side::windows, Side::identifiers}) {
        for (auto &entry : entries_[static_cast<int>(side)]) {
            rows.push_back({&entry, side});
            added[static_cast<int>(side)] += entry.group == 0;
        }
    }
    if (added[0] == added[1]) {
        ++last_group_;
        for (const auto &row : rows) {
            if (row.entry->group == 0) {
                row.entry->group = last_group_;
            }
        }
    } else {
        // One list is ahead of the other, so this is not the same moment.
        std::erase_if(rows, [](const Row &row) { return row.entry->group == 0; });
    }
    split(rows, &Entry::title);
    split(rows, &Entry::app_id);

    std::vector<std::pair<Key, Key>> matches;
    const auto group = [](const Row &row) { return row.entry->group; };
    std::ranges::sort(rows, {}, [](const Row &row) {
        return std::tuple(row.entry->group, static_cast<int>(row.side));
    });
    each_run(std::span(rows), group, [&](std::span<Row> members) {
        if (members.size() == 2 && members[0].side != members[1].side) {
            matches.emplace_back(members[0].entry->key, members[1].entry->key);
        }
    });
    for (const auto &[window, identifier] : matches) {
        remove(Side::windows, window);
        remove(Side::identifiers, identifier);
    }
    changed_ = false;
    return matches;
}

} // namespace minnow::desktop
