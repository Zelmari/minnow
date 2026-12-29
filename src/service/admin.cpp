#include "service/admin.hpp"

#include "base/files.hpp"
#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "service/log_problem.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <pwd.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

constexpr const char *polkit_name = "org.freedesktop.PolicyKit1";
constexpr const char *authority_path = "/org/freedesktop/PolicyKit1/Authority";
constexpr const char *authority = "org.freedesktop.PolicyKit1.Authority";
constexpr const char *agent = "org.freedesktop.PolicyKit1.AuthenticationAgent";
constexpr const char *our_path = "/org/minnow/AuthenticationAgent";
constexpr const char *cancelled = "org.freedesktop.PolicyKit1.Error.Cancelled";
constexpr const char *failed = "org.freedesktop.PolicyKit1.Error.Failed";

std::string current_session() {
    char *found = nullptr;
    // A program started by systemd belongs to no session itself.
    if (sd_pid_get_session(0, &found) < 0 && sd_uid_get_display(getuid(), &found) < 0) {
        return {};
    }
    std::string session = found;
    std::free(found);
    return session;
}

const char *locale() {
    for (const char *name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char *value = std::getenv(name); value && *value) {
            return value;
        }
    }
    return "C";
}

std::string user_name(uid_t uid) {
    std::array<char, 4096> buffer;
    passwd entry{};
    passwd *found = nullptr;
    if (getpwuid_r(uid, &entry, buffer.data(), buffer.size(), &found) != 0 || !found) {
        return {};
    }
    return found->pw_name;
}

// Whether this user started it, also if it runs with other rights now.
bool is_ours(const std::string &folder) {
    const auto status = read_file(folder + "/status").value_or("");
    constexpr std::string_view label = "\nUid:\t";
    const auto found = status.find(label);
    uid_t uid = 0;
    if (found == std::string::npos ||
        std::from_chars(status.data() + found + label.size(), status.data() + status.size(), uid)
                .ec != std::errc{}) {
        return true;
    }
    return uid == getuid();
}

// The path is what the kernel says. A program picks its other name itself, so that
// one only counts for programs of other users, whose path nobody may see.
void describe_program(std::string_view pid, AdminPrompt &prompt) {
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string_view::npos) {
        return;
    }
    const auto folder = "/proc/" + std::string(pid);
    std::array<char, limits::text> file;
    const auto size = readlink((folder + "/exe").c_str(), file.data(), file.size());
    if (size > 0) {
        std::string_view path(file.data(), static_cast<std::size_t>(size));
        // The kernel adds this if the program was updated while it ran.
        if (constexpr std::string_view mark = " (deleted)"; path.ends_with(mark)) {
            path.remove_suffix(mark.size());
        }
        prompt.path = clean_honest_line(path, limits::text);
        prompt.program =
            clean_honest_line(prompt.path.substr(prompt.path.rfind('/') + 1), limits::name);
        return;
    }
    if (is_ours(folder)) {
        return;
    }
    std::string name = read_file(folder + "/comm").value_or("");
    name.resize(std::min(name.find('\n'), name.size()));
    prompt.program = clean_honest_line(name, limits::name);
}

void add_subject(Message &message, const std::string &session) {
    message.add("(sa{sv})", "unix-session", 1U, "session-id", "s", session.c_str());
}

} // namespace

bool Admin::Status::ready() {
    read(ready_field);
    return ready_;
}
bool Admin::Status::taken() {
    read(taken_field);
    return taken_;
}
std::size_t Admin::Status::waiting() {
    read(waiting_field);
    return waiting_;
}
bool Admin::Status::asks_at_once() {
    read(asks_at_once_field);
    return asks_at_once_;
}

Admin::Admin(Bus &bus, Options options)
    : bus_(bus), options_(std::move(options)),
      helper_(bus.loop(), options_.helper,
              {.asked = [this](std::string question,
                               bool hidden) { asked(std::move(question), hidden); },
               .said = [this](const std::string &text, bool) { said(text); },
               .ended = [this](PolkitHelper::Outcome outcome) { ended(outcome); }}) {}

