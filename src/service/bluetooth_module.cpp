#include "api/bluetooth.hpp"
#include "service/bluetooth.hpp"
#include "service/bluetooth_agent.hpp"
#include "service/module.hpp"

namespace minnow {
namespace {

api::BluetoothProblem kind_of(const BluetoothError &error) {
    return static_cast<api::BluetoothProblem>(error.problem);
}

class DeviceItem final : public api::BluetoothDevice,
                         public std::enable_shared_from_this<DeviceItem> {
  public:
    DeviceItem(minnow::Bluetooth &bluetooth, minnow::BluetoothDevice first)
        : value(std::move(first)), bluetooth_(bluetooth) {}
    void set(const minnow::BluetoothDevice &next) {
        const auto old = std::exchange(value, next);
        const auto check = [&](Field field, auto member) {
            if (old.*member != value.*member) {
                changed(field);
            }
        };
        check(name_field, &minnow::BluetoothDevice::name);
        check(icon_field, &minnow::BluetoothDevice::icon);
        check(state_field, &minnow::BluetoothDevice::state);
        check(percent_field, &minnow::BluetoothDevice::battery);
        check(signal_field, &minnow::BluetoothDevice::signal);
        check(paired_field, &minnow::BluetoothDevice::paired);
        check(trusted_field, &minnow::BluetoothDevice::trusted);
    }

    std::string id() override { return value.id; }
    std::string name() override { return value.name; }
    std::string icon() override { return value.icon; }
    api::BluetoothState state() override { return static_cast<api::BluetoothState>(value.state); }
    std::optional<double> percent() override { return value.battery; }
    std::optional<double> signal() override { return value.signal; }
    bool paired() override { return value.paired; }
    bool trusted() override { return value.trusted; }
    void connect(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.connect(value.id, hear(std::move(on_done)));
    }
    void disconnect(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.disconnect(value.id, hear(std::move(on_done)));
    }
    void forget(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.forget(value.id, hear(std::move(on_done)));
    }
    void pair(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.pair(value.id, hear(std::move(on_done)));
    }
    void cancel_pairing() override { bluetooth_.cancel_pairing(value.id); }
    void trust(bool trusted, Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.trust(value.id, trusted, hear(std::move(on_done)));
    }

    minnow::BluetoothDevice value;

  private:
    // The device can still be used in on_done, even if the list was closed meanwhile.
    minnow::Bluetooth::Done hear(Hear<api::BluetoothProblem> on_done) {
        auto done = report(std::move(on_done), kind_of);
        if (!done) {
            return nullptr;
        }
        return [done = std::move(done), self = shared_from_this(),
                hold = std::make_shared<Source::Hold>(bluetooth_)](const auto &result) {
            self->refresh();
            done(result);
        };
    }

    // The lists follow a little later, but on_done should see the outcome.
    void refresh() {
        const Untracked untracked;
        for (const auto *list : {&bluetooth_.devices(), &bluetooth_.nearby()}) {
            const auto found = std::ranges::find(*list, value.id, &minnow::BluetoothDevice::id);
            if (found != list->end()) {
                set(*found);
                return;
            }
        }
    }

    minnow::Bluetooth &bluetooth_;
};

// The devices in one of the two lists. A device that moves to the other one stays
// the same object, so that a config can go on with it after pairing.
class DeviceList final : public Service {
  public:
    using Items = std::vector<std::shared_ptr<DeviceItem>>;
    using Values = const std::vector<minnow::BluetoothDevice> &(minnow::Bluetooth::*)();
    DeviceList(minnow::Bluetooth &bluetooth, Values values, DeviceList *other)
        : bluetooth_(bluetooth), values_(values), other_(other) {
        if (other) {
            other->other_ = this;
        }
    }

    std::vector<api::BluetoothDevice *> all() {
        read(0);
        std::vector<api::BluetoothDevice *> result;
        for (const auto &item : items_) {
            result.push_back(item.get());
        }
        return result;
    }

  protected:
    void start() override {
        running_ = true;
        scope_.add<Follow>(*this);
    }
    void stop() noexcept override {
        running_ = false;
        scope_.clear();
        items_.clear();
    }

  private:
    struct Follow final : Effect {
        explicit Follow(DeviceList &owner) : Effect(Phase::watch), list(owner) {}
        void run() override {
            (list.bluetooth_.*list.values_)();
            const Untracked untracked;
            auto known = list.items_;
            known.insert(known.end(), list.other_->items_.begin(), list.other_->items_.end());
            list.update(known);
            list.other_->update(known);
        }
        DeviceList &list;
    };

