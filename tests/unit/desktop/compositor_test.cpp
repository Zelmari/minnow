#include "adapter.hpp"

#include <map>
#include <unistd.h>

namespace minnow::desktop {
namespace {

class AddressTest : public AdapterTest {
  protected:
    // Kind and path of each address.
    std::vector<std::pair<Compositor::Kind, std::string>> addresses() const {
        std::vector<std::pair<Compositor::Kind, std::string>> result;
        for (auto &address : Compositor::addresses([&](const char *name) {
                 const auto value = variables.find(name);
                 return value == variables.end() ? nullptr : value->second.c_str();
             })) {
            result.emplace_back(address.kind, address.path);
        }
        return result;
    }
    std::map<std::string, std::string, std::less<>> variables;
    using Kind = Compositor::Kind;
    using Addresses = std::vector<std::pair<Kind, std::string>>;
};

TEST_F(AddressTest, ComeFromTheCompositorsVariables) {
    EXPECT_EQ(addresses(), Addresses{});
    variables = {{"XDG_RUNTIME_DIR", "/run/user/1"}, {"WAYLAND_DISPLAY", "wayland-1"}};
    EXPECT_EQ(addresses(), Addresses{});
    variables["SWAYSOCK"] = "/run/user/1/sway.sock";
    EXPECT_EQ(addresses(), (Addresses{{Kind::sway, "/run/user/1/sway.sock"}}));
    variables["SWAYSOCK"] = "";
    variables["NIRI_SOCKET"] = "/run/user/1/niri.sock";
    variables["HYPRLAND_INSTANCE_SIGNATURE"] = "abc_1";
    EXPECT_EQ(addresses(), (Addresses{{Kind::niri, "/run/user/1/niri.sock"},
                                      {Kind::hyprland, "/run/user/1/hypr/abc_1"}}));
    variables["SEASIDE_SOCKET"] = "/run/user/1/seaside/x.sock";
    EXPECT_EQ(addresses().front(), (std::pair(Kind::seaside, "/run/user/1/seaside/x.sock")));
}

TEST_F(AddressTest, SeasideIsFoundWithoutItsVariable) {
    std::filesystem::create_directory(folder.path + "/seaside");
    const auto path = folder.path + "/seaside/wayland-7.sock";
    const Server server(*loop, path);
    variables = {{"XDG_RUNTIME_DIR", folder.path}, {"WAYLAND_DISPLAY", "wayland-7"}};
    EXPECT_EQ(addresses(), (Addresses{{Kind::seaside, path}}));
    variables["WAYLAND_DISPLAY"] = folder.path + "/wayland-7";
    EXPECT_EQ(addresses(), (Addresses{{Kind::seaside, path}}));
    variables["WAYLAND_DISPLAY"] = "wayland-8";
    EXPECT_EQ(addresses(), Addresses{});
}

TEST_F(AddressTest, AnotherCompositorsSocketIsRefused) {
    const auto path = folder.path + "/socket";
    std::filesystem::create_directory(folder.path + "/hypr");
    const Server server(*loop, path);
    const Server events(*loop, folder.path + "/hypr/.socket2.sock");
    for (const auto kind : {Kind::seaside, Kind::sway, Kind::niri, Kind::hyprland}) {
        const auto place = kind == Kind::hyprland ? folder.path + "/hypr" : path;
        // PID 1 never listens on a socket of a test.
        const auto refused = Compositor::connect(*loop, {kind, place, 1}, {});
        ASSERT_FALSE(refused);
        EXPECT_NE(refused.error().message.find("belongs to another compositor"), std::string::npos);
        EXPECT_TRUE(Compositor::connect(*loop, {kind, place, getpid()}, {}));
    }
}

TEST_F(AddressTest, NothingToConnectTo) {
    EXPECT_FALSE(Compositor::connect(*loop, {}, {}));
    EXPECT_FALSE(Compositor::connect(*loop, {Kind::sway, folder.path + "/none"}, {}));
}

} // namespace
} // namespace minnow::desktop
