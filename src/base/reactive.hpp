#pragma once

#include "base/loop.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

// Values that can be watched, and work that repeats when they change.
//
// A Source has numbered fields. An Effect remembers the fields it read and runs
// again after one of them changed: once per loop turn, however many changed.
// Everything here belongs to one thread.
namespace minnow {

class Effect;
class Computed;
namespace detail {
struct Graph;
struct Run;
} // namespace detail

class Source {
  public:
    // Numbers below 2^31. Services number theirs 0, 1, 2; tables in Lua use a
    // hash of the key, where a collision only means one needless run.
    using Field = std::uint32_t;

    Source() noexcept = default;
    Source(const Source &) = delete;
    Source &operator=(const Source &) = delete;
    // Forgets its readers without telling them.
    virtual ~Source();

    // Say that the running effect needs this field. Getters call it first.
    void read(Field field);
    // Say that a field has a new value. Its readers run before the loop sleeps.
    void changed(Field field) noexcept;
    // The same for all fields.
    void all_changed() noexcept;

    bool used() const noexcept { return first_edge_ != 0; }
    bool used(Field field) const noexcept;

    // Counts as a reader for as long as it exists. The source may go first.
    class Hold {
      public:
        Hold() noexcept = default;
        explicit Hold(Source &source);
        Hold(Hold &&other) noexcept : edge_(std::exchange(other.edge_, 0)) {}
        Hold &operator=(Hold &&other) noexcept;
        ~Hold();

      private:
        std::uint32_t edge_ = 0;
    };

  protected:
    enum class Kind : std::uint8_t { plain, service, computed };
    explicit Source(Kind kind) noexcept : kind_(kind) {}

  private:
    friend Computed;
    friend detail::Graph;
    std::uint32_t first_edge_ = 0;
    Kind kind_ = Kind::plain;
    bool started_ = false;
    bool leaving_ = false;
};

// A source that costs something while it runs. It starts when its first reader
// comes and stops a few seconds after the last one has gone, so a popup that is
// closed and opened again does not restart it.
class Service : public Source {
  public:
    // Inline, and the same in Object. The compiler then sees that nobody uses the virtual functions
    // of the interfaces generated from api/, and leaves out their tables: 4 KiB in every process.
    [[gnu::always_inline]] ~Service() override { end(); }

  protected:
    Service() noexcept : Source(Kind::service) {}
    // Called inside read(), so values that are ready at once are seen at once.
    virtual void start() = 0;
    virtual void stop() noexcept = 0;

  private:
    friend detail::Graph;
    friend Computed;
    explicit Service(Kind kind) noexcept : Source(kind) {}
    void end() noexcept;
};

// Something a Scope owns.
class Owned {
  public:
    Owned() noexcept = default;
    Owned(const Owned &) = delete;
    Owned &operator=(const Owned &) = delete;
    virtual ~Owned() = default;

  protected:
    // While paused it must not run or keep a service alive.
    virtual void pause() noexcept {}
    virtual void resume() {}
    // Called instead of destroying it when that could happen inside its own
    // code. From here on it must do nothing. It is destroyed a little later.
    virtual void retire() noexcept {}

  private:
    friend class Scope;
    friend detail::Graph;
    Owned *next_ = nullptr;
    Owned **place_ = nullptr; // what points to this in the list of its scope
};

// Owns effects, timers and other scopes. They end with it, newest first.
class Scope : public Owned {
  public:
    Scope() noexcept = default;
    ~Scope() override;

    // Creates something in this scope. An effect also runs for the first time.
    template <std::derived_from<Owned> T, typename... Arguments> T &add(Arguments &&...arguments) {
        auto owned = std::make_unique<T>(std::forward<Arguments>(arguments)...);
        T &result = *owned;
        adopt(std::move(owned));
        if constexpr (std::derived_from<T, Effect>) {
            if (!paused_) {
                result.run_first();
            }
        }
        return result;
    }
    void remove(Owned &owned) noexcept;
    void clear() noexcept;
    bool empty() const noexcept { return first_ == nullptr; }
    bool paused() const noexcept { return paused_; }

    void pause() noexcept override;
    // Effects run again, whether something changed or not.
    void resume() override;

  protected:
    void retire() noexcept override;

  private:
    void adopt(std::unique_ptr<Owned> owned) noexcept;
    static void end(Owned &owned) noexcept;
    Owned *first_ = nullptr;
    bool paused_ = false;
};

// Runs once when it is created and again when something it read has changed.
class Effect : public Owned {
  public:
    // Watchers run first, because what they change is often shown by the others.
    // Within a phase the oldest runs first, so an effect that removes others
    // does so before they run.
    enum class Phase : std::uint8_t { watch, show };
    explicit Effect(Phase phase = Phase::show) noexcept;
    ~Effect() override;

    // False once it has been removed. Check it in run() after calling anything
    // that could remove this effect, before touching what belongs to it.
    bool alive() const noexcept { return state_ != State::retired; }
    // Whether its last run read anything.
    bool reads() const noexcept { return first_read_ != 0; }

  protected:
    // Everything read in here is remembered.
    virtual void run() = 0;
    // It kept changing what it reads itself. It has been stopped until something
    // else changes.
    virtual void endless() noexcept {}

    void pause() noexcept override;
    void resume() override;
    void retire() noexcept override;

  private:
    friend class Scope;
    friend class Source;
    friend class Computed;
    friend detail::Graph;
    enum class State : std::uint8_t { clean, check, dirty, paused, retired };
    void run_first();

    std::uint32_t first_read_ = 0;
    std::uint32_t order_;
    State state_ = State::dirty;
    bool computed_ = false;
    bool running_ = false;
    bool queued_ = false;
};

// A value worked out from other sources. It is worked out when someone asks for
// it, and kept until a source changes. Its readers run only if the result did.
class Computed : public Service, private Effect {
  public:
    // Works it out if needed and tells the running effect to depend on it.
    // False: it is being worked out right now, so it needs itself.
    bool refresh();

  protected:
    Computed() noexcept;
    // Returns whether the result is different.
    virtual bool compute() = 0;
    void start() override {}
    void stop() noexcept override;

  private:
    friend detail::Graph;
    void run() final;
};

// Reads during its lifetime are not remembered. For calling event handlers.
class Untracked {
  public:
    Untracked() noexcept;
    ~Untracked();
    Untracked(const Untracked &) = delete;
    Untracked &operator=(const Untracked &) = delete;

  private:
    detail::Run *previous_;
};

// Connects effects to a loop: they run before it draws and sleeps.
class Reactor {
  public:
    explicit Reactor(Loop &loop);
    ~Reactor();
    Reactor(const Reactor &) = delete;
    Reactor &operator=(const Reactor &) = delete;

    // For tests and programs without a loop: does what the loop would do.
    static void run_effects();
    static void stop_unused_services() noexcept;
    // The effect that is running, so that reads are remembered, or null.
    static const Effect *current() noexcept;
    // What the graph uses, for measuring.
    static std::size_t edges() noexcept;

  private:
    friend detail::Graph;
    Loop &loop_;
    Loop::Timer linger_;
};

} // namespace minnow
