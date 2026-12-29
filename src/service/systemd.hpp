#pragma once

#include "base/error.hpp"

#include <systemd/sd-bus.h>
#include <systemd/sd-login.h>

// Every function of libsystemd that Minnow uses. One that is missing here does
// not link.
// clang-format off
#define MINNOW_SYSTEMD_FUNCTIONS(use) \
    use(sd_bus_add_object_vtable) \
    use(sd_bus_close_unref) \
    use(sd_bus_get_events) \
    use(sd_bus_get_fd) \
    use(sd_bus_get_timeout) \
    use(sd_bus_message_append) \
    use(sd_bus_message_at_end) \
    use(sd_bus_message_close_container) \
    use(sd_bus_message_copy) \
    use(sd_bus_message_enter_container) \
    use(sd_bus_message_exit_container) \
    use(sd_bus_message_get_destination) \
    use(sd_bus_message_get_errno) \
    use(sd_bus_message_get_error) \
    use(sd_bus_message_get_interface) \
    use(sd_bus_message_get_member) \
    use(sd_bus_message_get_path) \
    use(sd_bus_message_get_reply_cookie) \
    use(sd_bus_message_get_sender) \
    use(sd_bus_message_get_type) \
    use(sd_bus_message_new_method_call) \
    use(sd_bus_message_new_method_error) \
    use(sd_bus_message_new_method_return) \
    use(sd_bus_message_new_signal) \
    use(sd_bus_message_open_container) \
    use(sd_bus_message_peek_type) \
    use(sd_bus_message_read) \
    use(sd_bus_message_read_array) \
    use(sd_bus_message_read_basic) \
    use(sd_bus_message_ref) \
    use(sd_bus_message_rewind) \
    use(sd_bus_message_sensitive) \
    use(sd_bus_message_set_allow_interactive_authorization) \
    use(sd_bus_message_set_auto_start) \
    use(sd_bus_message_set_destination) \
    use(sd_bus_message_skip) \
    use(sd_bus_message_unref) \
    use(sd_bus_message_verify_type) \
    use(sd_bus_negotiate_fds) \
    use(sd_bus_new) \
    use(sd_bus_object_path_is_valid) \
    use(sd_bus_process) \
    use(sd_bus_send) \
    use(sd_bus_service_name_is_valid) \
    use(sd_bus_set_address) \
    use(sd_bus_set_bus_client) \
    use(sd_bus_slot_unref) \
    use(sd_bus_start) \
    use(sd_pid_get_session) \
    use(sd_uid_get_display)
// clang-format on

// The library is loaded with the first bus. These pointers have the names of the
// functions, so code in this namespace calls them as usual. They are null until
// then, but everything they work on comes from a bus.
namespace minnow {

#define MINNOW_DECLARE(name) extern decltype(&::name) name;
MINNOW_SYSTEMD_FUNCTIONS(MINNOW_DECLARE)
#undef MINNOW_DECLARE

// Does nothing after the first time. It stays loaded, because messages may live
// longer than their bus.
const Result<void> &load_systemd();

} // namespace minnow
