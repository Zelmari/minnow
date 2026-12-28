#include "base/gpu_reason.hpp"

#include <cstddef>

namespace minnow::gpu {

std::string_view describe(Feature feature) noexcept {
    switch (feature) {
    case Feature::shader:
        return "a shader";
    case Feature::blur:
        return "blur inside a window";
    case Feature::live_window:
        return "a live picture of a window";
    }
    return "something unknown";
}

std::string explain(std::span<const Reason> reasons) {
    std::string result;
    for (std::size_t i = 0; i < reasons.size(); i++) {
        if (i > 0) {
            result += i + 1 == reasons.size() ? " and " : ", ";
        }
        result += describe(reasons[i].feature);
        if (!reasons[i].place.empty()) {
            result += " (" + reasons[i].place + ")";
        }
    }
    return result;
}

} // namespace minnow::gpu