Admin::~Admin() {
    stop();
}

void Admin::set_asks_at_once(bool on) {
    set_field(status_, Status::asks_at_once_field, status_.asks_at_once_, on);
}

const std::vector<AdminPrompt> &Admin::prompts() {
    read(prompt_field);
    return shown_;
}

void Admin::start() {
    static const sd_bus_vtable table[] = {
        Bus::Table::start(), Bus::Table::method("BeginAuthentication", "sssa{ss}sa(sa{sv})", ""),
        Bus::Table::method("CancelAuthentication", "s", ""), Bus::Table::end()};
    object_ = bus_.serve(our_path, agent,
                         {.table = table,
                          .call = [this](const Message &call) { receive(call); },
                          .property = nullptr});
    // Without polkit nobody could ask, and the first prompt would come too late.
    name_.emplace(bus_, polkit_name, true, [this](const std::string &owner) { follow(owner); });
}

void Admin::stop() noexcept {
    name_.reset();
    // It may have said yes already, even if we have not heard it.
    if (status_.ready_ || registration_) {
        auto message =
            bus_.method(polkit_, authority_path, authority, "UnregisterAuthenticationAgent");
        add_subject(message, options_.session);
        bus_.send(message.add("s", our_path));
    }
    while (!requests_.empty()) {
        finish(requests_.back().cookie, cancelled, "Minnow shows no prompts anymore");
    }
    follow({});
    object_.reset();
}

// Everything that an earlier polkit knew is worth nothing.
void Admin::follow(const std::string &owner) {
    polkit_ = owner;
    registration_.reset();
    changes_.reset();
    requests_.clear();
    show_next();
    set_field(status_, Status::ready_field, status_.ready_, false);
    set_field(status_, Status::taken_field, status_.taken_, false);
    if (owner.empty()) {
        return;
    }
    // This is also how we hear that another agent has gone.
    changes_ = bus_.match(
        {.sender = owner, .path = authority_path, .interface = authority, .member = "Changed"},
        [this](const Message &) {
            if (!status_.ready_ && !registration_) {
                sign_up();
            }
        });
    sign_up();
}

void Admin::sign_up() {
    if (options_.session.empty()) {
        options_.session = current_session();
    }
    auto message = bus_.method(polkit_, authority_path, authority, "RegisterAuthenticationAgent");
    add_subject(message, options_.session);
    message.add("ss", locale(), our_path);
    registration_ = bus_.call(std::move(message), Bus::patient, [this](const Bus::Reply &reply) {
        registration_.reset();
        set_field(status_, Status::ready_field, status_.ready_, reply.has_value());
        const bool taken = !reply && reply.error().message.contains("already exists");
        set_field(status_, Status::taken_field, status_.taken_, taken);
        if (!reply && !taken && reply.error().message != refusal_) {
            refusal_ = reply.error().message;
            log_problem({"polkit does not let Minnow show password prompts: " + refusal_, 0});
        }
    });
}

void Admin::receive(const Message &call) {
    if (polkit_.empty() || call.sender() != polkit_) {
        bus_.refuse(call, SD_BUS_ERROR_ACCESS_DENIED, "Only polkit may ask for passwords");
        return;
    }
    if (call.member() == "BeginAuthentication") {
        add(call);
        return;
    }
    std::string cookie;
    call.read().read(cookie);
    finish(cookie, cancelled, "The program does not need it anymore");
    bus_.send(Bus::answer(call));
}

