#pragma once

#include "service/bus_properties.hpp"

#include <functional>
#include <string>
#include <string_view>

namespace minnow {

// Hears when somebody asks logind to lock or unlock the session of the user, as
// "loginctl lock-session" does.
class SessionRequests {
  public:
    struct Events {
        std::function<void()> lock;
        std::function<void()> unlock;
        std::function<void(std::string_view)> problem;
    };
    SessionRequests(Bus &system, Events events);

  private:
    void find(const std::string &session);
    void listen(const std::string &path);

    Bus &bus_;
    Events events_;
    bool seen_ = false; // logind
    Bus::Handle question_, signals_;
    // Last, because it calls back.
    NameWatch service_;
};

} // namespace minnow
