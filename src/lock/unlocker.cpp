#include "lock/unlocker.hpp"

#include "auth/protocol.hpp"

#include <algorithm>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace minnow::lock {
namespace {

constexpr std::size_t message_lines = 3;

bool continues(char byte) noexcept {
    return (static_cast<unsigned char>(byte) & 0xc0) == 0x80;
}

// PAM messages often end with a space or a line break.
std::string_view trimmed(std::string_view text) noexcept {
    const auto space = [](char byte) { return static_cast<unsigned char>(byte) <= ' '; };
    while (!text.empty() && space(text.back())) {
        text.remove_suffix(1);
    }
    while (!text.empty() && space(text.front())) {
        text.remove_prefix(1);
    }
    return text;
}

// Adds a line and keeps the last few.
void add_line(std::string &text, std::string_view line) {
    line = trimmed(line);
    if (line.empty() || text == line || text.ends_with("\n" + std::string(line))) {
        return;
    }
    if (static_cast<std::size_t>(std::ranges::count(text, '\n')) + 1 >= message_lines) {
        text.erase(0, text.find('\n') + 1);
    }
    if (!text.empty()) {
        text += '\n';
    }
    text += line;
}

} // namespace

Unlocker::Unlocker(Loop &loop, std::string auth_program, Events events, Patience patience)
    : events_(std::move(events)), limits_(patience),
      checker_(
          loop, std::move(auth_program),
          {.asked = [this](std::string_view question, bool hidden) { asked(question, hidden); },
           .said = [this](std::string_view text, bool error) { said(text, error); },
           .ended = [this](Checker::Outcome outcome,
                           std::string_view reason) { ended(outcome, reason); }}),
      patience_(loop, [this] { waited(); }) {}

void Unlocker::key(const wayland::KeyEvent &event) {
    if (!event.pressed || accepted_) {
        return;
    }
    switch (event.symbol) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        // Whatever lies on the keyboard should not use up all attempts.
        if (!event.repeated) {
            submit();
        }
        break;
    case XKB_KEY_Escape:
        cancel();
        break;
    case XKB_KEY_BackSpace:
        event.modifiers.control ? clear() : remove_last();
        break;
    default:
        if (event.modifiers.control && event.shortcut == XKB_KEY_u) {
            clear();
        } else {
            insert(event.text);
        }
    }
    tell();
}

void Unlocker::keyboard(const wayland::KeyboardState &state) {
    status_.caps_lock = state.caps_lock;
    status_.layout = state.layout;
    tell();
}

void Unlocker::insert(std::string_view text) {
    if (text.empty() || typed_->bytes().size() + text.size() > auth::answer_limit) {
        return;
    }
    check_next(false);
    if (!typed_->insert(typed_->bytes().size(), text)) {
        status_.problem = "There is no protected memory for the password";
        return;
    }
    status_.problem.clear();
    status_.typed += static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return !continues(byte); }));
}

void Unlocker::remove_last() {
    const auto bytes = typed_->bytes();
    if (bytes.empty()) {
        return;
    }
    std::size_t at = bytes.size() - 1;
    while (at > 0 && continues(bytes[at])) {
        --at;
    }
    typed_->erase(at, bytes.size());
    status_.typed = std::max(status_.typed, std::size_t{1}) - 1;
    check_next(false);
}

void Unlocker::clear() {
    typed_->clear();
    status_.typed = 0;
    check_next(false);
}

void Unlocker::cancel() {
    clear();
    submitted_.reset();
    if (!left_ && !leave_check()) {
        checker_.stop();
        patience_.stop();
    }
    forget_question();
    status_.checking = false;
    status_.problem.clear();
}

// PAM answers late when a password was wrong, so that nobody can try many. That
// must not be skipped, so an attempt that has the password goes on alone.
bool Unlocker::leave_check() {
    if (!checker_.running() || asking_ || !answered_) {
        return false;
    }
    const auto rest = *answered_ + limits_.slow - Loop::Clock::now();
    if (rest <= Loop::Duration::zero()) {
        return false;
    }
    left_ = true;
    patience_.start(rest);
    return true;
}

