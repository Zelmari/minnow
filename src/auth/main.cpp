#include "auth/protocol.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <malloc.h>
#include <optional>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <string_view>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/uio.h>
#include <unistd.h>

// Checks the password of the user who runs it, and nothing else. minnow-lock
// starts it for each attempt. This is the only program that uses PAM: its
// modules can be anything, so they get a process of their own, which is gone a
// moment later with all its memory.

#ifndef __SANITIZE_ADDRESS__
extern "C" void __libc_free(void *memory) noexcept;

// Overwrites all memory that is given back, also by PAM and its modules, because
// some of them leave the password in there.
extern "C" [[gnu::visibility("default")]] void free(void *memory) noexcept {
    if (memory != nullptr) {
        explicit_bzero(memory, malloc_usable_size(memory));
        __libc_free(memory);
    }
}
#endif

namespace {

using namespace minnow::auth;

constexpr const char *service = "minnow-lock";

struct Pipes {
    int answers = -1;
    int messages = -1;
};

bool read_all(int fd, void *into, std::size_t size) noexcept {
    for (auto *at = static_cast<char *>(into); size > 0;) {
        const auto got = read(fd, at, size);
        if (got > 0) {
            at += got;
            size -= static_cast<std::size_t>(got);
        } else if (got == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

// Small enough for a pipe to take it whole.
bool send(int fd, Kind kind, std::string_view text = {}) noexcept {
    text = text.substr(0, text_limit);
    std::array<char, header_size> header{static_cast<char>(kind),
                                         static_cast<char>(text.size() & 0xff),
                                         static_cast<char>(text.size() >> 8)};
    const std::array<iovec, 2> parts{
        {{header.data(), header.size()}, {const_cast<char *>(text.data()), text.size()}}};
    ssize_t sent = 0;
    do {
        sent = writev(fd, parts.data(), parts.size());
    } while (sent < 0 && errno == EINTR);
    return sent == static_cast<ssize_t>(header.size() + text.size());
}

// The lock screen is gone, or the user has given up. No module may hear of it: some
// count a conversation that fails as a wrong password, and lock the account.
[[noreturn]] void leave() noexcept {
    _exit(1);
}

// Reads straight into the memory that PAM takes over, so there is one copy.
char *read_answer(int fd) noexcept {
    std::array<unsigned char, 2> length{};
    if (!read_all(fd, length.data(), length.size())) {
        leave();
    }
    const std::size_t size = length[0] | static_cast<std::size_t>(length[1]) << 8;
    if (size > answer_limit) {
        return nullptr;
    }
    auto *answer = static_cast<char *>(std::calloc(size + 1, 1));
    if (answer == nullptr) {
        return nullptr;
    }
    // Never written to the disk. Fails only if the user may lock no memory at all.
    static_cast<void>(mlock(answer, size + 1));
    if (!read_all(fd, answer, size)) {
        leave();
    }
    if (std::memchr(answer, 0, size) != nullptr) {
        std::free(answer);
        return nullptr;
    }
    return answer;
}

// PAM calls this for its questions and messages.
int converse(int count, const pam_message **messages, pam_response **responses,
             void *data) noexcept {
    const auto &pipes = *static_cast<const Pipes *>(data);
    if (count <= 0 || count > PAM_MAX_NUM_MSG) {
        return PAM_CONV_ERR;
    }
    auto *answers = static_cast<pam_response *>(
        std::calloc(static_cast<std::size_t>(count), sizeof(pam_response)));
    if (answers == nullptr) {
        return PAM_BUF_ERR;
    }
    const auto tell = [&](Kind kind, std::string_view text) {
        if (!send(pipes.messages, kind, text)) {
            leave();
        }
    };
    const auto handle = [&](int i) {
        const char *given = messages[i]->msg;
        const std::string_view text = given == nullptr ? "" : given;
        switch (messages[i]->msg_style) {
        case PAM_PROMPT_ECHO_OFF:
        case PAM_PROMPT_ECHO_ON:
            tell(messages[i]->msg_style == PAM_PROMPT_ECHO_OFF ? Kind::ask_hidden
                                                               : Kind::ask_visible,
                 text);
            answers[i].resp = read_answer(pipes.answers);
            return answers[i].resp != nullptr;
        case PAM_ERROR_MSG:
            tell(Kind::error, text);
            return true;
        case PAM_TEXT_INFO:
            tell(Kind::info, text);
            return true;
        default:
            return false;
        }
    };
    for (int i = 0; i < count; ++i) {
        if (!handle(i)) {
            for (int j = 0; j < count; ++j) {
                std::free(answers[j].resp);
            }
            std::free(answers);
            return PAM_CONV_ERR;
        }
    }
    *responses = answers;
    return PAM_SUCCESS;
}

// Nobody may look into this process, and nothing of it ends up in a file.
void hide() noexcept {
    prctl(PR_SET_DUMPABLE, 0);
    const rlimit none{0, 0};
    setrlimit(RLIMIT_CORE, &none);
}

// Keeps the pipes from the programs that modules start, and from modules that
// print something.
std::optional<Pipes> take_pipes() noexcept {
    const Pipes pipes{.answers = fcntl(answers_fd, F_DUPFD_CLOEXEC, messages_fd + 1),
                      .messages = messages_fd};
    const int nothing = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (pipes.answers < 0 || nothing < 0 || fcntl(messages_fd, F_SETFD, FD_CLOEXEC) != 0 ||
        dup2(nothing, STDIN_FILENO) < 0 || dup2(nothing, STDOUT_FILENO) < 0) {
        return std::nullopt;
    }
    return pipes;
}

int start(const char *name, const pam_conv &conversation, pam_handle_t **pam) noexcept {
#ifdef MINNOW_TEST_PAM
    // Only in the program for tests.
    return pam_start_confdir(service, name, &conversation, std::getenv("MINNOW_TEST_PAM"), pam);
#else
    // Used if nobody has installed a file for minnow-lock. Without one, PAM would
    // refuse every password.
    constexpr const char *other_service = "login";
    const bool installed = access("/etc/pam.d/minnow-lock", F_OK) == 0 ||
                           access("/usr/lib/pam.d/minnow-lock", F_OK) == 0;
    return pam_start(installed ? service : other_service, name, &conversation, pam);
#endif
}

// Whether PAM still means the user who runs this. Modules may change the name.
bool same_user(pam_handle_t *pam) noexcept {
    const void *name = nullptr;
    if (pam_get_item(pam, PAM_USER, &name) != PAM_SUCCESS || name == nullptr) {
        return false;
    }
    const auto *user = getpwnam(static_cast<const char *>(name));
    return user != nullptr && user->pw_uid == getuid();
}

} // namespace

int main(int argc, char ** /*arguments*/) {
    hide();
    pollfd reader{.fd = messages_fd, .events = POLLOUT, .revents = 0};
    if (argc != 1 || fcntl(messages_fd, F_GETFD) < 0) {
        std::fputs("minnow-auth checks passwords for minnow-lock, which starts it by itself.\n",
                   stderr);
        return 2;
    }
    // Ends together with the lock screen, even if a module hangs.
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (poll(&reader, 1, 0) < 0 || (reader.revents & POLLERR) != 0) {
        return 2;
    }
    auto pipes = take_pipes();
    if (!pipes) {
        return 2;
    }
    const auto *user = getpwuid(getuid());
    if (user == nullptr) {
        send(pipes->messages, Kind::failed, "This user has no account");
        return 1;
    }
    const pam_conv conversation{.conv = converse, .appdata_ptr = &*pipes};
    pam_handle_t *pam = nullptr;
    int result = start(user->pw_name, conversation, &pam);
    if (result != PAM_SUCCESS) {
        send(pipes->messages, Kind::failed, pam_strerror(pam, result));
        return 1;
    }
    result = pam_authenticate(pam, 0);
    if (result == PAM_SUCCESS && !same_user(pam)) {
        result = PAM_USER_UNKNOWN;
    }
    if (result == PAM_SUCCESS) {
        // Renews tickets for network drives and the like. Unlocking does not
        // depend on it, nor on whether the account may start new sessions.
        pam_setcred(pam, PAM_REFRESH_CRED);
    }
    const char *reason = pam_strerror(pam, result);
    switch (result) {
    case PAM_SUCCESS:
        send(pipes->messages, Kind::accepted);
        break;
    case PAM_AUTH_ERR:
    case PAM_USER_UNKNOWN:
    case PAM_MAXTRIES:
    case PAM_PERM_DENIED:
    case PAM_CRED_INSUFFICIENT:
        send(pipes->messages, Kind::refused);
        break;
    default:
        send(pipes->messages, Kind::failed, reason == nullptr ? "" : reason);
    }
    pam_end(pam, result);
    return result == PAM_SUCCESS ? 0 : 1;
}
