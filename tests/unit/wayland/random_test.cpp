// Owners that do anything at any time: hide, show, destroy and replace windows,
// their own and others, in every call they get. The compositor does the same with
// monitors, seats and sizes. Nothing here checks one feature. The compositor in
// the fixture finds every request that a real one would refuse, and the sanitizers
// find the rest.

#include "fixture.hpp"
#include "keymap.hpp"

#include <cstdlib>
#include <linux/input-event-codes.h>
#include <random>

namespace minnow::wayland {
namespace {

class RandomTest : public WaylandTest {
  protected:
    enum class Kind : std::uint8_t { popup, toplevel, layer };
    struct Item {
        Owner owner;
        std::unique_ptr<Window> window;
        Kind kind = Kind::toplevel;
    };

    int roll(int below) { return std::uniform_int_distribution(0, below - 1)(random); }
    template <typename T> auto &any(std::vector<T> &list) {
        return list[static_cast<std::size_t>(roll(static_cast<int>(list.size())))];
    }

    // Replaces the window of an item with a new one of any kind.
    void open(Item &item) {
        item.owner.window = nullptr;
        item.window.reset();
        std::vector<Window *> parents;
        for (const auto &other : items) {
            if (other->window != nullptr && other->window->visible()) {
                parents.push_back(other->window.get());
            }
        }
        switch (roll(4)) {
        case 0:
            if (!parents.empty()) {
                item.kind = Kind::popup;
                item.window = std::make_unique<Popup>(
                    *any(parents), item.owner,
                    Popup::Options{.size = {roll(200) + 1, roll(100) + 1},
                                   .anchor = {0, 0, 10, 10},
                                   .grab = roll(2) == 0 ? std::nullopt
                                                        : std::optional(UserAction{1, 1}),
                                   .keyboard = roll(2) == 0});
                break;
            }
            [[fallthrough]];
        case 1:
            item.kind = Kind::toplevel;
            item.window = std::make_unique<Toplevel>(*connection, item.owner,
                                                     Toplevel::Options{.size = {200, 100}});
            break;
        default: {
            auto options = bar(roll(50) + 1);
            options.keyboard = static_cast<KeyboardMode>(roll(3));
            const auto monitors = connection->monitors();
            if (roll(2) == 0 && !monitors.empty()) {
                options.monitor =
                    monitors[static_cast<std::size_t>(roll(static_cast<int>(monitors.size())))]
                        ->name;
            }
            item.kind = Kind::layer;
            item.window = std::make_unique<LayerWindow>(*connection, item.owner, options);
        }
        }
        item.owner.window = item.window.get();
        // May fail, for example because the parent was just replaced.
        (void)item.window->show();
    }

    void act(Item &item) {
        if (depth > 3) {
            return;
        }
        ++depth;
        if (item.window == nullptr) {
            if (!painting) {
                open(item);
            }
        } else {
            // While it paints, an owner may do no more than hide.
            switch (roll(painting ? 3 : 10)) {
            case 0:
                item.window->hide();
                break;
            case 1:
                item.window->request_frame();
                break;
            case 2:
                item.window->set_opaque_area({{0, 0, roll(10), 5}});
                break;
            case 3:
                (void)item.window->show();
                break;
            case 4:
                item.owner.window = nullptr;
                item.window.reset();
                break;
            case 5:
                open(item);
                break;
            case 6:
                item.window->set_cursor(static_cast<Cursor>(roll(30)));
                break;
            case 7:
                item.window->set_text_field(
                    roll(2) == 0 ? std::nullopt
                                 : std::optional(TextField{.text = "abc", .cursor = 1}));
                break;
            case 8:
                item.window->set_buffers(nullptr);
                break;
            default:
                if (item.kind == Kind::layer) {
                    auto *panel = static_cast<LayerWindow *>(item.window.get());
                    auto options = panel->options();
                    options.keyboard = static_cast<KeyboardMode>(roll(3));
                    if (roll(2) == 0) {
                        options.around = {roll(9), roll(9), roll(9), roll(9)};
                    } else {
                        options.size.height = roll(50) + 1;
                    }
                    // The answer may come much later, or the change never.
                    if (!panel->move_popups_first(options) || roll(2) == 0) {
                        EXPECT_TRUE(panel->change(options));
                    }
                } else if (item.kind == Kind::popup) {
                    auto *popup = static_cast<Popup *>(item.window.get());
                    auto options = popup->options();
                    options.around = {roll(9), roll(9), roll(9), roll(9)};
                    options.keyboard = roll(2) == 0;
                    options.anchor.x = roll(2);
                    options.size.width = roll(3) == 0 ? roll(200) + 1 : options.size.width;
                    EXPECT_TRUE(popup->change(options) || !popup->visible());
                }
            }
        }
        --depth;
    }

