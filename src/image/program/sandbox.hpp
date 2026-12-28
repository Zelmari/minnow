#pragma once

#include <cstdint>
#include <string>
#include <vector>

// What minnow-image gives up before it reads files from strangers. All of it
// is a second line of defence: where the kernel lacks a feature, the rest still
// applies and nothing fails.
namespace minnow::image {

struct Access {
    std::string path;
    bool write = false;
};

// From now on, this process and its children can only open files below these
// paths, and cannot run programs. Returns whether the kernel supports it.
bool restrict_files(const std::vector<Access> &allowed);

enum class Share : std::uint8_t {
    // 128 MiB of memory and 0.3 seconds of processor time, enough for nearly
    // every picture. Going beyond that ends the process or fails.
    small,
    // Enough for the largest picture allowed. Two seconds.
    full,
};

// Everything a process that decodes one file does not need: other processes,
// the network, new privileges and more than a fair share of memory and time.
// Descriptors other than 0 to 2 are closed. Call it in a new process, after the
// file was opened.
void confine_decoder(Share share = Share::full);

} // namespace minnow::image
