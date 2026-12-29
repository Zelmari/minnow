#pragma once

#include "base/reactive.hpp"
#include "base/secret.hpp"
#include "service/bus_properties.hpp"
#include "service/polkit_helper.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace minnow {

enum class AdminProblem : std::uint8_t {
    rejected, // the password was wrong, or this user may not do it
    failed,   // nobody could check it
};

// A program wants something that needs a password.
struct AdminPrompt {
    std::string id;
    std::string message; // in the user's language, from polkit
    std::string action;  // org.freedesktop.systemd1.manage-units
    std::string icon;    // the name of one, or empty
    // Who wants it, if that is known. Without a path, another user runs it, and the
    // program has picked its name itself. A program that hides its path has neither.
    std::string program;
    std::string path;
    std::string command; // what pkexec would run, or empty
    // Whose password is good enough, and the one who was picked.
    std::vector<std::string> users;
    std::string user;
    // What the system asks right now. Usually "Password: ".
    std::optional<std::string> question;
    bool hidden = true;
    bool checking = false;
    int rejected = 0; // how many answers
    std::optional<AdminProblem> problem;
    // Every line the system said in this attempt, such as "Place your finger".
    std::string info;
};

// Is asked by polkit when a program needs a password, as the "authentication
// agent" of this session. There can be only one, so Minnow is it only while
// something reads prompts(). Requests are shown one after the other.
class Admin final : public Service {
  public:
    enum : Field { prompt_field };

    // Can be read without becoming the agent.
    class Status final : public Source {
      public:
        enum : Field { ready_field, taken_field, waiting_field, asks_at_once_field };
        // polkit will ask us.
        bool ready();
        // Another program is asked. We are next when it ends.
        bool taken();
        // How many requests come after the one that is shown.
        std::size_t waiting();
        // See set_asks_at_once().
        bool asks_at_once();

      private:
        friend Admin;
        bool ready_ = false;
        bool taken_ = false;
        std::size_t waiting_ = 0;
        bool asks_at_once_ = false;
    };

    struct Options {
        PolkitHelper::Paths helper{};
        // Of the login session. Empty finds out.
        std::string session{};
    };
    Admin(Bus &bus, Options options);
    explicit Admin(Bus &bus) : Admin(bus, Options()) {}
    ~Admin() override;

    Status &status() noexcept { return status_; }
    // The request to show, or none.
    const std::vector<AdminPrompt> &prompts();

    // Whether PAM is asked as soon as a prompt opens, and again after a wrong answer.
    // Then the user sees what it has to say, and a fingerprint is enough. But closing
    // such a prompt often counts as a failed login. Otherwise PAM hears of a prompt
    // only when there is an answer.
    void set_asks_at_once(bool on);

    // These do nothing if the request is gone.
    // Starts an attempt if none is running, and then waits for the first hidden
    // question. While an answer is being checked, others are ignored.
    // known: the config knows it, so it cannot be a password.
    Result<void> answer(const std::string &id, std::span<const char> text, bool known);
    Result<void> pick_user(const std::string &id, const std::string &user);
    // A password that waits for its question goes to PAM first, so that a right one is
    // not counted as a failed login. Then it ends as soon as PAM does anything. A
    // second cancel does not wait.
    void cancel(const std::string &id);

    static constexpr std::size_t max_requests = 16;

  protected:
    void start() override;
    void stop() noexcept override;

  private:
    struct Request {
        std::string cookie;
        Message call;
        AdminPrompt prompt;
    };

    void follow(const std::string &owner);
    void sign_up();
    void receive(const Message &call);
    void add(const Message &call);
    void finish(const std::string &cookie, const char *error, const char *text);
    void show_next();
    void attempt();
    void end_attempt() noexcept;
    void fail(const Error &error);
    void send(std::span<const char> text);
    void said(const std::string &text);
    void asked(std::string question, bool hidden);
    void ended(PolkitHelper::Outcome outcome);
    bool cancelled_late();
    AdminPrompt *find(const std::string &id);
    void update();

    Bus &bus_;
    Options options_;
    Status status_;
    PolkitHelper helper_;
    // A password that came before a hidden question.
    Secret early_answer_;
    bool early_ = false;
    bool answered_ = false; // in this attempt
    bool cancelling_ = false;
    bool old_info_ = false; // the info is from the attempt before
    std::vector<Request> requests_;
    std::vector<AdminPrompt> shown_;
    std::uint64_t last_id_ = 0;
    std::string polkit_;  // its unique name
    std::string refusal_; // why it does not want us, once it has been said
    Bus::Handle object_;
    Bus::Handle changes_;
    Bus::Handle registration_;
    std::optional<NameWatch> name_;
};

} // namespace minnow
