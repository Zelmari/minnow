#pragma once

#include "script/element.hpp"
#include "script/engine.hpp"
#include "ui/defaults.hpp"

#include <vector>

namespace minnow::script {

// The options in ui.defaults that are functions. All of them run again when
// something changes that one of them reads, so what is on screen is only looked
// at once.
class ChangingDefaults final : public Effect {
  public:
    explicit ChangingDefaults(Elements &elements) noexcept : elements_(elements) {}
    ~ChangingDefaults() override;

    struct Place {
        ui::Defaults::Group group;
        ui::Prop prop;
        ui::State state;
        bool operator==(const Place &) const = default;
    };
    // Takes the function on top of the stack.
    void add(const Place &place, const Origin &origin);
    // Another value has been written for it.
    void forget(const Place &place) noexcept;
    void run_again();

  private:
    void run() override;
    struct Entry {
        Place place;
        Reference function;
        std::uint16_t file;
        std::uint32_t line;
    };
    Elements &elements_;
    std::vector<Entry> entries_;
};

} // namespace minnow::script
