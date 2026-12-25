#include "base/picture.hpp"

#include <map>
#include <utility>

namespace minnow {
namespace {

using Pictures = std::map<std::string, std::weak_ptr<const Picture>, std::less<>>;

Pictures &pictures() {
    // Never destroyed, because pictures may live until the very end.
    static auto &all = *new Pictures;
    return all;
}

} // namespace

std::shared_ptr<const Picture> Picture::create(Content content) {
    // Never used twice, so a cache can go by the name.
    static std::uint64_t last = 0;
    std::shared_ptr<const Picture> picture(
        new Picture("memory:" + std::to_string(++last), std::move(content)));
    pictures().emplace(picture->name_, picture);
    return picture;
}

std::shared_ptr<const Picture> Picture::find(std::string_view name) {
    const auto found = pictures().find(name);
    return found == pictures().end() ? nullptr : found->second.lock();
}

Picture::~Picture() {
    pictures().erase(name_);
}

} // namespace minnow
