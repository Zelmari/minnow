#include "service/session_requests.hpp"

#include <cstdlib>
#include <utility>

namespace minnow {
namespace {

constexpr const char *login_name = "org.freedesktop.login1";
constexpr const char *login_path = "/org/freedesktop/login1";
// The one of the program that asks, or for a user service the one on the screen.
constexpr const char *own_session = "auto";

} // namespace

SessionRequests::SessionRequests(Bus &system, Events events)
    : bus_(system), events_(std::move(events)),
      service_(system, login_name, false, [this](const std::string &owner) {
          question_.reset();
          signals_.reset();
          if (!owner.empty()) {
              const char *given = std::getenv("XDG_SESSION_ID");
              seen_ = true;
              find(given && *given != '\0' ? given : own_session);
          } else if (!seen_) {
              events_.problem("Nobody can ask to lock the screen: logind is not running");
          }
      }) {}

void SessionRequests::find(const std::string &session) {
    question_ = bus_.call(
        bus_.method(login_name, login_path, "org.freedesktop.login1.Manager", "GetSession")
            .add("s", session.c_str()),
        Bus::patient, [this, session](const Bus::Reply &reply) {
            std::string path;
            if (reply && reply->read().read(path)) {
                listen(path);
            } else if (session != own_session) {
                find(own_session); // the variable can be from another login
            } else {
                events_.problem("logind cannot ask to lock the screen, because it does not know "
                                "this session" +
                                (reply ? std::string() : ": " + reply.error().message));
            }
        });
}

void SessionRequests::listen(const std::string &path) {
    signals_ = bus_.match(
        {.sender = service_.owner(), .path = path, .interface = "org.freedesktop.login1.Session"},
        [this](const Message &signal) {
            // They may destroy this.
            if (signal.member() == "Lock") {
                const auto lock = events_.lock;
                lock();
            } else if (signal.member() == "Unlock") {
                const auto unlock = events_.unlock;
                unlock();
            }
        });
}

} // namespace minnow
