#include "base/reactive.hpp"

#include <algorithm>
#include <vector>

namespace minnow::detail {

// One effect reading one field. Edges live in one vector and point to each
// other by number, which takes half the memory of separate allocations.
struct Edge {
    Source *source; // null: the source is gone
    Effect *effect; // null: a Hold
    std::uint32_t next_read;
    std::uint32_t previous_reader, next_reader;
    std::uint32_t field : 31;
    std::uint32_t seen : 1;
};

struct Run {
    Effect *effect;
    std::uint32_t last_edge = 0;
};

struct Graph {
    static constexpr int max_rounds = 100;
    static constexpr std::uint32_t show_bit = std::uint32_t{1} << 31;

    // Edge 0 is never used, so that 0 can mean none.
    std::vector<Edge> edges{Edge{}};
    std::uint32_t free_edge = 0;
    std::size_t edge_count = 0;
    std::uint32_t next_order = 0;
    Run *current = nullptr;
    int depth = 0;
    bool busy = false;
    std::vector<Effect *> pending, batch;
    std::vector<Service *> leaving;
    Owned *retired = nullptr;
    Reactor *reactor = nullptr;

    std::uint32_t add_edge(Source &source, Effect *effect, Source::Field field) {
        std::uint32_t id = free_edge;
        if (id != 0) {
            free_edge = edges[id].next_read;
        } else {
            id = static_cast<std::uint32_t>(edges.size());
            edges.emplace_back();
        }
        edges[id] = {&source, effect, 0, 0, source.first_edge_, field, 1};
        if (source.first_edge_ != 0) {
            edges[source.first_edge_].previous_reader = id;
        }
        source.first_edge_ = id;
        ++edge_count;
        return id;
    }

    // Does not touch the list of the effect.
    void remove_edge(std::uint32_t id) noexcept {
        auto &edge = edges[id];
        if (auto *source = edge.source) {
            if (edge.previous_reader != 0) {
                edges[edge.previous_reader].next_reader = edge.next_reader;
            } else {
                source->first_edge_ = edge.next_reader;
            }
            if (edge.next_reader != 0) {
                edges[edge.next_reader].previous_reader = edge.previous_reader;
            }
            if (!source->used()) {
                unused(*source);
            }
        }
        edge = {};
        edge.next_read = free_edge;
        free_edge = id;
        --edge_count;
    }

    void drop_reads(Effect &effect) noexcept {
        for (auto id = std::exchange(effect.first_read_, 0); id != 0;) {
            const auto next = edges[id].next_read;
            remove_edge(id);
            id = next;
        }
    }

    void touch(Source &source) {
        if (source.kind_ == Source::Kind::plain) {
            return;
        }
        if (!source.started_) {
            source.started_ = true;
            const Untracked untracked;
            static_cast<Service &>(source).start();
        }
    }

    void unused(Source &source) noexcept {
        if (source.started_ && !source.leaving_) {
            source.leaving_ = true;
            leaving.push_back(&static_cast<Service &>(source));
        }
        if (source.leaving_ && reactor) {
            reactor->linger_.start(std::chrono::seconds(5), std::chrono::seconds(5));
        }
    }

    void stop_unused() noexcept {
        while (!leaving.empty()) {
            auto *service = leaving.back();
            leaving.pop_back();
            service->leaving_ = false;
            if (!service->used() && service->started_) {
                service->started_ = false;
                const Untracked untracked;
                service->stop();
            }
        }
    }

    void read(Source &source, Source::Field field) {
        touch(source);
        if (!current) {
            if (!source.used()) {
                unused(source);
            }
            return;
        }
        auto &effect = *current->effect;
        if (effect.state_ >= Effect::State::paused) {
            return;
        }
        // Mostly the same fields are read in the same order as last time.
        const auto last = current->last_edge;
        const auto next = last != 0 ? edges[last].next_read : effect.first_read_;
        if (next != 0 && edges[next].source == &source && edges[next].field == field) {
            edges[next].seen = 1;
            current->last_edge = next;
            return;
        }
        // The edge is in both lists if it exists, so the shorter one decides.
        for (auto a = effect.first_read_, b = source.first_edge_; a != 0 && b != 0;
             a = edges[a].next_read, b = edges[b].next_reader) {
            const auto found = edges[a].source == &source && edges[a].field == field   ? a
                               : edges[b].effect == &effect && edges[b].field == field ? b
                                                                                       : 0;
            if (found != 0) {
                if (edges[found].seen == 0) {
                    edges[found].seen = 1;
                    current->last_edge = found;
                }
                return;
            }
        }
        const auto added = add_edge(source, &effect, field);
        edges[added].next_read = next;
        (last != 0 ? edges[last].next_read : effect.first_read_) = added;
        current->last_edge = added;
    }

