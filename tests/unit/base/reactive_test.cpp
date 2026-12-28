#include "base/reactive.hpp"

#include <array>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace minnow;
using namespace std::chrono_literals;

namespace {

struct Values : Source {
    std::array<int, 8> values{};
    int get(Field field) {
        read(field);
        return values[field];
    }
    void set(Field field, int value) {
        if (values[field] != value) {
            values[field] = value;
            changed(field);
        }
    }
};

struct Work final : Effect {
    explicit Work(std::function<void(Work &)> work, Phase phase = Phase::show)
        : Effect(phase), work(std::move(work)) {}
    void run() override {
        ++runs;
        work(*this);
    }
    void endless() noexcept override { ++endless_calls; }
    std::function<void(Work &)> work;
    int runs = 0;
    int endless_calls = 0;
};

struct Sum final : Computed {
    explicit Sum(std::function<int()> work) : work(std::move(work)) {}
    bool compute() override {
        ++runs;
        const int before = std::exchange(value, work());
        return value != before;
    }
    int get() {
        needs_itself |= !refresh();
        return value;
    }
    std::function<int()> work;
    int value = 0, runs = 0;
    bool needs_itself = false;
};

struct Battery final : Service {
    void start() override {
        ++starts;
        percent = 80;
    }
    void stop() noexcept override {
        ++stops;
        percent = 0;
    }
    int get() {
        read(0);
        return percent;
    }
    int percent = 0, starts = 0, stops = 0;
};

TEST(Reactive, RunsOnceHoweverManyFieldsChanged) {
    Values values;
    Scope scope;
    int sum = 0;
    auto &effect = scope.add<Work>([&](Work &) { sum = values.get(0) + values.get(1); });
    EXPECT_EQ(effect.runs, 1);
    values.set(0, 1);
    values.set(1, 2);
    values.set(0, 3);
    EXPECT_EQ(effect.runs, 1);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
    EXPECT_EQ(sum, 5);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
}

TEST(Reactive, IgnoresFieldsItDidNotRead) {
    Values values;
    Scope scope;
    auto &effect = scope.add<Work>([&](Work &) { values.get(0); });
    values.set(1, 5);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 1);
}

TEST(Reactive, ForgetsFieldsItNoLongerReads) {
    Values values;
    Scope scope;
    auto &effect = scope.add<Work>([&](Work &) { values.get(0) ? values.get(1) : values.get(2); });
    values.set(0, 1);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
    values.set(2, 9);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
    values.set(1, 9);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 3);
}

TEST(Reactive, KeepsOneEdgeForEachField) {
    const auto before = Reactor::edges();
    Values values;
    Scope scope;
    auto &effect = scope.add<Work>([&](Work &) {
        for (int i = 0; i < 100; ++i) {
            values.get(static_cast<Source::Field>(i % 3));
        }
    });
    EXPECT_EQ(Reactor::edges() - before, 3U);
    values.set(1, 1);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
    EXPECT_EQ(Reactor::edges() - before, 3U);
    scope.clear();
    EXPECT_EQ(Reactor::edges(), before);
}

TEST(Reactive, StopsWithItsScope) {
    Values values;
    int runs = 0;
    {
        Scope scope;
        scope.add<Work>([&](Work &) { runs += 1 + values.get(0); });
        values.set(0, 1);
    }
    Reactor::run_effects();
    EXPECT_EQ(runs, 1);
}

TEST(Reactive, RemovesOneOfVeryMany) {
    struct Thing final : Owned {
        explicit Thing(int &number) : count(number) { ++count; }
        ~Thing() override { --count; }
        int &count;
    };
    int count = 0;
    Scope scope;
    std::vector<Thing *> things;
    for (int i = 0; i < 200'000; ++i) {
        things.push_back(&scope.add<Thing>(count));
    }
    // From the middle, both ends and the rest. Walking a list each time would
    // take minutes.
    scope.remove(*std::exchange(things[1000], nullptr));
    scope.remove(*std::exchange(things.back(), nullptr));
    for (auto *thing : things) {
        if (thing) {
            scope.remove(*thing);
        }
    }
    EXPECT_EQ(count, 0);
    EXPECT_TRUE(scope.empty());
}