    void update(Items &known) {
        if (!running_) {
            return;
        }
        Items next;
        for (const auto &value : (bluetooth_.*values_)()) {
            const auto found = std::ranges::find_if(
                known, [&](const auto &item) { return item->value.id == value.id; });
            if (found == known.end()) {
                known.push_back(std::make_shared<DeviceItem>(bluetooth_, value));
                next.push_back(known.back());
            } else {
                (*found)->set(value);
                next.push_back(*found);
            }
        }
        if (next != items_) {
            items_ = std::move(next);
            changed(0);
        }
    }

    minnow::Bluetooth &bluetooth_;
    Values values_;
    DeviceList *other_;
    Items items_;
    bool running_ = false;
    Scope scope_;
};

class PromptItem final : public api::BluetoothPrompt {
  public:
    PromptItem(BluetoothAgent &agent, minnow::BluetoothPrompt first)
        : value(std::move(first)), agent_(agent) {}
    // Nothing else changes.
    void set(const minnow::BluetoothPrompt &next) {
        if (std::exchange(value.entered, next.entered) != next.entered) {
            changed(entered_field);
        }
    }

    std::string id() override { return value.id; }
    api::BluetoothQuestion question() override {
        return static_cast<api::BluetoothQuestion>(value.question);
    }
    std::string device_id() override { return value.device; }
    std::string name() override { return value.name; }
    std::string icon() override { return value.icon; }
    std::string code() override { return value.code; }
    std::int64_t entered() override { return value.entered; }
    std::string service() override { return value.service; }
    Result<bool> answer(std::string_view code) override { return agent_.answer(value.id, code); }
    Result<void> accept() override { return agent_.accept(value.id); }
    void refuse() override { agent_.refuse(value.id); }

    minnow::BluetoothPrompt value;

  private:
    BluetoothAgent &agent_;
};

class BluetoothModule final : OnBus, public api::Bluetooth {
  public:
    explicit BluetoothModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, bluetooth_(*bus), agent_(*bus, bluetooth_),
          devices_(bluetooth_, &minnow::Bluetooth::devices, nullptr),
          nearby_(bluetooth_, &minnow::Bluetooth::nearby, &devices_),
          prompts_(
              [this]() -> const auto & { return agent_.prompts(); },
              [this](const auto &value) { return std::make_unique<PromptItem>(agent_, value); }) {
        bluetooth_.set_discovery_limit(to_duration(discovery_limit_));
        agent_.set_answer_limit(to_duration(answer_limit_));
    }

    bool available() override { return bluetooth_.available(); }
    bool enabled() override { return bluetooth_.powered(); }
    Result<void> set_enabled(bool value) override {
        bluetooth_.power(value, nullptr);
        return {};
    }
    std::vector<api::BluetoothDevice *> devices() override { return devices_.all(); }
    std::vector<api::BluetoothDevice *> nearby() override { return nearby_.all(); }
    bool discovering() override { return bluetooth_.discovering(); }
    void start_discovery(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.start_discovery(report(std::move(on_done), kind_of));
    }
    void stop_discovery() override { bluetooth_.stop_discovery(); }
    double discovery_limit() override { return discovery_limit_; }
    Result<void> set_discovery_limit(double value) override {
        if (discovery_limit_ != value) {
            discovery_limit_ = value;
            bluetooth_.set_discovery_limit(to_duration(value));
            changed(discovery_limit_field);
        }
        return {};
    }
    api::BluetoothPrompt *prompt() override {
        const auto all = prompts_.all<api::BluetoothPrompt>();
        return all.empty() ? nullptr : all.front();
    }
    double answer_limit() override { return answer_limit_; }
    Result<void> set_answer_limit(double value) override {
        if (answer_limit_ != value) {
            answer_limit_ = value;
            agent_.set_answer_limit(to_duration(value));
            changed(answer_limit_field);
        }
        return {};
    }
    bool default_agent() override { return default_agent_; }
    Result<void> set_default_agent(bool value) override {
        if (default_agent_ != value) {
            default_agent_ = value;
            agent_.set_default(value);
            changed(default_agent_field);
        }
        return {};
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    static Loop::Duration to_duration(double seconds) {
        return std::chrono::duration_cast<Loop::Duration>(std::chrono::duration<double>(seconds));
    }

    double discovery_limit_ = discovery_limit_default;
    double answer_limit_ = answer_limit_default;
    bool default_agent_ = default_agent_default;
    minnow::Bluetooth bluetooth_;
    BluetoothAgent agent_;
    DeviceList devices_;
    DeviceList nearby_;
    Objects<PromptItem, minnow::BluetoothPrompt> prompts_;
};

} // namespace

std::unique_ptr<api::Bluetooth> api::Bluetooth::create(Loop &loop) {
    return std::make_unique<BluetoothModule>(loop);
}

} // namespace minnow
