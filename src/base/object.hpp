#pragma once

#include "base/reactive.hpp"

#include <utility>

namespace minnow {

// Something that can go away while a config still holds on to it, such as a
// window or a tray icon. Whoever creates it owns it. Everybody else keeps a
// Handle, which knows when it is gone.
class Object : public Source {
  public:
    Object() noexcept = default;
    // Everything that read it runs again.
    [[gnu::always_inline]] ~Object() override { end(); }

    class Handle {
      public:
        Handle() noexcept = default;
        explicit Handle(Object *object) noexcept : object_(object) {
            if (object_) {
                next_ = std::exchange(object_->first_, this);
                if (next_) {
                    next_->previous_ = this;
                }
            }
        }
        ~Handle() {
            auto *object = object_;
            forget();
            if (object && !object->first_) {
                object->let_go();
            }
        }
        Handle(const Handle &) = delete;
        Handle &operator=(const Handle &) = delete;
        // Null once the object is gone.
        Object *get() const noexcept { return object_; }

      private:
        friend Object;
        void forget() noexcept {
            if (object_) {
                (previous_ ? previous_->next_ : object_->first_) = next_;
                if (next_) {
                    next_->previous_ = previous_;
                }
            }
            object_ = nullptr;
            next_ = previous_ = nullptr;
        }
        Object *object_ = nullptr;
        Handle *next_ = nullptr, *previous_ = nullptr;
    };

    bool held() const noexcept { return first_ != nullptr; }

    // The part of the config that asked for it. Called when a config first gets
    // it. For things that should end together with it, such as a program.
    virtual void belong_to(Scope &) {}

  protected:
    // The last handle is gone. The object may destroy itself.
    virtual void let_go() noexcept {}

  private:
    void end() noexcept {
        all_changed();
        while (first_) {
            first_->forget();
        }
    }

    Handle *first_ = nullptr;
};

} // namespace minnow