TEST(Reactive, ContinuesAfterAnException) {
    const auto loop = Loop::create().value();
    const Reactor reactor(*loop);
    Values values;
    Scope scope;
    bool broken = false;
    auto &work = scope.add<Work>([&](Work &) {
        if (values.get(0) == 1 && broken) {
            throw std::runtime_error("no memory");
        }
    });
    broken = true;
    const auto inner = [&] {
        Scope other;
        other.add<Work>([&](Work &) { throw std::runtime_error("no memory"); });
    };
    EXPECT_THROW(inner(), std::runtime_error);
    EXPECT_FALSE(Reactor::current());
    values.set(0, 2);
    Reactor::run_effects();
    EXPECT_EQ(work.runs, 2);
    // What is read out here belongs to no effect.
    const auto edges = Reactor::edges();
    values.get(3);
    EXPECT_EQ(Reactor::edges(), edges);
}

TEST(Reactive, SourceMayGoFirst) {
    auto values = std::make_unique<Values>();
    Scope scope;
    auto &effect = scope.add<Work>([&](Work &) {
        if (values) {
            values->get(0);
        }
    });
    values->all_changed();
    values.reset();
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
}

TEST(Reactive, ParentRemovesChildrenBeforeTheyRun) {
    Values values;
    Scope scope;
    Scope children;
    int child_runs = 0;
    scope.add<Work>([&](Work &) {
        children.clear();
        if (values.get(0) == 0) {
            children.add<Work>([&](Work &) {
                EXPECT_EQ(values.get(0), 0);
                ++child_runs;
            });
        }
    });
    EXPECT_EQ(child_runs, 1);
    values.set(0, 1);
    Reactor::run_effects();
    EXPECT_EQ(child_runs, 1);
}

TEST(Reactive, EffectMayRemoveItself) {
    Values values;
    auto scope = std::make_unique<Scope>();
    bool gone = false;
    auto &effect = scope->add<Work>([&, big = std::string(100, 'x')](Work &run) {
        if (values.get(0) == 1) {
            scope.reset();
            gone = !run.alive();
            EXPECT_EQ(big.size(), 100U);
        }
    });
    EXPECT_TRUE(effect.alive());
    values.set(0, 1);
    Reactor::run_effects();
    EXPECT_TRUE(gone);
    values.set(0, 2);
    Reactor::run_effects();
}

TEST(Reactive, WatchersRunBeforeWhatIsShown) {
    Values values;
    Scope scope;
    int shown = 0;
    auto &show = scope.add<Work>([&](Work &) { shown = values.get(0) + values.get(1); });
    scope.add<Work>([&](Work &) { values.set(1, values.get(0) * 10); }, Effect::Phase::watch);
    values.set(0, 2);
    Reactor::run_effects();
    EXPECT_EQ(shown, 22);
    EXPECT_EQ(show.runs, 2);
}

TEST(Reactive, StopsAnEndlessCircle) {
    Values values;
    Scope scope;
    auto &effect = scope.add<Work>([&](Work &) { values.set(0, values.get(0) + 1); });
    auto &other = scope.add<Work>([&](Work &) { values.get(1); });
    Reactor::run_effects();
    EXPECT_EQ(effect.endless_calls, 1);
    EXPECT_LT(effect.runs, 200);
    EXPECT_EQ(other.runs, 1);
    // It still works afterwards.
    const int runs = effect.runs;
    values.set(0, 1000);
    Reactor::run_effects();
    EXPECT_GT(effect.runs, runs);
}