    void compositor_acts() {
        const auto count = static_cast<int>(compositor->window_count());
        auto *surface =
            count > 0 ? compositor->window(static_cast<std::size_t>(roll(count))) : nullptr;
        auto *seat = compositor->seats.empty() ? nullptr : any(compositor->seats).get();
        switch (roll(13)) {
        case 0:
            if (surface != nullptr) {
                surface->close();
            }
            break;
        case 1:
            if (surface != nullptr && surface->asked) {
                surface->configure({roll(300) + 1, roll(50) + 1});
            }
            break;
        case 2:
            if (surface != nullptr) {
                surface->set_scale(static_cast<std::uint32_t>(120 + roll(200)));
            }
            break;
        case 3:
            if (seat != nullptr && surface != nullptr) {
                seat->enter(*surface, 1, 1);
                seat->button(BTN_LEFT, true);
                seat->leave(*surface);
            }
            break;
        case 4:
            if (seat != nullptr && surface != nullptr) {
                seat->focus(*surface);
                seat->key(KEY_A, true);
            }
            break;
        case 5:
            if (seat != nullptr && surface != nullptr) {
                seat->unfocus(*surface);
            }
            break;
        case 6:
            if (seat != nullptr && surface != nullptr) {
                seat->text_enter(*surface);
                for (auto *input : seat->text_inputs) {
                    zwp_text_input_v3_send_commit_string(input, "x");
                }
                seat->text_done(seat->text.commits);
            }
            break;
        case 7:
            if (compositor->outputs.size() < 3) {
                compositor->add_output({.compositor = *compositor,
                                        .name = "MORE-" + std::to_string(++added),
                                        .mode = {800, 600}});
            }
            break;
        case 8:
            if (!compositor->outputs.empty()) {
                compositor->remove_output(*any(compositor->outputs), roll(2) == 0);
            }
            break;
        case 9:
            if (compositor->seats.size() < 2) {
                compositor->add_seat(7).keymap = layout;
            }
            break;
        case 10:
            if (seat != nullptr) {
                compositor->remove_seat(*seat);
            }
            break;
        case 11:
            if (seat != nullptr) {
                seat->set_capabilities(static_cast<std::uint32_t>(roll(8)));
            }
            break;
        default:
            compositor->hold_frames = !compositor->hold_frames;
            compositor->finish_frames();
        }
    }

    std::mt19937 random;
    std::vector<std::unique_ptr<Item>> items;
    const std::string layout = keymap("us");
    int depth = 0, added = 0;
    bool painting = false;
};

TEST_F(RandomTest, NothingAnOwnerDoesIsAMistake) {
    int painted = 0, closed = 0, keys = 0;
    // More of them find more: SEEDS=2000 takes about half a minute.
    const char *wanted = std::getenv("SEEDS");
    const unsigned seeds = wanted != nullptr ? static_cast<unsigned>(std::atoi(wanted)) : 60;
    for (unsigned seed = 1; seed <= seeds && !HasFailure(); ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        random.seed(seed);
        // Old shells close and open a popup to move it.
        start({.versions = {{"xdg_wm_base", seed % 3 == 0 ? 2 : 6}}});
        compositor->seats[0]->keymap = layout;
        for (int i = 0; i < 5; ++i) {
            auto &item = *items.emplace_back(std::make_unique<Item>());
            auto &owner = item.owner;
            // Most owners care about their own window.
            const auto maybe = [this, &item](int chance) {
                if (roll(chance) == 0) {
                    act(roll(2) == 0 ? item : *any(items));
                }
            };
            owner.on_closed = [maybe] { maybe(2); };
            owner.on_focus = [maybe](bool) { maybe(2); };
            owner.on_pointer = [maybe](const PointerEvent &) { maybe(3); };
            owner.on_key = [maybe](const KeyEvent &) { maybe(3); };
            owner.on_edit = [maybe](const TextEdit &) { maybe(3); };
            owner.on_paint = [this, maybe] {
                painting = true;
                maybe(20);
                painting = false;
            };
        }
        const auto on_monitor = [this](const Monitor &) {
            if (roll(2) == 0) {
                act(*any(items));
            }
        };
        const auto more = connection->on_monitor_added.listen(on_monitor);
        const auto less = connection->on_monitor_removed.listen(on_monitor);
        for (int step = 0; step < 300 && !lost; ++step) {
            roll(3) == 0 ? act(*any(items)) : compositor_acts();
            for (int turns = roll(3); turns > 0; --turns) {
                loop->turn(0ms);
            }
        }
        settle();
        for (const auto &item : items) {
            painted += item->owner.painted;
            closed += item->owner.closes;
            keys += static_cast<int>(item->owner.keys.size());
        }
        items.clear();
        settle();
        EXPECT_FALSE(lost) << *lost;
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
        EXPECT_EQ(compositor->surfaces.size(), 0U);
    }
    // It would prove little if nothing had happened.
    EXPECT_GT(painted, 1000);
    EXPECT_GT(closed, 200);
    EXPECT_GT(keys, 50);
}

} // namespace
} // namespace minnow::wayland
