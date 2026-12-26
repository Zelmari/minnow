#include "service/device_events.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <linux/filter.h>
#include <linux/netlink.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <vector>

namespace minnow {
namespace {

// Messages from udev start with a fixed header. Its numbers are in network
// byte order, which is also how a socket filter reads them.
constexpr std::uint32_t magic_offset = 8;
constexpr std::uint32_t magic = 0xfeedcafe;
constexpr std::uint32_t kind_offset = 24;
constexpr unsigned udev_group = 2;

// MurmurHash2, which udev uses for the kind of a device.
std::uint32_t hash(std::string_view text) {
    constexpr std::uint32_t factor = 0x5bd1e995;
    const auto byte = [&](std::size_t i) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(text[i]));
    };
    auto result = static_cast<std::uint32_t>(text.size());
    std::size_t at = 0;
    for (; at + 4 <= text.size(); at += 4) {
        std::uint32_t part = byte(at) | byte(at + 1) << 8 | byte(at + 2) << 16 | byte(at + 3) << 24;
        part *= factor;
        part ^= part >> 24;
        result = (result * factor) ^ (part * factor);
    }
    const auto rest = text.size() - at;
    for (std::size_t i = 0; i < rest; ++i) {
        result ^= byte(at + i) << (8 * i);
    }
    if (rest > 0) {
        result *= factor;
    }
    result ^= result >> 13;
    result *= factor;
    return result ^ (result >> 15);
}

bool filter(int socket, std::initializer_list<std::string_view> kinds) {
    std::vector<sock_filter> program{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, magic_offset),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, magic, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, 0),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, kind_offset),
    };
    for (const auto kind : kinds) {
        program.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, hash(kind), 0, 1));
        program.push_back(BPF_STMT(BPF_RET | BPF_K, 0xffffffff));
    }
    program.push_back(BPF_STMT(BPF_RET | BPF_K, 0));
    const sock_fprog code{.len = static_cast<unsigned short>(program.size()),
                          .filter = program.data()};
    return setsockopt(socket, SOL_SOCKET, SO_ATTACH_FILTER, &code, sizeof(code)) == 0;
}

} // namespace

Result<DeviceEvents> DeviceEvents::listen(Loop &loop, std::initializer_list<std::string_view> kinds,
                                          std::function<void()> callback, Fd socket) {
    DeviceEvents events;
    const bool real = !socket;
    if (real) {
        socket.reset(
            ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT));
    }
    // The filter comes first, so that nothing unwanted gets in.
    if (!socket || !filter(socket.get(), kinds)) {
        return system_failure("Could not listen for device changes", errno);
    }
    if (real) {
        sockaddr_nl address{};
        address.nl_family = AF_NETLINK;
        address.nl_groups = udev_group;
        if (bind(socket.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) !=
            0) {
            return system_failure("Could not listen for device changes", errno);
        }
    }
    auto watch = loop.watch(socket.get(), EPOLLIN,
                            [fd = socket.get(), callback = std::move(callback)](std::uint32_t) {
                                // Empty the socket. An overflow also means that something changed.
                                char byte = 0;
                                bool any = false;
                                while (recv(fd, &byte, 1, MSG_DONTWAIT) >= 0 || errno == ENOBUFS) {
                                    any = true;
                                }
                                if (any) {
                                    callback();
                                }
                            });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    events.socket_ = std::move(socket);
    events.watch_ = std::move(*watch);
    return events;
}

} // namespace minnow
