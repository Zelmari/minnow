#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <yyjson.h>

namespace minnow::desktop {

struct FreeJson {
    void operator()(yyjson_doc *document) const noexcept { yyjson_doc_free(document); }
};
using Json = std::unique_ptr<yyjson_doc, FreeJson>;

// Null if it is not JSON. Titles are not always valid UTF-8, which is no reason
// to refuse the rest.
inline Json parse_json(std::string_view text) noexcept {
    return Json(yyjson_read(text.data(), text.size(), YYJSON_READ_ALLOW_INVALID_UNICODE));
}

// These accept null and values of any type, and answer with nothing if it is not
// what was asked for.
inline std::string_view json_text(yyjson_val *value) noexcept {
    return yyjson_is_str(value) ? std::string_view(yyjson_get_str(value), yyjson_get_len(value))
                                : std::string_view();
}

inline std::string_view json_text(yyjson_val *object, const char *key) noexcept {
    return json_text(yyjson_obj_get(object, key));
}

inline std::optional<std::uint64_t> json_number(yyjson_val *object, const char *key) noexcept {
    const auto *value = yyjson_obj_get(object, key);
    return yyjson_is_uint(value) ? std::optional(yyjson_get_uint(value)) : std::nullopt;
}

inline bool json_true(yyjson_val *object, const char *key) noexcept {
    return yyjson_is_true(yyjson_obj_get(object, key));
}

} // namespace minnow::desktop
