#include "service/admin_module.hpp"

#include "service/module.hpp"

namespace minnow {
namespace {

class PromptItem final : public api::AdminPrompt {
  public:
    PromptItem(Admin &admin, minnow::AdminPrompt first) : value(std::move(first)), admin_(admin) {}
    // Who asks and for what never changes.
    void set(const minnow::AdminPrompt &next) {
        const auto old = std::exchange(value, next);
        const auto check = [&](Field field, auto member) {
            if (old.*member != value.*member) {
                changed(field);
            }
        };
        using P = minnow::AdminPrompt;
        check(user_field, &P::user);
        check(question_field, &P::question);
        check(hidden_field, &P::hidden);
        check(checking_field, &P::checking);
        check(rejected_field, &P::rejected);
        check(problem_field, &P::problem);
        check(info_field, &P::info);
    }

    std::string id() override { return value.id; }
    std::string message() override { return value.message; }
    std::string action() override { return value.action; }
    std::string icon() override { return value.icon; }
    std::string program() override { return value.program; }
    std::string path() override { return value.path; }
    std::string command() override { return value.command; }
    std::vector<std::string> users() override { return value.users; }
    std::string user() override { return value.user; }
    Result<void> set_user(std::string_view user) override {
        return admin_.pick_user(value.id, std::string(user));
    }
    std::optional<std::string> question() override { return value.question; }
    bool hidden() override { return value.hidden; }
    bool checking() override { return value.checking; }
    std::int64_t rejected() override { return value.rejected; }
    std::optional<api::AdminProblem> problem() override {
        return value.problem ? std::optional(static_cast<api::AdminProblem>(*value.problem))
                             : std::nullopt;
    }
    std::string info() override { return value.info; }

    Result<void> answer(api::Password password) override {
        return admin_.answer(value.id, password.bytes, password.known);
    }
    void cancel() override { admin_.cancel(value.id); }

    minnow::AdminPrompt value;

  private:
    Admin &admin_;
};

class AdminModule final : OnBus, public api::Admin {
  public:
    AdminModule(Loop &loop, minnow::Admin::Options options)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, admin_(*bus, std::move(options)),
          prompts_(
              [this]() -> const auto & { return admin_.prompts(); },
              [this](const auto &value) { return std::make_unique<PromptItem>(admin_, value); }) {}

    bool available() override { return admin_.status().ready(); }
    bool taken() override { return admin_.status().taken(); }
    std::int64_t waiting() override { return static_cast<std::int64_t>(admin_.status().waiting()); }
    bool ask_at_once() override { return admin_.status().asks_at_once(); }
    Result<void> set_ask_at_once(bool on) override {
        admin_.set_asks_at_once(on);
        return {};
    }
    api::AdminPrompt *prompt() override {
        const auto all = prompts_.all<api::AdminPrompt>();
        return all.empty() ? nullptr : all.front();
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    minnow::Admin admin_;
    Objects<PromptItem, minnow::AdminPrompt> prompts_;
};

} // namespace

std::unique_ptr<api::Admin> make_admin(Loop &loop, Admin::Options options) {
    return std::make_unique<AdminModule>(loop, std::move(options));
}

std::unique_ptr<api::Admin> api::Admin::create(Loop &loop) {
    return make_admin(loop, {});
}

} // namespace minnow
