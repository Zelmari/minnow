// A PAM module that does what its line in the test's PAM file says, step by step:
//
//     auth required pam_actor.so [ask=Password: ] expect=secret

#include "support/memory_search.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace {

int run(pam_handle_t *pam, int count, const char **steps) {
    std::string answer;
    const auto ask = [&](int style, const std::string &question) {
        char *given = nullptr;
        const int result = pam_prompt(pam, style, &given, "%s", question.c_str());
        answer = given == nullptr ? "" : given;
        if (given != nullptr) {
            explicit_bzero(given, std::strlen(given));
            std::free(given);
        }
        return result;
    };
    for (int i = 0; i < count; ++i) {
        const std::string step = steps[i];
        const auto equals = step.find('=');
        const std::string name = step.substr(0, equals);
        const std::string value = equals == std::string::npos ? "" : step.substr(equals + 1);
        if (name == "ask" || name == "see") {
            const int result = ask(name == "ask" ? PAM_PROMPT_ECHO_OFF : PAM_PROMPT_ECHO_ON, value);
            if (result != PAM_SUCCESS) {
                // Where others would count a wrong password.
                if (const char *file = std::getenv("MINNOW_TEST_COUNT")) {
                    close(open(file, O_WRONLY | O_CREAT | O_CLOEXEC, 0600));
                }
                return result;
            }
        } else if (name == "drop") {
            // Like modules that do not clean up.
            char *given = nullptr;
            pam_prompt(pam, PAM_PROMPT_ECHO_OFF, &given, "%s", value.c_str());
            std::free(given);
        } else if (name == "expect") {
            if (answer != value) {
                return PAM_AUTH_ERR;
            }
        } else if (name == "token") {
            const char *token = nullptr;
            if (pam_get_authtok(pam, PAM_AUTHTOK, &token, nullptr) != PAM_SUCCESS) {
                return PAM_AUTH_ERR;
            }
            pam_set_item(pam, PAM_AUTHTOK, nullptr);
        } else if (name == "search") {
            pam_info(pam, "found %d", minnow::test::count_in_memory(value));
        } else if (name == "say") {
            pam_info(pam, "%s", value.c_str());
        } else if (name == "complain") {
            pam_error(pam, "%s", value.c_str());
        } else if (name == "flood") {
            while (pam_error(pam, "%s", std::string(400, 'x').c_str()) == PAM_SUCCESS) {
            }
        } else if (name == "print") {
            std::puts(value.c_str());
            std::fflush(stdout);
        } else if (name == "descriptors") {
            // What a program started by this module would get.
            std::string open;
            for (int fd = 0; fd < 64; ++fd) {
                if (const int flags = fcntl(fd, F_GETFD); flags >= 0 && (flags & FD_CLOEXEC) == 0) {
                    open += std::to_string(fd) + " ";
                }
            }
            pam_info(pam, "%s", open.c_str());
        } else if (name == "wait") {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::stoi(value)));
        } else if (name == "hang") {
            // Not even a polite request ends it.
            std::signal(SIGTERM, SIG_IGN);
            for (;;) {
                pause();
            }
        } else if (name == "crash") {
            std::raise(SIGKILL);
        } else if (name == "leave") {
            std::_Exit(0);
        } else if (name == "user") {
            pam_set_item(pam, PAM_USER, value.c_str());
        } else if (name == "result") {
            return std::stoi(value);
        } else {
            return PAM_MODULE_UNKNOWN;
        }
    }
    return PAM_SUCCESS;
}

} // namespace

extern "C" [[gnu::visibility("default")]] int pam_sm_authenticate(pam_handle_t *pam, int /*flags*/,
                                                                  int count, const char **steps) {
    return run(pam, count, steps);
}

extern "C" [[gnu::visibility("default")]] int
pam_sm_setcred(pam_handle_t * /*pam*/, int /*flags*/, int /*count*/, const char ** /*steps*/) {
    return PAM_SUCCESS;
}