TEST(Reactive, ComputedRunsOnlyWhenNeeded) {
    Values values;
    Sum sum([&] { return values.get(0) + values.get(1); });
    EXPECT_EQ(sum.runs, 0);
    Scope scope;
    int shown = 0;
    auto &effect = scope.add<Work>([&](Work &) { shown = sum.get() + sum.get(); });
    EXPECT_EQ(sum.runs, 1);
    values.set(0, 1);
    values.set(1, -1);
    Reactor::run_effects();
    EXPECT_EQ(sum.runs, 2);
    EXPECT_EQ(effect.runs, 1) << "the result is the same, so nothing has to be shown";
    values.set(0, 5);
    EXPECT_EQ(sum.get(), 4) << "asking gives the new value at once";
    Reactor::run_effects();
    EXPECT_EQ(shown, 8);
    EXPECT_EQ(effect.runs, 2);
    EXPECT_EQ(sum.runs, 3);
}

TEST(Reactive, ComputedForgetsItsSourcesWithoutReaders) {
    const auto before = Reactor::edges();
    Values values;
    Sum sum([&] { return values.get(0); });
    {
        Scope scope;
        scope.add<Work>([&](Work &) { sum.get(); });
        EXPECT_EQ(Reactor::edges() - before, 2U);
    }
    Reactor::stop_unused_services();
    EXPECT_EQ(Reactor::edges(), before);
    values.set(0, 3);
    EXPECT_EQ(sum.get(), 3);
    Reactor::stop_unused_services();
}

TEST(Reactive, ComputedThatNeedsItself) {
    Sum *second = nullptr;
    Sum first([&] { return second->get() + 1; });
    Sum other([&] { return first.get() + 1; });
    second = &other;
    first.get();
    EXPECT_TRUE(first.needs_itself);
    Reactor::stop_unused_services();
}

TEST(Reactive, ServiceRunsOnlyWhileItIsRead) {
    Battery battery;
    Values values;
    Scope scope;
    int shown = -1;
    scope.add<Work>([&](Work &) { shown = values.get(0) ? battery.get() : -1; });
    EXPECT_EQ(battery.starts, 0);
    values.set(0, 1);
    Reactor::run_effects();
    EXPECT_EQ(battery.starts, 1);
    EXPECT_EQ(shown, 80) << "a value that is ready at once is seen at once";
    values.set(0, 0);
    Reactor::run_effects();
    EXPECT_EQ(battery.stops, 0);
    values.set(0, 1);
    Reactor::run_effects();
    Reactor::stop_unused_services();
    EXPECT_EQ(battery.stops, 0) << "someone came back in time";
    scope.clear();
    Reactor::stop_unused_services();
    EXPECT_EQ(battery.stops, 1);
    EXPECT_EQ(battery.starts, 1);
    // Reading outside of an effect starts it for a moment.
    EXPECT_EQ(battery.get(), 80);
    EXPECT_EQ(battery.starts, 2);
    Reactor::stop_unused_services();
    EXPECT_EQ(battery.stops, 2);
}

TEST(Reactive, HoldKeepsAServiceRunning) {
    Battery battery;
    {
        Source::Hold hold(battery);
        EXPECT_EQ(battery.starts, 1);
        const auto moved = std::move(hold);
        Reactor::stop_unused_services();
        EXPECT_EQ(battery.stops, 0);
    }
    Reactor::stop_unused_services();
    EXPECT_EQ(battery.stops, 1);
    auto short_lived = std::make_unique<Battery>();
    const Source::Hold hold(*short_lived);
    short_lived.reset();
}

TEST(Reactive, PausedScopeReadsNothing) {
    Battery battery;
    Values values;
    Scope scope;
    int shown = 0;
    auto &inner = scope.add<Scope>();
    auto &effect = inner.add<Work>([&](Work &) { shown = battery.get() + values.get(0); });
    scope.pause();
    Reactor::stop_unused_services();
    EXPECT_EQ(battery.stops, 1);
    values.set(0, 1);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 1);
    auto &late = inner.add<Work>([&](Work &) { values.get(1); });
    EXPECT_EQ(late.runs, 0);
    scope.resume();
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 2);
    EXPECT_EQ(late.runs, 1);
    EXPECT_EQ(battery.starts, 2);
    scope.clear();
    Reactor::stop_unused_services();
}

