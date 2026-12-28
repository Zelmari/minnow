#include "service/app_scope.hpp"

#include "base/process.hpp"
#include "base/utf8.hpp"

#include <algorithm>
#include <cstdlib>
#include <unistd.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;

constexpr auto service = "org.freedesktop.systemd1";
constexpr auto path = "/org/freedesktop/systemd1";
constexpr auto interface = "org.freedesktop.systemd1.Manager";

constexpr int most_rounds = 3;
constexpr auto patience_at_exit = 500ms;

// systemd makes this folder when it runs for a user.
bool has_user_manager() {
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    return runtime && *runtime == '/' &&
           access((std::string(runtime) + "/systemd").c_str(), F_OK) == 0;
}

void add_processes(Message &message, const std::vector<pid_t> &processes) {
    message.open('a', "u");
    for (const auto process : processes) {
        message.add("u", static_cast<std::uint32_t>(process));
    }
    message.close();
}

} // namespace

std::string AppScopes::unit_name(std::string_view name, pid_t program, int attempt) {
    constexpr std::size_t longest = 255;
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result = "app-minnow-";
    const auto end = "-" + std::to_string(program) +
                     (attempt > 1 ? "_" + std::to_string(attempt) : "") + ".scope";
    for (const char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == ':' || c == '_' || c == '.';
        if (result.size() + (plain ? 1 : 4) + end.size() > longest) {
            break;
        }
        if (plain) {
            result += c;
        } else {
            result += "\\x";
            result += digits[byte >> 4U];
            result += digits[byte & 0xFU];
        }
    }
    return result + end;
}

AppScopes::~AppScopes() {
    const auto deadline = Loop::Clock::now() + patience_at_exit;
    while (!jobs_.empty() && bus_->wait(deadline)) {
    }
}

void AppScopes::add(pid_t program, std::string_view name) {
    if (!has_user_manager()) {
        return;
    }
    remove(program); // an older one with this number has ended
    if (!bus_) {
        bus_ = Bus::shared(loop_, Bus::Kind::session);
    }
    if (!finished_) {
        // systemd tells whoever asked for something when it is done.
        finished_ = bus_->match(
            {.path = path, .interface = interface, .member = "JobRemoved"},
            [this](const Message &message) {
                auto reader = message.read();
                std::string_view unit, result;
                if (reader.skip() && reader.skip() && reader.read(unit) && reader.read(result)) {
                    const auto job = std::ranges::find_if(
                        jobs_, [&](const auto &it) { return it->unit == unit; });
                    if (job == jobs_.end()) {
                        return;
                    }
                    if (result == "done") {
                        collect(**job);
                    } else {
                        start_again(**job);
                    }
                }
            });
    }
    jobs_.push_back(std::make_unique<Job>(Job{.program = program, .name = std::string(name)}));
    limit_.start(Bus::patient, 1s);
    start(*jobs_.back(), {program});
}

void AppScopes::start(Job &job, const std::vector<pid_t> &processes) {
    job.unit = unit_name(job.name, job.program, job.round);
    auto message = bus_->method(service, path, interface, "StartTransientUnit");
    message.add("ss", job.unit.c_str(), "fail").open('a', "(sv)");
    message.add("(sv)", "Description", "s", clean_line(job.name, 200).c_str());
    message.add("(sv)", "Slice", "s", "app.slice");
    // Leaves nothing behind when a program ends badly.
    message.add("(sv)", "CollectMode", "s", "inactive-or-failed");
    // Without this, systemd lets nobody add processes later, see collect().
    message.add("(sv)", "DelegateControllers", "as", 0U);
    message.open('r', "sv").add("s", "PIDs").open('v', "au");
    add_processes(message, processes);
    message.close().close().close().add("a(sa(sv))", 0U);
    job.call = bus_->call(
        std::move(message), Bus::patient,
        [this, program = job.program](const Bus::Reply &reply) { started(program, reply); });
}

void AppScopes::started(pid_t program, const Bus::Reply &reply) {
    // If it worked, the rest happens when the scope is there.
    if (auto *job = find(program); job && !reply) {
        failed(*job, reply.error());
    }
}

void AppScopes::failed(Job &job, const BusError &error) {
    if (error.unavailable() || error.timed_out() || error.denied()) {
        remove(job.program);
    } else {
        start_again(job);
    }
}

void AppScopes::start_again(Job &job) {
    const auto processes = launched_processes(job.program);
    if (processes.empty() || job.round >= most_rounds) {
        remove(job.program);
        return;
    }
    ++job.round;
    start(job, processes);
}

void AppScopes::collect(Job &job) {
    const auto processes = launched_processes(job.program);
    if (processes.empty() || job.round++ >= most_rounds) {
        remove(job.program);
        return;
    }
    auto message = bus_->method(service, path, interface, "AttachProcessesToUnit");
    message.add("ss", job.unit.c_str(), "");
    add_processes(message, processes);
    job.call = bus_->call(std::move(message), Bus::patient,
                          [this, program = job.program](const Bus::Reply &reply) {
                              auto *job = find(program);
                              if (job && reply) {
                                  collect(*job);
                              } else if (job) {
                                  failed(*job, reply.error());
                              }
                          });
}

AppScopes::Job *AppScopes::find(pid_t program) noexcept {
    const auto job =
        std::ranges::find_if(jobs_, [&](const auto &it) { return it->program == program; });
    return job == jobs_.end() ? nullptr : job->get();
}

void AppScopes::remove(pid_t program) {
    std::erase_if(jobs_, [&](const auto &job) { return job->program == program; });
    if (jobs_.empty()) {
        limit_.stop();
        finished_.reset();
    }
}

void AppScopes::forget_all() noexcept {
    jobs_.clear();
    finished_.reset();
}

} // namespace minnow
