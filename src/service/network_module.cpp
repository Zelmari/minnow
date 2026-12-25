#include "api/network.hpp"
#include "service/airplane.hpp"
#include "service/module.hpp"
#include "service/network.hpp"
#include "service/wifi.hpp"

namespace minnow {
namespace {

class NetworkItem final : public api::WifiNetwork {
  public:
    NetworkItem(WifiNetworks &wifi, minnow::WifiNetwork first)
        : value(std::move(first)), wifi_(wifi) {}
    void set(const minnow::WifiNetwork &next) {
        const auto old = std::exchange(value, next);
        const auto check = [&](Field field, auto member) {
            if (old.*member != value.*member) {
                changed(field);
            }
        };
        check(signal_field, &minnow::WifiNetwork::signal);
        check(saved_field, &minnow::WifiNetwork::saved);
        check(in_range_field, &minnow::WifiNetwork::in_range);
        check(active_field, &minnow::WifiNetwork::active);
    }

    std::string id() override { return value.id; }
    std::string name() override { return value.name; }
    double signal() override { return value.signal; }
    api::WifiSecurity security() override { return static_cast<api::WifiSecurity>(value.security); }
    bool saved() override { return value.saved; }
    bool in_range() override { return value.in_range; }
    bool active() override { return value.active; }
    bool connecting() override { return wifi_.connecting() == value.id; }
    void connect(const api::WifiNetworkConnectOptions &options) override {
        const auto password = options.password.value_or(api::Password()).bytes;
        wifi_.connect(value.id, std::string(password.begin(), password.end()),
                      [on_done = options.on_done](const std::expected<void, WifiError> &result) {
                          if (!on_done) {
                              return;
                          }
                          if (result) {
                              (*on_done)(std::nullopt, std::nullopt);
                          } else {
                              (*on_done)(static_cast<api::WifiProblem>(result.error().problem),
                                         result.error().message);
                          }
                      });
    }
    void forget(Hear on_done) override { wifi_.forget(value.id, report(std::move(on_done))); }

    minnow::WifiNetwork value;

  private:
    WifiNetworks &wifi_;
};

class NetworkModule final : OnBus, public api::Network {
  public:
    explicit NetworkModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, commands_(loop), airplane_(loop, commands_),
          network_(*bus), wifi_(*bus),
          networks_(
              [this]() -> const auto & { return wifi_.networks(); },
              [this](const auto &value) { return std::make_unique<NetworkItem>(wifi_, value); }) {}

    bool available() override { return network_.available(); }
    api::NetworkKind kind() override { return static_cast<api::NetworkKind>(network_.kind()); }
    api::NetworkState state() override { return static_cast<api::NetworkState>(network_.state()); }
    std::optional<std::string> name() override {
        const auto &name = network_.name();
        return name.empty() ? std::nullopt : std::optional(name);
    }
    std::optional<double> signal() override { return network_.signal(); }
    api::InternetAccess internet() override {
        return static_cast<api::InternetAccess>(network_.internet());
    }
    std::vector<std::string> addresses() override { return network_.addresses(); }
    std::vector<std::string> vpns() override { return network_.vpns(); }
    bool wifi_enabled() override { return network_.wifi_enabled(); }
    Result<void> set_wifi_enabled(bool value) override {
        network_.enable_wifi(value, nullptr);
        return {};
    }
    bool airplane_mode() override { return airplane_.enabled(); }
    Result<void> set_airplane_mode(bool value) override {
        airplane_.enable(value, nullptr);
        return {};
    }
    std::vector<api::WifiNetwork *> wifi_networks() override {
        return networks_.all<api::WifiNetwork>();
    }
    void disconnect(Hear on_done) override { network_.disconnect(report(std::move(on_done))); }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    Commands commands_;
    Airplane airplane_;
    minnow::Network network_;
    WifiNetworks wifi_;
    Objects<NetworkItem, minnow::WifiNetwork> networks_;
};

} // namespace

std::unique_ptr<api::Network> api::Network::create(Loop &loop) {
    return std::make_unique<NetworkModule>(loop);
}

} // namespace minnow