void Admin::add(const Message &call) {
    Request request{.cookie = {}, .call = call, .prompt = {}};
    auto &prompt = request.prompt;
    auto reader = call.read();
    std::string_view action;
    std::string_view message;
    std::string_view icon;
    std::string pid;
    bool complete = reader.read(action) && reader.read(message) && reader.read(icon);
    complete = complete && reader.dictionary([&](std::string_view key, Reader &value) {
        std::string_view text;
        if (!value.read(text)) {
            return;
        }
        if (key == "polkit.subject-pid") {
            pid = text;
        } else if (key == "command_line") {
            prompt.command = clean_honest_line(text, limits::text);
        }
    });
    complete = complete && reader.read(request.cookie) && !request.cookie.empty();
    const auto own_user = user_name(getuid());
    complete = complete && reader.array([&](Reader &) {
        reader.inside([&](Reader &) {
            std::string_view kind;
            std::optional<uid_t> uid;
            if (reader.read(kind) && kind == "unix-user") {
                reader.dictionary([&](std::string_view key, Reader &value) {
                    if (key == "uid") {
                        value.read(uid);
                    }
                });
            }
            auto name = uid ? user_name(*uid) : std::string();
            if (!name.empty() && prompt.users.size() < limits::list &&
                !std::ranges::contains(prompt.users, name)) {
                prompt.users.push_back(std::move(name));
            }
        });
    });
    if (!complete || prompt.users.empty()) {
        bus_.refuse(call, failed, "Minnow knows nobody who could give a password for this");
        return;
    }
    if (requests_.size() >= max_requests) {
        bus_.refuse(call, failed, "Too many programs ask for a password");
        return;
    }
    prompt.id = std::to_string(++last_id_);
    prompt.message = clean_honest_line(message, limits::text);
    prompt.action = clean_honest_line(action, limits::name);
    prompt.icon = clean_honest_line(icon, limits::name);
    prompt.user = std::ranges::contains(prompt.users, own_user) ? own_user : prompt.users.front();
    describe_program(pid, prompt);
    requests_.push_back(std::move(request));
    if (requests_.size() == 1) {
        show_next();
    } else {
        update();
    }
}

// Without an error the program gets what it wants.
void Admin::finish(const std::string &cookie, const char *error, const char *text) {
    const auto found = std::ranges::find(requests_, cookie, &Request::cookie);
    if (found == requests_.end()) {
        return;
    }
    if (error) {
        bus_.refuse(found->call, error, text);
    } else {
        bus_.send(Bus::answer(found->call));
    }
    const bool shown = found == requests_.begin();
    requests_.erase(found);
    if (shown) {
        show_next();
    } else {
        update();
    }
}

void Admin::show_next() {
    end_attempt();
    if (!requests_.empty() && status_.asks_at_once_) {
        attempt();
    }
    update();
}

void Admin::end_attempt() noexcept {
    helper_.stop();
    early_answer_.clear();
    early_ = answered_ = cancelling_ = false;
}

// Starts a conversation with PAM. If it ends without an answer, many systems count
// that as a failed login and lock the account after a few of them.
void Admin::attempt() {
    auto &prompt = requests_.front().prompt;
    prompt.question.reset();
    prompt.hidden = true;
    answered_ = false;
    old_info_ = true;
    if (const auto started = helper_.start(prompt.user, requests_.front().cookie); !started) {
        fail(started.error());
    }
}

void Admin::fail(const Error &error) {
    end_attempt();
    auto &prompt = requests_.front().prompt;
    prompt.checking = false;
    prompt.question.reset();
    prompt.problem = AdminProblem::failed;
    prompt.info = error.message;
}

void Admin::send(std::span<const char> text) {
    auto &prompt = requests_.front().prompt;
    prompt.question.reset();
    prompt.checking = answered_ = true;
    if (const auto sent = helper_.answer(text); !sent) {
        fail(sent.error());
    }
}

void Admin::said(const std::string &text) {
    if (cancelled_late()) {
        return;
    }
    auto &info = requests_.front().prompt.info;
    if (std::exchange(old_info_, false)) {
        info.clear();
    }
    if (!info.empty()) {
        info += '\n';
    }
    info += text;
    // The last lines matter most.
    while (info.size() > limits::text) {
        info.erase(0, info.find('\n') + 1);
    }
    update();
}

