#include "desktop/identifier_list.hpp"

#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "ext-foreign-toplevel-list-v1-client.h"
#include "wayland/protocols.hpp"

#include <algorithm>
#include <utility>

namespace minnow::desktop {

using wayland::Callback;

struct IdentifierList::Toplevel {
    IdentifierList &list;
    wayland::Owned<ext_foreign_toplevel_handle_v1> handle;
    Matcher::Key key;
    std::string identifier;
};

struct IdentifierList::Events {
    static void toplevel(IdentifierList &self, ext_foreign_toplevel_handle_v1 *handle) {
        wayland::Owned<ext_foreign_toplevel_handle_v1> owned(handle);
        if (self.finished_) {
            return;
        }
        auto &added = *self.toplevels_.emplace_back(
            std::make_unique<Toplevel>(self, std::move(owned), ++self.last_key_));
        ext_foreign_toplevel_handle_v1_add_listener(handle, &events, &added);
        self.matcher_.add(Matcher::Side::identifiers, added.key);
        self.compare_soon();
    }

    static void finished(IdentifierList &self) {
        self.list_.reset();
        if (const auto finished = std::exchange(self.finished_, {})) {
            finished();
        }
    }

    // Both lists clean the text in the same way, so that it is still the same.
    static void title(Toplevel &toplevel, const char *text) {
        toplevel.list.matcher_.set_title(Matcher::Side::identifiers, toplevel.key,
                                         clean_line(text, limits::window_title));
        toplevel.list.compare_soon();
    }

    static void app_id(Toplevel &toplevel, const char *text) {
        toplevel.list.matcher_.set_app_id(Matcher::Side::identifiers, toplevel.key,
                                          clean_line(text, limits::app_id));
        toplevel.list.compare_soon();
    }

    static void identifier(Toplevel &toplevel, const char *text) {
        toplevel.identifier = clean_line(text, limits::name);
    }

    static void closed(Toplevel &toplevel) {
        auto &self = toplevel.list;
        self.matcher_.remove(Matcher::Side::identifiers, toplevel.key);
        self.compare_soon();
        std::erase_if(self.toplevels_, [&](const auto &other) { return other.get() == &toplevel; });
    }

    static constexpr ext_foreign_toplevel_list_v1_listener list{
        .toplevel = Callback<toplevel>::call,
        .finished = Callback<finished>::call,
    };
    static constexpr ext_foreign_toplevel_handle_v1_listener events{
        .closed = Callback<closed>::call,
        .done = wayland::ignore,
        .title = Callback<title>::call,
        .app_id = Callback<app_id>::call,
        .identifier = Callback<identifier>::call,
    };
};

std::unique_ptr<IdentifierList> IdentifierList::create(wayland::Connection &connection,
                                                       WindowList &windows, Handler handler) {
    auto *list =
        connection.bind<ext_foreign_toplevel_list_v1>(ext_foreign_toplevel_list_v1_interface, 1);
    return list ? std::unique_ptr<IdentifierList>(
                      new IdentifierList(connection, windows, std::move(handler), list))
                : nullptr;
}

IdentifierList::IdentifierList(wayland::Connection &connection, WindowList &windows,
                               Handler handler, ext_foreign_toplevel_list_v1 *list)
    : connection_(connection), windows_(windows), handler_(std::move(handler)), list_(list),
      timer_(connection.loop(), [this] { compare(); }) {
    ext_foreign_toplevel_list_v1_add_listener(list, &Events::list, this);
    windows_.watch(this);
}

IdentifierList::~IdentifierList() = default;

ext_foreign_toplevel_handle_v1 *IdentifierList::find(const std::string &identifier) const noexcept {
    const auto place = std::ranges::find(toplevels_, identifier, &Toplevel::identifier);
    return place != toplevels_.end() ? (*place)->handle.get() : nullptr;
}

void IdentifierList::stop(std::function<void()> finished) {
    finished_ = std::move(finished);
    handler_ = {};
    windows_.watch(nullptr);
    timer_.stop();
    waiting_.reset();
    toplevels_.clear();
    matcher_ = {};
    if (list_) {
        ext_foreign_toplevel_list_v1_stop(list_.get());
    }
}

void IdentifierList::window_added(Matcher::Key key) {
    matcher_.add(Matcher::Side::windows, key);
    compare_soon();
}

void IdentifierList::title_changed(Matcher::Key key, const std::string &title) {
    matcher_.set_title(Matcher::Side::windows, key, title);
    compare_soon();
}

void IdentifierList::app_id_changed(Matcher::Key key, const std::string &app_id) {
    matcher_.set_app_id(Matcher::Side::windows, key, app_id);
    compare_soon();
}

void IdentifierList::window_removed(Matcher::Key key) {
    matcher_.remove(Matcher::Side::windows, key);
    compare_soon();
}

void IdentifierList::window_moved() {
    handler_.window_moved();
}

void IdentifierList::compare_soon() {
    if (!waiting_ || *waiting_ || timer_.running() || !matcher_.wants_look()) {
        return;
    }
    const auto wait = compared_ + pause - Loop::Clock::now();
    if (wait > Loop::Duration::zero()) {
        timer_.start(wait);
    } else {
        compare();
    }
}

void IdentifierList::compare() {
    *waiting_ = true;
    connection_.after_sync([this, exists = std::weak_ptr(waiting_)] {
        if (exists.expired()) {
            return;
        }
        *waiting_ = false;
        const auto matches = matcher_.look();
        compared_ = matcher_.empty() ? Loop::Clock::time_point() : Loop::Clock::now();
        for (const auto &[window, identifier] : matches) {
            const auto place = std::ranges::find(toplevels_, identifier, &Toplevel::key);
            if (place != toplevels_.end()) {
                windows_.set_identifier(window, (*place)->identifier);
            }
        }
        if (!matches.empty()) {
            handler_.identified();
        }
    });
}

} // namespace minnow::desktop
