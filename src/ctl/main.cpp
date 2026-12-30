#include "base/fd.hpp"
#include "base/limits.hpp"
#include "ctl/protocol.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <span>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>

namespace minnow::ctl {
namespace {

enum class Code : int { success = 0, failed = 1, wrong_usage = 2, not_running = 3 };

constexpr const char *usage =
    R"(Usage: minnowctl COMMAND

  reload                 Load the config again
  quit                   End Minnow
  status [--json]        What is on screen, and what is wrong with the config
  tree [WINDOW]          The elements of all windows, or of one, as JSON
  call NAME [TEXT...]    Run a command that the config added with minnow.command()
  --version              Print the version of minnowctl

It ends with 0 if that worked, with 1 if not, with 2 if it was called in a wrong
way, and with 3 if Minnow is not running.
)";

using Clock = std::chrono::steady_clock;
// A config may take a while to check.
constexpr auto patience = std::chrono::seconds(40);
// Taking a request needs no time, unless Minnow hangs.
constexpr timeval request_patience{.tv_sec = 2, .tv_usec = 0};

struct Failure {
    Code code;
    std::string message;
};

std::unexpected<Failure> fail(Code code, std::string message) {
    return std::unexpected(Failure{code, std::move(message)});
}

std::expected<std::string, Failure> exchange(std::string_view request) {
    const auto path = socket_path();
    if (!path) {
        return fail(Code::not_running, path.error().message);
    }
    const Fd fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path->c_str(), path->size() + 1);
    if (!fd ||
        setsockopt(fd.get(), SOL_SOCKET, SO_SNDTIMEO, &request_patience,
                   sizeof(request_patience)) != 0 ||
        connect(fd.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
        if (errno == EAGAIN) {
            return fail(Code::failed, "Minnow does not answer");
        }
        return fail(Code::not_running,
                    errno == ENOENT || errno == ECONNREFUSED
                        ? "Minnow is not running on this display"
                        : "Could not reach Minnow: " + std::string(std::strerror(errno)));
    }
    while (!request.empty()) {
        const auto sent = send(fd.get(), request.data(), request.size(), MSG_NOSIGNAL);
        if (sent < 0 && errno != EINTR) {
            return fail(Code::failed, errno == EAGAIN ? "Minnow does not answer"
                                                      : "Minnow has closed the connection");
        }
        request.remove_prefix(sent > 0 ? static_cast<std::size_t>(sent) : 0);
    }
    std::string reply;
    const auto deadline = Clock::now() + patience;
    while (!reply.ends_with('\n')) {
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        pollfd wait{.fd = fd.get(), .events = POLLIN, .revents = 0};
        const int count = left > 0 ? poll(&wait, 1, static_cast<int>(left)) : 0;
        if (count == 0) {
            return fail(Code::failed, "Minnow does not answer");
        }
        char buffer[16384];
        const auto size = count < 0 ? -1 : recv(fd.get(), buffer, sizeof(buffer), 0);
        if (size < 0 && errno == EINTR) {
            continue;
        }
        if (size <= 0) {
            return fail(Code::failed, "Minnow has ended before it answered");
        }
        reply.append(buffer, static_cast<std::size_t>(size));
    }
    return reply;
}

void print(std::string_view text, std::FILE *file = stdout) {
    std::fwrite(text.data(), 1, text.size(), file);
    if (!text.empty() && !text.ends_with('\n')) {
        std::fputc('\n', file);
    }
}

void print_status(yyjson_val *status) {
    const auto text = [](yyjson_val *object, const char *key) {
        return std::string(text_of(yyjson_obj_get(object, key)));
    };
    print("Config: " + text(status, "config"));
    std::size_t index = 0, count = 0;
    yyjson_val *entry = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(status, "windows"), index, count, entry) {
        const auto monitor = text(entry, "monitor");
        std::printf("Window: %s, %s, %dx%d%s%s\n", text(entry, "id").c_str(),
                    text(entry, "kind").c_str(), yyjson_get_int(yyjson_obj_get(entry, "width")),
                    yyjson_get_int(yyjson_obj_get(entry, "height")), monitor.empty() ? "" : " on ",
                    monitor.c_str());
    }
    yyjson_val *gpu = yyjson_obj_get(status, "gpu");
    std::string needs;
    yyjson_arr_foreach(yyjson_obj_get(gpu, "reasons"), index, count, entry) {
        needs += (needs.empty() ? " for " : ", ") + text(entry, "need") + " (" +
                 text(entry, "place") + ")";
    }
    const auto problem = text(gpu, "problem");
    print("Graphics driver: " + (!problem.empty() ? "not used. " + problem
                                 : yyjson_get_bool(yyjson_obj_get(gpu, "loaded"))
                                     ? "loaded" + (needs.empty() ? ", but not needed now" : needs)
                                 : needs.empty() ? std::string("not loaded")
                                                 : "not loaded now, but needed" + needs));
    yyjson_arr_foreach(yyjson_obj_get(status, "commands"), index, count, entry) {
        print("Command: " + std::string(text_of(entry)));
    }
    yyjson_arr_foreach(yyjson_obj_get(status, "problems"), index, count, entry) {
        print("Problem: " + std::string(text_of(entry)));
    }
}

