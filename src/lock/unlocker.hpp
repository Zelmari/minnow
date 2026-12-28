#pragma once

#include "base/loop.hpp"
#include "lock/checker.hpp"
#include "ui/secret.hpp"
#include "wayland/input.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace minnow::lock {

// Everything a lock screen may show. Nothing in here helps to guess a password,
// apart from its length, which only the dots in the entry show.
struct Status {
    std::size_t typed = 0; // characters
    bool checking = false;
    std::string problem{}; // why the last attempt failed: "Wrong password"
    std::string message{}; // what PAM says or asks: "Place your finger on the reader"
    bool caps_lock = false;
    std::string layout{}; // "English (US)"
    bool operator==(const Status &) const = default;
};

// For how long minnow-auth may be silent.
struct Patience {
    // Then the user hears of it. Whoever gives up earlier cannot try again before
    // that, unless it answers.
    Loop::Duration slow = std::chrono::seconds(8);
    Loop::Duration too_slow = std::chrono::minutes(2); // then it is stopped
};

// Takes the keys, keeps the password, and has it checked. This is the only part
// of the lock screen that ever has the password or decides to unlock. Elements
// and configs only get to see the Status.
class Unlocker {
  public:
    struct Events {
        std::function<void()> changed; // the status
        std::function<void()> unlock;  // minnow-auth has accepted the password
        std::function<void()> stuck{}; // minnow-auth cannot even start
    };

    Unlocker(Loop &loop, std::string auth_program, Events events, Patience patience = {});

    void key(const wayland::KeyEvent &event);
    void keyboard(const wayland::KeyboardState &state);
    const Status &status() const noexcept { return status_; }

  private:
    void insert(std::string_view text);
    void remove_last();
    void clear();
    void cancel();
    bool leave_check();
    void check_next(bool wanted);
    void submit();
    void check();
    void answer(ui::Secret &secret);
    void asked(std::string_view question, bool hidden);
    void said(std::string_view text, bool error);
    void ended(Checker::Outcome outcome, std::string_view reason);
    void waited();
    void forget_question();
    void tell();

    Events events_;
    Patience limits_;
    Checker checker_;
    Loop::Timer patience_;
    std::unique_ptr<ui::Secret> typed_ = std::make_unique<ui::Secret>();
    // The password of this attempt until minnow-auth asks for it.
    std::unique_ptr<ui::Secret> submitted_;
    Status status_, told_;
    std::string errors_;    // from PAM during this attempt
    std::string notes_;     // and what else it said
    bool asking_ = false;   // a question waits for the user
    bool ordinary_ = false; // it is the usual one for the password
    bool next_ = false;     // check what is typed after this attempt
    // The user no longer wants to know how this attempt ends.
    bool left_ = false;
    // When minnow-auth got its last answer, if any.
    std::optional<Loop::Clock::time_point> answered_;
    bool was_slow_ = false;
    bool accepted_ = false;
};

} // namespace minnow::lock
