#pragma once

#include "base/error.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <yyjson.h>

// What minnowctl and Minnow say to each other: one JSON object on each line.
//
//     {"v":1,"id":1,"method":"call","params":{"name":"toggle-menu","arguments":[]}}
//     {"v":1,"id":1,"ok":true,"result":{"text":""}}
//     {"v":1,"id":2,"ok":false,"error":{"code":"unknown-method","message":"..."}}
namespace minnow::ctl {

inline constexpr int version = 1;

// Where Minnow listens: a socket for each Wayland display, in the folder of the
// user that is logged in.
Result<std::string> socket_path();

struct Free {
    void operator()(yyjson_doc *doc) const noexcept { yyjson_doc_free(doc); }
    void operator()(yyjson_mut_doc *doc) const noexcept { yyjson_mut_doc_free(doc); }
};
using Document = std::unique_ptr<yyjson_doc, Free>;
using NewDocument = std::unique_ptr<yyjson_mut_doc, Free>;

// Null if it is not JSON.
Document parse(std::string_view text) noexcept;
// Empty if it is not a string.
std::string_view text_of(yyjson_val *value) noexcept;
// On one line.
std::string to_text(const yyjson_mut_doc *doc);
// Nice to read.
std::string to_pretty_text(yyjson_val *value);

} // namespace minnow::ctl