int end(const Failure &failure) {
    print("minnowctl: " + failure.message, stderr);
    return static_cast<int>(failure.code);
}

int run(std::span<char *const> arguments) {
    const std::string_view method = arguments.empty() ? "" : arguments.front();
    if (method == "--help" || method == "-h") {
        print(usage);
        return EXIT_SUCCESS;
    }
    if (method == "--version" && arguments.size() == 1) {
        print("minnowctl " MINNOW_VERSION "\n");
        return EXIT_SUCCESS;
    }
    const auto rest = arguments.subspan(arguments.empty() ? 0 : 1);
    const bool json =
        method == "status" && rest.size() == 1 && rest[0] == std::string_view("--json");
    const bool known = (method == "reload" || method == "quit") ? rest.empty()
                       : method == "status"                     ? rest.empty() || json
                       : method == "tree"                       ? rest.size() <= 1
                                                                : method == "call" && !rest.empty();
    if (!known) {
        print(usage, stderr);
        return static_cast<int>(Code::wrong_usage);
    }

    const NewDocument doc(yyjson_mut_doc_new(nullptr));
    auto *root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    yyjson_mut_obj_add_int(doc.get(), root, "v", version);
    yyjson_mut_obj_add_int(doc.get(), root, "id", 1);
    yyjson_mut_obj_add_strn(doc.get(), root, "method", method.data(), method.size());
    auto *params = yyjson_mut_obj_add_obj(doc.get(), root, "params");
    if (method == "tree" && !rest.empty()) {
        yyjson_mut_obj_add_str(doc.get(), params, "window", rest[0]);
    } else if (method == "call") {
        yyjson_mut_obj_add_str(doc.get(), params, "name", rest[0]);
        auto *list = yyjson_mut_obj_add_arr(doc.get(), params, "arguments");
        for (const char *argument : rest.subspan(1)) {
            yyjson_mut_arr_add_str(doc.get(), list, argument);
        }
    }
    const auto request = to_text(doc.get()) + "\n";
    if (request.size() > limits::message) {
        return end({Code::wrong_usage, "This is too long"});
    }
    const auto answer = exchange(request);
    if (!answer) {
        return end(answer.error());
    }
    const auto reply = parse(*answer);
    auto *top = yyjson_doc_get_root(reply.get());
    if (!yyjson_is_true(yyjson_obj_get(top, "ok"))) {
        const auto message = text_of(yyjson_obj_get(yyjson_obj_get(top, "error"), "message"));
        return end(
            {Code::failed, message.empty() ? "Could not read the answer" : std::string(message)});
    }
    auto *result = yyjson_obj_get(top, "result");
    if (method == "status" && !json) {
        print_status(result);
    } else if (method == "status" || method == "tree") {
        print(to_pretty_text(method == "tree" ? yyjson_obj_get(result, "windows") : result));
    } else if (method == "call") {
        print(text_of(yyjson_obj_get(result, "text")));
    } else if (method == "reload") {
        print(text_of(yyjson_obj_get(result, "problems")), stderr); // only warnings
    }
    return EXIT_SUCCESS;
}

} // namespace
} // namespace minnow::ctl

int main(int argc, char **argv) {
    return minnow::ctl::run(std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
}