void Admin::asked(std::string question, bool hidden) {
    auto &prompt = requests_.front().prompt;
    prompt.question = std::move(question);
    prompt.hidden = hidden;
    prompt.checking = false;
    const bool cancelling = cancelling_;
    // It was typed as a password, so it waits while something visible is asked.
    if (early_ && hidden) {
        early_ = false;
        send(early_answer_.bytes());
        early_answer_.clear();
    }
    cancelling_ = cancelling;
    if (!cancelled_late()) {
        update();
    }
}

void Admin::ended(PolkitHelper::Outcome outcome) {
    if (cancelled_late()) {
        return;
    }
    if (outcome == PolkitHelper::Outcome::accepted) {
        finish(std::string(requests_.front().cookie), nullptr, nullptr);
        return;
    }
    auto &prompt = requests_.front().prompt;
    prompt.problem =
        outcome == PolkitHelper::Outcome::refused ? AdminProblem::rejected : AdminProblem::failed;
    prompt.checking = false;
    prompt.question.reset();
    prompt.hidden = true;
    const bool answered = answered_;
    end_attempt();
    if (answered) {
        prompt.rejected += outcome == PolkitHelper::Outcome::refused ? 1 : 0;
        // Without an answer the next one would go the same way, again and again.
        if (status_.asks_at_once_) {
            attempt();
        }
    }
    update();
}

// Carries out a cancel that waited for the helper.
bool Admin::cancelled_late() {
    if (!cancelling_) {
        return false;
    }
    finish(std::string(requests_.front().cookie), cancelled, "The user cancelled it");
    return true;
}

AdminPrompt *Admin::find(const std::string &id) {
    return !requests_.empty() && requests_.front().prompt.id == id ? &requests_.front().prompt
                                                                   : nullptr;
}

Result<void> Admin::answer(const std::string &id, std::span<const char> text, bool known) {
    auto *prompt = find(id);
    if (!prompt || prompt->checking) {
        return {};
    }
    const bool visible = prompt->question && !prompt->hidden;
    if (known && !visible) {
        return failure("A password must come from an entry with password = true, so that no "
                       "config ever knows it");
    }
    if (auto valid = PolkitHelper::check(text); !valid) {
        return valid;
    }
    if (!prompt->question && !early_answer_.insert(0, {text.data(), text.size()})) {
        return failure("There is no safe memory for the password");
    }
    prompt->problem.reset();
    if (old_info_ || !helper_.running()) {
        prompt->info.clear();
    }
    if (prompt->question) {
        send(text);
    } else {
        early_ = prompt->checking = true;
        if (!helper_.running()) {
            attempt();
        }
    }
    update();
    return {};
}

Result<void> Admin::pick_user(const std::string &id, const std::string &user) {
    auto *prompt = find(id);
    if (!prompt || prompt->user == user || cancelling_) {
        return {};
    }
    if (!std::ranges::contains(prompt->users, user)) {
        return failure("The password of \"" + user + "\" is not good enough for this");
    }
    prompt->user = user;
    prompt->rejected = 0;
    prompt->problem.reset();
    prompt->info.clear();
    prompt->checking = false;
    prompt->question.reset();
    prompt->hidden = true;
    end_attempt();
    if (status_.asks_at_once_) {
        attempt();
    }
    update();
    return {};
}

void Admin::cancel(const std::string &id) {
    if (!find(id)) {
        return;
    }
    // Without a question, PAM is busy and will soon ask for the password.
    const bool waits = early_ && helper_.running() && !requests_.front().prompt.question;
    if (!waits || std::exchange(cancelling_, true)) {
        finish(std::string(requests_.front().cookie), cancelled, "The user cancelled it");
    }
}

void Admin::update() {
    shown_.clear();
    if (!requests_.empty()) {
        shown_.push_back(requests_.front().prompt);
    }
    changed(prompt_field);
    set_field(status_, Status::waiting_field, status_.waiting_,
              requests_.empty() ? 0 : requests_.size() - 1);
}

} // namespace minnow
