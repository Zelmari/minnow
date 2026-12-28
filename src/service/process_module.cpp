#include "service/process_module.hpp"

#include "base/files.hpp"
#include "base/process.hpp"
#include "service/app_scope.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace minnow {
namespace {

class ProcessModule;

// Belongs to the module. It is destroyed once it has ended with everything it
// started and no config has a handle, or when the part of the config that
// started it goes away.
class RunningProgram final : public api::Program {
  public:
    explicit RunningProgram(ProcessModule &module) : module_(module) {}
    ~RunningProgram() override { leave(); }

    std::int64_t id() override { return id_; }
    bool running() override { return process_.running(); }
    Result<void> write(std::string_view text) override { return process_.write(text); }
    void close_input() override { process_.close_input(); }
    void stop() override { process_.stop(); }

    void started(Process process) {
        process_ = std::move(process);
        id_ = process_.pid();
    }
    // What it left in the background still belongs to the part of the config.
    void ended() noexcept;
    bool unused() const noexcept {
        return !wanted_ || (!held() && !process_.running() && !process_.left_others());
    }

    void belong_to(Scope &scope) override {
        if (!tie_ && process_.running()) {
            scope_ = &scope;
            tie_ = &scope.add<Tie>(*this);
        }
    }

  private:
    // Lies in the scope and goes away with it.
    class Tie final : public Owned {
      public:
        explicit Tie(RunningProgram &program) : program_(&program) {}
        ~Tie() override { end(); }
        void cut() noexcept { program_ = nullptr; }

      private:
        void retire() noexcept override { end(); }
        void end() noexcept {
            if (program_) {
                std::exchange(program_, nullptr)->abandon();
            }
        }
        RunningProgram *program_;
    };

    void leave() noexcept {
        if (tie_) {
            tie_->cut();
            scope_->remove(*std::exchange(tie_, nullptr));
        }
    }
    void abandon() noexcept;
    void let_go() noexcept override;

    ProcessModule &module_;
    Process process_;
    std::int64_t id_ = 0;
    Scope *scope_ = nullptr;
    Tie *tie_ = nullptr;
    bool wanted_ = true;
};

Result<Command> to_command(const std::optional<std::vector<std::string>> &arguments,
                           const std::optional<std::string> &shell,
                           const std::optional<std::string> &folder,
                           const std::optional<Data> &environment) {
    if (arguments.has_value() == shell.has_value()) {
        return failure("Give a program either as 'command' or as a line for the 'shell'");
    }
    if (arguments && (arguments->empty() || arguments->front().empty())) {
        return failure("'command' is empty");
    }
    Command command = shell ? Command::shell(*shell) : Command{.arguments = *arguments};
    auto path = full_path(folder.value_or("~"));
    if (!path) {
        return std::unexpected(path.error());
    }
    command.folder = std::move(*path);
    if (!environment) {
        return command;
    }
    const auto *table = std::get_if<Data::Table>(&environment->value);
    if (!table) {
        return failure("'environment' must be a table with names");
    }
    for (const auto &[name, value] : *table) {
        Command::Variable variable{name};
        if (const auto *text = std::get_if<std::string>(&value.value)) {
            variable.value = *text;
        } else if (const auto *number = std::get_if<std::int64_t>(&value.value)) {
            variable.value = std::to_string(*number);
        } else if (const auto *yes = std::get_if<bool>(&value.value); !yes || *yes) {
            return failure("'" + name + "' in 'environment' must be a string or false");
        }
        command.environment.push_back(std::move(variable));
    }
    return command;
}

class ProcessModule final : public api::Process {
  public:
    ProcessModule(Loop &loop, std::function<std::string()> activation_token)
        : activation_token_(std::move(activation_token)), commands_(loop), scopes_(loop),
          sweep_(loop, [this] {
              std::erase_if(programs_, [](const auto &program) { return program->unused(); });
          }) {}

    Result<api::Program *> run(const api::ProcessRunOptions &options) override {
        const auto command =
            to_command(options.command, options.shell, options.folder, options.environment);
        if (!command) {
            return std::unexpected(command.error());
        }
        auto program = std::make_unique<RunningProgram>(*this);
        minnow::Process::Options wanted{
            .on_line = options.on_line.value_or(nullptr),
            .on_error_line = options.on_error_line.value_or(nullptr),
            .on_exit =
                [target = program.get(), hear = options.on_exit.value_or(nullptr)](Exit exit) {
                    // The config may drop the program in here.
                    target->ended();
                    if (hear) {
                        hear(convert(std::move(exit)));
                    }
                },
            .collect = options.on_exit && options.keep_output && !options.on_line &&
                       !options.on_error_line,
            .input = options.input || options.keep_input,
            .time_limit = std::chrono::duration_cast<Loop::Duration>(
                std::chrono::duration<double>(options.time_limit.value_or(0)))};
        auto process = commands_.start(*command, std::move(wanted));
        if (!process) {
            return std::unexpected(process.error());
        }
        if (options.input) {
            // A program may end without reading it. That is no mistake.
            if (auto written = process->write(*options.input);
                !written && written.error().code != EPIPE) {
                return std::unexpected(written.error());
            }
            if (!options.keep_input) {
                process->close_input();
            }
        }
        program->started(std::move(*process));
        programs_.push_back(std::move(program));
        return programs_.back().get();
    }

    Result<void> launch(const api::ProcessLaunchOptions &options) override {
        auto command =
            to_command(options.command, options.shell, options.folder, options.environment);
        if (!command) {
            return std::unexpected(command.error());
        }
        if (activation_token_) {
            command->add_activation_token(activation_token_());
        }
        const auto started = commands_.launch(*command);
        if (!started) {
            return std::unexpected(started.error());
        }
        const auto &program = command->arguments.front();
        scopes_.add(*started, std::string_view(program).substr(program.rfind('/') + 1));
        return {};
    }

    // Not at once, because this can happen inside a program's own code.
    void clean_up() noexcept { sweep_.start({}); }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    static api::Exit convert(Exit exit) {
        api::Exit result{.ok = exit.ok(),
                         .code = exit.code,
                         .signal = exit.signal,
                         .timed_out = exit.timed_out,
                         .too_much_output = exit.too_much_output,
                         .output = std::move(exit.output),
                         .errors = std::move(exit.errors)};
        (exit.signal == 0 ? result.signal : result.code).reset();
        return result;
    }

    std::function<std::string()> activation_token_;
    Commands commands_;
    AppScopes scopes_;
    std::vector<std::unique_ptr<RunningProgram>> programs_;
    Loop::Timer sweep_;
};

void RunningProgram::ended() noexcept {
    if (!process_.left_others()) {
        leave();
    }
    changed(running_field);
    // Others may have left something that has ended since.
    module_.clean_up();
}

void RunningProgram::abandon() noexcept {
    tie_ = nullptr;
    wanted_ = false;
    // Stops it, and nobody hears of it any more.
    process_ = {};
    changed(running_field);
    module_.clean_up();
}

void RunningProgram::let_go() noexcept {
    if (!process_.running()) {
        module_.clean_up();
    }
}

} // namespace

std::unique_ptr<api::Process> make_process_module(Loop &loop,
                                                  std::function<std::string()> activation_token) {
    return std::make_unique<ProcessModule>(loop, std::move(activation_token));
}

std::unique_ptr<api::Process> api::Process::create(Loop &loop) {
    return make_process_module(loop, {});
}

} // namespace minnow
