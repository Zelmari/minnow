#pragma once

#include <initializer_list>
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

// Everything a process that decodes one file does not need: other processes,
// the network, new privileges and more than a fair share of memory and time.
// Descriptors other than 0 to 2 are closed. Call it in a new process, after the
// file was opened. An endless file ends the process after two seconds of work.
void confine_decoder();

} // namespace minnow::image
