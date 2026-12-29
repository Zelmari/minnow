#pragma once

#include "base/loop.hpp"
#include "shell/pictures.hpp"
#include "text/text.hpp"
#include "ui/tree.hpp"
#include "wayland/geometry.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace minnow::script {
class Content;
}

namespace minnow::shell {

class View;

// What elements are made with. All windows share it, also those of an old and a
// new config during a reload.
struct Toolkit {
    Toolkit(Loop &the_loop, text::Engine &the_text, image::CacheOptions options,
            std::function<void(const std::string &)> problem)
        : loop(the_loop), text(the_text),
          pictures(the_loop, std::move(options), std::move(problem)), elements(text, &pictures) {
        pictures.set_elements(elements);
    }

    Loop &loop;
    text::Engine &text;
    Pictures pictures;
    ui::Context elements;
};

// The elements of one window. They can be made before there is a window, so a
// new config can be tried while the old one is still on screen.
class Scene : public ui::Host {
  public:
    explicit Scene(Toolkit &toolkit);
    ~Scene() override;
    Scene(const Scene &) = delete;
    Scene &operator=(const Scene &) = delete;

    ui::Tree &tree() noexcept { return tree_; }

    // The rest is for the tree. Everything that needs a window goes to the view.
    void request_frame() final;
    void wake_at(std::optional<ui::Time> time) final;
    bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                const ui::Event & /*event*/) override {
        return false;
    }
    // Makes what a tooltip shows, if a function of the config decides that. The
    // result keeps it up to date.
    virtual std::shared_ptr<script::Content> fill_tooltip(std::uint32_t /*callback*/,
                                                          ui::Node & /*box*/) {
        return nullptr;
    }
    // Something that an element at this place in the config draws has a mistake.
    virtual void complain(std::string_view /*place*/, std::string /*message*/) {}
    void cursor_changed(ui::Cursor cursor) final;
    void tooltip_changed(ui::Node *node) final;
    void copy(std::string_view text, bool primary) final;
    void request_paste(bool primary) final;
    void text_input_changed(const ui::TextInput &input) final;
    void closed() final;

  private:
    friend View;
    View *view_ = nullptr; // null while there is no window
    Loop::Timer timer_;
    ui::Tree tree_;
};

// How large the elements are in logical pixels, if there is this much room. Both
// sides are at least 1.
wayland::Size content_size(Scene &scene, wayland::Size room);

} // namespace minnow::shell
