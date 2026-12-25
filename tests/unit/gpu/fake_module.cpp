// Takes the place of the GPU module in loader_test.cpp, so that no driver is needed.
#include "fake_module.hpp"
#include "gpu/device.hpp"

namespace {

using namespace minnow;
using namespace minnow::gpu;

FakeModule fake{};

class FakeDevice final : public Device {
  public:
    FakeDevice() noexcept { fake.devices++; }
    FakeDevice(const FakeDevice &) = delete;
    FakeDevice &operator=(const FakeDevice &) = delete;
    ~FakeDevice() override { fake.devices--; }
    const std::string &name() const noexcept override { return name_; }
    bool lost() const noexcept override { return fake.lost; }
    // Nobody draws with it.
    Canvas &canvas() noexcept override { std::abort(); }
    Result<std::unique_ptr<Picture>> create(int, int, std::uint32_t,
                                            std::span<const std::uint64_t>) override {
        return failure("not possible");
    }
    Result<std::unique_ptr<Picture>> import(const Dmabuf &) override {
        return failure("not possible");
    }
    Result<std::unique_ptr<Shader>> compile(std::string_view, std::string_view) override {
        return failure("not possible");
    }
    std::size_t memory() const noexcept override { return 0; }
    void trim() noexcept override {}
    int objects() const noexcept override { return 0; }

  private:
    std::string name_ = "fake";
};

Result<std::unique_ptr<Device>> open(const DeviceOptions &options) noexcept {
    if (options.texture_limit == 0) {
        return failure("There is no graphics card");
    }
    fake = {};
    return std::make_unique<FakeDevice>();
}

} // namespace

extern "C" [[gnu::visibility("default")]] FakeModule *fake_module() {
    return &fake;
}

extern "C" [[gnu::visibility("default")]] const Module *minnow_gpu_module() {
    static constexpr Module module{FAKE_VERSION, open};
    return &module;
}