TEST(Reactive, UntrackedReadsAreForgotten) {
    Values values;
    Scope scope;
    auto &effect = scope.add<Work>([&](Work &) {
        const Untracked untracked;
        values.get(0);
    });
    values.set(0, 1);
    Reactor::run_effects();
    EXPECT_EQ(effect.runs, 1);
}

TEST(Reactive, LoopRunsEffectsBeforeItDraws) {
    auto loop = Loop::create().value();
    const Reactor reactor(*loop);
    Values values;
    Scope scope;
    int shown = 0, drawn = -1, frames = 0;
    scope.add<Work>([&](Work &) { shown = values.get(0); });
    const auto draw = loop->on_prepare([&] {
        if (drawn != shown) {
            drawn = shown;
            ++frames;
            if (shown == 1) {
                values.set(0, 2); // a change while drawing must not wait for the next event
            } else if (shown == 2) {
                loop->quit(0);
            }
        }
    });
    Loop::Timer timer(*loop, [&] { values.set(0, 1); });
    timer.start(1ms);
    Loop::Timer limit(*loop, [&] { loop->quit(1); });
    limit.start(20s);
    EXPECT_EQ(loop->run(), 0);
    EXPECT_EQ(frames, 3);
}

// Compares random graphs with working everything out from scratch.
TEST(Reactive, RandomGraphs) {
    std::mt19937 random(7);
    const auto pick = [&](int limit) {
        return static_cast<int>(random() % static_cast<unsigned>(limit));
    };
    for (int graph = 0; graph < 200; ++graph) {
        Values values;
        std::vector<std::unique_ptr<Sum>> sums;
        std::vector<std::function<int(bool)>> nodes; // the argument: from scratch
        for (Source::Field field = 0; field < 8; ++field) {
            nodes.emplace_back([&values, field](bool scratch) {
                return scratch ? values.values[field] : values.get(field);
            });
        }
        const auto combine = [&] {
            const auto a = nodes[static_cast<std::size_t>(pick(static_cast<int>(nodes.size())))];
            const auto b = nodes[static_cast<std::size_t>(pick(static_cast<int>(nodes.size())))];
            const auto c = nodes[static_cast<std::size_t>(pick(static_cast<int>(nodes.size())))];
            return [a, b, c](bool scratch) {
                return (a(scratch) % 2 == 0 ? b(scratch) : c(scratch) + a(scratch)) % 5;
            };
        };
        for (int i = 0; i < 10; ++i) {
            const auto work = combine();
            sums.push_back(std::make_unique<Sum>([work] { return work(false); }));
            nodes.emplace_back([work, sum = sums.back().get()](bool scratch) {
                return scratch ? work(true) : sum->get();
            });
        }
        Scope scope;
        struct Shown {
            std::function<int(bool)> work;
            int value;
            Work *effect;
        };
        std::vector<std::unique_ptr<Shown>> effects;
        for (int i = 0; i < 6; ++i) {
            auto &shown = *effects.emplace_back(std::make_unique<Shown>(combine(), 0, nullptr));
            shown.effect = &scope.add<Work>([&shown](Work &) { shown.value = shown.work(false); });
        }
        for (int step = 0; step < 30; ++step) {
            std::vector<int> runs;
            for (const auto &shown : effects) {
                runs.push_back(shown->effect->runs);
            }
            for (int change = pick(4); change >= 0; --change) {
                values.set(static_cast<Source::Field>(pick(8)), pick(5));
            }
            Reactor::run_effects();
            for (std::size_t i = 0; i < effects.size(); ++i) {
                ASSERT_EQ(effects[i]->value, effects[i]->work(true));
                ASSERT_LE(effects[i]->effect->runs, runs[i] + 1);
            }
        }
    }
    Reactor::stop_unused_services();
    EXPECT_EQ(Reactor::edges(), 0U);
}

} // namespace