    void mark(Effect &effect, Effect::State state) noexcept {
        if (effect.state_ >= state) {
            return;
        }
        const bool was_clean = std::exchange(effect.state_, state) == Effect::State::clean;
        if (!was_clean) {
            return;
        }
        if (effect.computed_) {
            mark_readers(static_cast<Computed &>(effect), Effect::State::check);
        } else {
            enqueue(effect);
        }
    }

    void mark_reader(const Edge &edge, Effect::State state) noexcept {
        // A running effect that has not come to this field yet will see the new value.
        if (edge.effect && (!edge.effect->running_ || edge.seen != 0)) {
            mark(*edge.effect, state);
        }
    }

    void mark_readers(Source &source, Effect::State state) noexcept {
        for (auto id = source.first_edge_; id != 0; id = edges[id].next_reader) {
            mark_reader(edges[id], state);
        }
    }

    void enqueue(Effect &effect) noexcept {
        if (effect.queued_) {
            return;
        }
        if (pending.empty() && !busy) {
            wake();
        }
        effect.queued_ = true;
        pending.push_back(&effect);
    }

    void wake() noexcept;

    void forget(Effect &effect) noexcept {
        if (std::exchange(effect.queued_, false)) {
            std::erase(pending, &effect);
            std::ranges::replace(batch, &effect, nullptr);
        }
    }

    // Brings the computed values an effect uses up to date. That marks the
    // effect as dirty if one of them is different.
    void check_reads(Effect &effect) {
        for (auto id = effect.first_read_; id != 0; id = edges[id].next_read) {
            auto *source = edges[id].source;
            if (source && source->kind_ == Source::Kind::computed) {
                update(static_cast<Computed &>(*source));
                if (effect.state_ != Effect::State::check) {
                    return;
                }
            }
        }
    }

    void update(Effect &effect) {
        if (effect.state_ == Effect::State::check) {
            check_reads(effect);
            if (effect.state_ == Effect::State::check) {
                effect.state_ = Effect::State::clean;
            }
        }
        if (effect.state_ == Effect::State::dirty) {
            execute(effect);
        }
    }

    void execute(Effect &effect) {
        effect.state_ = Effect::State::clean;
        for (auto id = effect.first_read_; id != 0; id = edges[id].next_read) {
            edges[id].seen = 0;
        }
        Run run{.effect = &effect};
        {
            // Lua errors are exceptions that may come through here.
            struct Running {
                Running(Graph &its_graph, Effect &its_effect, Run &run)
                    : graph(its_graph), effect(its_effect),
                      previous(std::exchange(its_graph.current, &run)) {
                    ++graph.depth;
                    effect.running_ = true;
                }
                ~Running() {
                    effect.running_ = false;
                    --graph.depth;
                    graph.current = previous;
                }
                Running(const Running &) = delete;
                Running &operator=(const Running &) = delete;
                Graph &graph;
                Effect &effect;
                Run *previous;
            };
            const Running running(*this, effect, run);
            effect.run();
        }
        if (effect.state_ >= Effect::State::paused) {
            drop_reads(effect);
        } else {
            drop_unseen(effect);
        }
        if (depth == 0) {
            destroy_retired();
        }
    }

    void drop_unseen(Effect &effect) noexcept {
        std::uint32_t kept = 0;
        for (auto id = effect.first_read_; id != 0;) {
            const auto next = edges[id].next_read;
            if (edges[id].seen != 0) {
                kept = id;
            } else {
                (kept != 0 ? edges[kept].next_read : effect.first_read_) = next;
                remove_edge(id);
            }
            id = next;
        }
    }

    void destroy_retired() noexcept {
        while (auto *owned = retired) {
            retired = owned->next_;
            delete owned;
        }
    }

    void run_effects() {
        if (busy) {
            return;
        }
        busy = true;
        for (int round = 0; !pending.empty(); ++round) {
            if (round == max_rounds) {
                give_up();
                break;
            }
            std::ranges::sort(pending, {}, &Effect::order_);
            auto end = std::ranges::find_if(
                pending, [](const auto *effect) { return (effect->order_ & show_bit) != 0; });
            if (end == pending.begin()) {
                end = pending.end();
            }
            batch.assign(pending.begin(), end);
            pending.erase(pending.begin(), end);
            for (auto &entry : batch) {
                if (auto *effect = std::exchange(entry, nullptr)) {
                    effect->queued_ = false;
                    update(*effect);
                }
            }
            batch.clear();
        }
        busy = false;
        if (pending.capacity() > 256) {
            pending = {};
            batch = {};
        }
    }

    void give_up() {
        for (auto *effect : std::exchange(pending, {})) {
            effect->queued_ = false;
            // Its computed values must be up to date, or it would not hear
            // about their next change.
            effect->state_ = Effect::State::check;
            check_reads(*effect);
            effect->state_ = Effect::State::clean;
            effect->endless();
        }
    }
};

namespace {
Graph graph;
}

void Graph::wake() noexcept {
    if (reactor) {
        reactor->loop_.defer([] { graph.run_effects(); });
    }
}

} // namespace minnow::detail