void Unlocker::check_next(bool wanted) {
    next_ = wanted;
    if (left_) {
        status_.checking = wanted;
    }
}

void Unlocker::submit() {
    if (asking_) {
        // An empty password is a mistake, but some other questions only want to be
        // confirmed.
        if (!ordinary_ || status_.typed != 0) {
            answer(*typed_);
            clear();
        }
    } else if (checker_.running()) {
        check_next(left_ || status_.typed != 0);
    } else {
        check();
    }
}

void Unlocker::check() {
    // Without a password, PAM may still want something else, such as a finger.
    if (status_.typed != 0) {
        submitted_ = std::exchange(typed_, std::make_unique<ui::Secret>());
        status_.typed = 0;
    }
    next_ = false;
    left_ = false;
    answered_.reset();
    was_slow_ = false;
    errors_.clear();
    notes_.clear();
    status_.message.clear();
    status_.problem.clear();
    status_.checking = true;
    patience_.start(limits_.slow);
    if (const auto started = checker_.start(); !started) {
        if (events_.stuck) {
            events_.stuck();
        }
        ended(Checker::Outcome::failed, started.error().message);
    }
}

void Unlocker::answer(ui::Secret &secret) {
    forget_question();
    status_.checking = true;
    was_slow_ = false;
    answered_ = Loop::Clock::now();
    patience_.start(limits_.slow);
    if (const auto sent = checker_.answer(secret.bytes()); !sent) {
        checker_.stop();
        ended(Checker::Outcome::failed, sent.error().message);
    }
}

void Unlocker::asked(std::string_view question, bool hidden) {
    if (left_) {
        checker_.stop();
        ended(Checker::Outcome::refused, {});
        return;
    }
    // minnow-auth never translates, so this is what PAM itself asks.
    ordinary_ = hidden && trimmed(question) == "Password:";
    if (hidden && submitted_) {
        const auto secret = std::move(submitted_);
        answer(*secret);
    } else {
        asking_ = true;
        status_.checking = false;
        if (!ordinary_) {
            add_line(status_.message, question);
        }
        patience_.start(limits_.too_slow);
    }
    tell();
}

void Unlocker::said(std::string_view text, bool error) {
    if (left_) {
        return;
    }
    add_line(error ? errors_ : status_.message, text);
    if (!error) {
        add_line(notes_, text);
    }
    status_.problem = errors_;
    // It is alive, and may wait for something like a finger.
    was_slow_ = true;
    patience_.start(limits_.too_slow);
    tell();
}

void Unlocker::ended(Checker::Outcome outcome, std::string_view reason) {
    patience_.stop();
    submitted_.reset();
    asking_ = false;
    if (std::exchange(left_, false)) {
        if (next_) {
            check();
        }
        tell();
        return;
    }
    if (outcome == Checker::Outcome::accepted) {
        accepted_ = true;
        clear();
        tell();
        events_.unlock();
        return;
    }
    status_.checking = false;
    if (outcome == Checker::Outcome::failed) {
        status_.problem = "The password could not be checked: ";
        status_.problem += trimmed(reason);
    } else {
        status_.problem = errors_.empty() ? "Wrong password" : errors_;
        if (errors_.empty()) {
            // The reason may have come before the question for the password: "The
            // account is locked due to 3 failed logins."
            status_.message = notes_;
        }
    }
    if (next_) {
        check();
    }
    tell();
}

void Unlocker::waited() {
    if (left_) {
        checker_.stop();
        ended(Checker::Outcome::failed, {});
    } else if (asking_) {
        cancel();
    } else if (!std::exchange(was_slow_, true)) {
        add_line(status_.message, "This takes long. Press Escape to try again.");
        patience_.start(limits_.too_slow - limits_.slow);
    } else {
        checker_.stop();
        ended(Checker::Outcome::failed, "it took too long");
    }
    tell();
}

void Unlocker::forget_question() {
    asking_ = false;
    status_.message.clear();
}

void Unlocker::tell() {
    if (status_ != told_) {
        told_ = status_;
        events_.changed();
    }
}

} // namespace minnow::lock