namespace minnow {

using detail::graph;

Source::~Source() {
    for (auto id = first_edge_; id != 0;) {
        auto &edge = graph.edges[id];
        edge.source = nullptr;
        id = edge.next_reader;
    }
}

void Source::read(Field field) {
    graph.read(*this, field & ~detail::Graph::show_bit);
}

void Source::changed(Field field) noexcept {
    field &= ~detail::Graph::show_bit;
    for (auto id = first_edge_; id != 0; id = graph.edges[id].next_reader) {
        if (graph.edges[id].field == field) {
            graph.mark_reader(graph.edges[id], Effect::State::dirty);
        }
    }
}

void Source::all_changed() noexcept {
    graph.mark_readers(*this, Effect::State::dirty);
}

bool Source::used(Field field) const noexcept {
    for (auto id = first_edge_; id != 0; id = graph.edges[id].next_reader) {
        if (graph.edges[id].field == field && graph.edges[id].effect) {
            return true;
        }
    }
    return false;
}

Source::Hold::Hold(Source &source) : edge_(graph.add_edge(source, nullptr, 0)) {
    graph.touch(source);
}

Source::Hold &Source::Hold::operator=(Hold &&other) noexcept {
    std::swap(edge_, other.edge_);
    return *this;
}

Source::Hold::~Hold() {
    if (edge_ != 0) {
        graph.remove_edge(edge_);
    }
}

void Service::end() noexcept {
    std::erase(graph.leaving, this);
}

Scope::~Scope() {
    clear();
}

void Scope::adopt(std::unique_ptr<Owned> owned) noexcept {
    if (paused_) {
        owned->pause();
    }
    owned->next_ = first_;
    owned->place_ = &first_;
    if (first_) {
        first_->place_ = &owned->next_;
    }
    first_ = owned.release();
}

void Scope::remove(Owned &owned) noexcept {
    if (!owned.place_) {
        return; // it is on its way out already
    }
    *owned.place_ = owned.next_;
    if (owned.next_) {
        owned.next_->place_ = owned.place_;
    }
    end(owned);
}

void Scope::end(Owned &owned) noexcept {
    owned.place_ = nullptr;
    if (graph.depth == 0) {
        delete &owned;
    } else {
        owned.retire();
        owned.next_ = std::exchange(graph.retired, &owned);
    }
}

void Scope::clear() noexcept {
    while (auto *owned = first_) {
        first_ = owned->next_;
        if (first_) {
            first_->place_ = &first_;
        }
        end(*owned);
    }
}

void Scope::pause() noexcept {
    paused_ = true;
    for (auto *owned = first_; owned; owned = owned->next_) {
        owned->pause();
    }
}

void Scope::resume() {
    paused_ = false;
    for (auto *owned = first_; owned; owned = owned->next_) {
        owned->resume();
    }
}

void Scope::retire() noexcept {
    for (auto *owned = first_; owned; owned = owned->next_) {
        owned->retire();
    }
}

Effect::Effect(Phase phase) noexcept
    : order_((graph.next_order++ & ~detail::Graph::show_bit) |
             (phase == Phase::show ? detail::Graph::show_bit : 0)) {}

Effect::~Effect() {
    graph.forget(*this);
    graph.drop_reads(*this);
}

void Effect::run_first() {
    if (state_ == State::dirty && !queued_) {
        graph.execute(*this);
    }
}

void Effect::pause() noexcept {
    if (state_ != State::retired) {
        state_ = State::paused;
        graph.forget(*this);
        graph.drop_reads(*this);
    }
}

void Effect::resume() {
    if (state_ == State::paused) {
        state_ = State::dirty;
        graph.enqueue(*this);
    }
}

void Effect::retire() noexcept {
    pause();
    state_ = State::retired;
}

Computed::Computed() noexcept : Service(Kind::computed) {
    computed_ = true;
}

bool Computed::refresh() {
    if (running_) {
        return false;
    }
    graph.update(*this);
    read(0);
    return true;
}

void Computed::run() {
    if (compute()) {
        graph.mark_readers(*this, State::dirty);
    }
}

void Computed::stop() noexcept {
    graph.drop_reads(*this);
    state_ = State::dirty;
}

Untracked::Untracked() noexcept : previous_(nullptr) {
    previous_ = std::exchange(graph.current, nullptr);
}

Untracked::~Untracked() {
    graph.current = previous_;
}

Reactor::Reactor(Loop &loop) : loop_(loop), linger_(loop, [] { graph.stop_unused(); }) {
    graph.reactor = this;
    if (!graph.pending.empty()) {
        graph.wake();
    }
}

Reactor::~Reactor() {
    graph.reactor = nullptr;
}

void Reactor::run_effects() {
    graph.run_effects();
}

void Reactor::stop_unused_services() noexcept {
    graph.stop_unused();
}

const Effect *Reactor::current() noexcept {
    return graph.current ? graph.current->effect : nullptr;
}

std::size_t Reactor::edges() noexcept {
    return graph.edge_count;
}

} // namespace minnow
