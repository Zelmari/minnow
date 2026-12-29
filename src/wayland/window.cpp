#include "wayland/window.hpp"

#include "wayland/internal.hpp"
#include "wayland/seat.hpp"
#include "wayland/shared_memory.hpp"

#include <algorithm>
#include <cmath>

namespace minnow::wayland {
namespace {

using namespace std::chrono_literals;

// How long a window must be quiet before it gives up its second buffer, and how
// much later that may happen to share a wakeup.
// How long to wait after there was no buffer for a frame.
constexpr auto retry_time = 1s;

// Tells our windows from other surfaces on the same connection.
const char *const window_tag = "minnow-window";

Area whole(Size size) noexcept {
    return {0, 0, size.width, size.height};
}

} // namespace

Window *window_of(wl_surface *surface) noexcept {
    auto *proxy = reinterpret_cast<wl_proxy *>(surface);
    if (surface == nullptr || wl_proxy_get_tag(proxy) != &window_tag) {
        return nullptr;
    }
    return static_cast<Window *>(wl_proxy_get_user_data(proxy));
}

struct Window::Events {
    static void enter(Window &self, wl_output *output) {
        self.entered_.push_back(output);
        self.guess_scale();
    }
    static void leave(Window &self, wl_output *output) {
        std::erase(self.entered_, output);
        self.guess_scale();
    }
    static void whole_scale(Window &self, std::int32_t factor) {
        if (self.fractional_scale_ == nullptr && factor > 0) {
            self.scale_known_ = true;
            self.set_scale(static_cast<std::uint32_t>(std::min(factor, 100)) * 120);
        }
    }
    static void fractional_scale(Window &self, std::uint32_t scale) {
        if (scale > 0) {
            self.scale_known_ = true;
            self.set_scale(scale);
        }
    }
    static void frame(Window &self, std::uint32_t) {
        self.frame_callback_.reset();
        if (self.frame_wanted_) {
            self.schedule_frame();
        }
    }

    static void around(Window &self, std::uint32_t) {
        self.around_callback_.reset();
        self.placed_around_ = self.sent_around_;
    }

    static constexpr wl_surface_listener surface{
        .enter = Callback<enter>::call,
        .leave = Callback<leave>::call,
        .preferred_buffer_scale = Callback<whole_scale>::call,
        .preferred_buffer_transform = ignore,
    };
    static constexpr wp_fractional_scale_v1_listener scale{.preferred_scale =
                                                               Callback<fractional_scale>::call};
    static constexpr wl_callback_listener callback{.done = Callback<frame>::call};
    static constexpr wl_callback_listener around_callback{.done = Callback<around>::call};
};

Window::Window(Connection &connection, WindowOwner &owner)
    : connection_(connection), owner_(owner), quiet_(connection.loop(),
                                                     [this] {
                                                         if (buffers_ != nullptr) {
                                                             buffers_->trim();
                                                         }
                                                     }),
      retry_(connection.loop(), [this] { connection_.internal().schedule(*this); }) {}

// Every kind of window has already called hide().
Window::~Window() {
    std::erase(connection_.internal().closed, this);
    for (auto *popup : popups_) {
        popup->parent_ = nullptr;
    }
}

Result<void> Window::show() {
    if (visible()) {
        return {};
    }
    auto &internal = connection_.internal();
    if (connection_.display() == nullptr || internal.compositor == nullptr ||
        internal.shm == nullptr) {
        return failure("There is no usable connection to a compositor");
    }
    create_surface();
    commit_wanted_ = true;
    if (auto created = create_role(); !created) {
        hide();
        return created;
    }
    internal.window_shown(*this);
    internal.schedule(*this);
    return {};
}

void Window::create_surface() {
    auto &internal = connection_.internal();
    surface_.reset(wl_compositor_create_surface(internal.compositor.get()));
    wl_surface_add_listener(surface_.get(), &Events::surface, this);
    wl_proxy_set_tag(reinterpret_cast<wl_proxy *>(surface_.get()), &window_tag);
    if (auto *viewporter = internal.manager<wp_viewporter>()) {
        viewport_.reset(wp_viewporter_get_viewport(viewporter, surface_.get()));
        if (auto *scales = internal.manager<wp_fractional_scale_manager_v1>()) {
            fractional_scale_.reset(
                wp_fractional_scale_manager_v1_get_fractional_scale(scales, surface_.get()));
            wp_fractional_scale_v1_add_listener(fractional_scale_.get(), &Events::scale, this);
        }
    }
    regions_changed_ =
        input_area_ || !opaque_area_.empty() || !blur_area_.empty() || around() != Margins{};
}

void Window::hide() noexcept {
    if (!visible()) {
        return;
    }
    // The compositor insists that the newest popup goes first.
    while (!popups_.empty() && std::ranges::any_of(popups_, &Popup::visible)) {
        auto *newest = *std::ranges::find_last_if(popups_, &Popup::visible).begin();
        newest->hide();
        connection_.internal().tell_closed(*newest);
    }
    connection_.internal().window_hidden(*this);
    frame_callback_.reset();
    around_callback_.reset();
    placed_around_ = sent_around_ = {};
    effect_.reset();
    fractional_scale_.reset();
    viewport_.reset();
    destroy_role();
    surface_.reset();
    solid_buffer_.reset();
    if (buffers_ != nullptr) {
        buffers_->clear();
    }
    quiet_.stop();
    retry_.stop();
    failing_ = false;
    entered_.clear();
    home_ = nullptr;
    size_ = drawn_size_ = {};
    solid_.reset();
    scale_ = 120;
    configured_ = unconfirmed_ = scale_known_ = news_ = resized_ = false;
    frame_wanted_ = commit_wanted_ = mapped_ = around_resized_ = false;
}

void Window::close() {
    if (visible()) {
        hide();
        connection_.internal().tell_closed(*this);
    }
}

void Window::stay_on(const Monitor &monitor) noexcept {
    home_ = monitor.output;
    if (!scale_known_) {
        scale_ = static_cast<std::uint32_t>(std::lround(monitor.scale * 120));
        guess_scale();
    }
}

void Window::monitor_removed(wl_output *output) {
    std::erase(entered_, output);
    if (home_ == output) {
        close();
    } else if (visible()) {
        guess_scale();
    }
}

Window &Window::key_target() noexcept {
    auto *target = this;
    while (true) {
        const auto newest = std::ranges::find_last_if(target->popups_, [](const auto *popup) {
            return popup->visible() && popup->takes_keys_of_parent();
        });
        if (newest.empty()) {
            return *target;
        }
        target = newest.front();
    }
}

bool Window::popups_need_keyboard() const noexcept {
    return std::ranges::any_of(popups_, [](const auto *popup) {
        return (popup->visible() && popup->takes_keys_of_parent()) || popup->popups_need_keyboard();
    });
}

Size Window::pixel_size() const noexcept {
    const auto scaled = [this](int side) {
        return static_cast<int>((std::int64_t{side} * scale_ + 60) / 120);
    };
    if (size_.empty()) {
        return {};
    }
    return {std::clamp(scaled(size_.width), 1, side_limit),
            std::clamp(scaled(size_.height), 1, side_limit)};
}

void Window::set_scale(std::uint32_t scale) {
    scale = std::min(scale, 120U * 100);
    if (std::exchange(scale_, scale) != scale && configured_) {
        news_ = resized_ = true;
        connection_.internal().schedule(*this);
    }
}

// For compositors that do not send a scale. Without a viewport, buffers can only
// be larger by a whole number.
void Window::guess_scale() {
    if (scale_known_ || (fractional_scale_ != nullptr && !entered_.empty())) {
        return;
    }
    double scale = 0;
    for (const auto *output : entered_) {
        if (const auto *monitor = connection_.monitor(output)) {
            scale = std::max(scale, monitor->scale);
        }
    }
    if (scale == 0) {
        const auto *monitor = home_ != nullptr ? connection_.monitor(home_) : nullptr;
        scale = monitor != nullptr ? monitor->scale : scale_ / 120.0;
    }
    if (viewport_ == nullptr) {
        scale = std::ceil(scale);
    }
    set_scale(static_cast<std::uint32_t>(std::lround(scale * 120)));
}

void Window::configure(Size size, std::uint32_t serial) {
    serial_ = serial;
    unconfirmed_ = true;
    commit_wanted_ = true;
    if (!std::exchange(configured_, true)) {
        news_ = resized_ = true;
    }
    set_size(size);
    connection_.internal().schedule(*this);
}

void Window::set_size(Size size) {
    size = {std::clamp(size.width, 1, side_limit), std::clamp(size.height, 1, side_limit)};
    if (std::exchange(size_, size) != size) {
        news_ = resized_ = true;
        regions_changed_ = regions_changed_ || around() != Margins{};
    }
}

void Window::changed() {
    if (visible()) {
        commit_wanted_ = true;
        connection_.internal().schedule(*this);
    }
}

void Window::around_changed() {
    regions_changed_ = true;
    changed();
}

// Without waiting for the compositor to confirm the size: until then it would
// show the old picture where the larger window begins.
void Window::resize_around(const Margins &before) {
    if (configured_) {
        const auto now = around();
        set_size({size_.width + now.left + now.right - before.left - before.right,
                  size_.height + now.top + now.bottom - before.top - before.bottom});
        around_resized_ = resized_ = true;
    }
}

Size Window::content_size() const noexcept {
    if (size_.empty()) {
        return {};
    }
    const auto [top, right, bottom, left] = around();
    return {std::max(size_.width - left - right, 1), std::max(size_.height - top - bottom, 1)};
}

void Window::request_frame() {
    if (visible() && !std::exchange(frame_wanted_, true)) {
        schedule_frame();
    }
}

void Window::schedule_frame() {
    // Otherwise the end of this frame, or the first size, starts the next one.
    if (configured_ && frame_callback_ == nullptr) {
        connection_.internal().schedule(*this);
    }
}

void Window::buffer_available() {
    if (resized_ || frame_wanted_) {
        connection_.internal().schedule(*this);
    } else if (!quiet_.running()) {
        buffers_->trim();
    }
}

void Window::update() {
    if (!visible()) {
        return;
    }
    if (configured_ && !retry_.running() &&
        (resized_ || (frame_wanted_ && frame_callback_ == nullptr))) {
        draw();
    }
    send_changes();
}

void Window::send_changes() {
    // Before the first frame there is only the request for a size to send.
    if (visible() && commit_wanted_ && !around_resized_ &&
        (mapped_ || (!configured_ && asks_first()))) {
        send_state();
        wl_surface_commit(surface_.get());
    }
}

void Window::draw() {
    if (buffers_ == nullptr) {
        set_buffers(nullptr);
    }
    const Size pixels = pixel_size();
    if (!buffers_->ready(pixels)) {
        return; // buffer_available() comes back here.
    }
    const bool everything = std::exchange(resized_, false) || pixels != drawn_size_;
    frame_wanted_ = false;
    Changes changes;
    const auto *before = buffers_.get();
    owner_.prepare(changes);
    if (buffers_.get() != before) {
        return; // set_buffers() has asked for another frame, which paints everything.
    }
    // Hidden, and perhaps shown again, in which case everything starts over. Or
    // there is more room around it now, and update() comes again.
    if (!configured_ || resized_) {
        return;
    }
    auto damage = changes.damage;
    damage.clip(pixels);
    if (changes.solid) {
        damage.clear();
    }
    if (everything || changes.solid != solid_) {
        damage = Damage(whole(pixels));
    }
    if (damage.empty()) {
        // Something that moves too slowly to change a pixel each time still has
        // to wait for the monitor.
        if (frame_wanted_) {
            ask_for_callback();
            commit_wanted_ = true;
        }
        // Getting ready may have loaded something that nobody used.
        if (buffers_->has_spare() && !quiet_.running()) {
            quiet_.start(buffers_->quiet_time(), buffers_->quiet_time());
        }
        return;
    }
    if (changes.solid && viewport_ != nullptr) {
        // The old one stays until the compositor has the new one.
        const auto previous = std::move(solid_buffer_);
        solid_buffer_ = solid_buffer(connection_, *changes.solid);
        if (solid_buffer_ != nullptr) {
            commit(damage, changes.solid);
            buffers_->clear();
            quiet_.stop();
            return;
        }
    }
    Frame frame{.size = pixels, .pixels = nullptr, .stride = 0, .repaint = damage};
    if (auto begun = buffers_->begin(frame); !begun) {
        // What was wanted still is, but trying again at once would keep the
        // computer busy with failing.
        resized_ = everything;
        frame_wanted_ = true;
        drawn_size_ = {};
        retry_.start(retry_time);
        if (!std::exchange(failing_, true)) {
            connection_.internal().problem(std::move(begun.error()));
        }
        return;
    }
    if (changes.solid && frame.pixels != nullptr) {
        for (int y = 0; y < pixels.height; ++y) {
            std::fill_n(frame.pixels + std::ptrdiff_t{y} * frame.stride, pixels.width,
                        *changes.solid);
        }
    } else {
        const auto *buffers = buffers_.get();
        owner_.paint(frame);
        if (!configured_ || buffers_.get() != buffers) {
            return;
        }
    }
    commit(damage, changes.solid);
}

void Window::commit(const Damage &damage, std::optional<std::uint32_t> solid) {
    if (viewport_ != nullptr) {
        wp_viewport_set_destination(viewport_.get(), size_.width, size_.height);
    } else {
        wl_surface_set_buffer_scale(surface_.get(), static_cast<int>(scale_ / 120));
    }
    ask_for_callback();
    send_state();
    solid_ = solid;
    failing_ = around_resized_ = false;
    drawn_size_ = pixel_size();
    if (solid && solid_buffer_ != nullptr) {
        wl_surface_attach(surface_.get(), solid_buffer_.get(), 0, 0);
        wl_surface_damage_buffer(surface_.get(), 0, 0, 1, 1);
        wl_surface_commit(surface_.get());
    } else {
        buffers_->commit(surface_.get(), damage);
        solid_buffer_.reset();
        if (buffers_->has_spare()) {
            quiet_.start(buffers_->quiet_time(), buffers_->quiet_time());
        }
    }
    if (!std::exchange(mapped_, true)) {
        for (auto *popup : popups_) {
            popup->attach_to_parent();
        }
        appeared();
    }
}

void Window::ask_for_callback() {
    frame_callback_.reset(wl_surface_frame(surface_.get()));
    wl_callback_add_listener(frame_callback_.get(), &Events::callback, this);
}

// Everything that takes effect with the next commit, other than the picture.
void Window::send_state() {
    commit_wanted_ = false;
    if (const auto room = around(); room != sent_around_) {
        for (auto *popup : popups_) {
            popup->follow_parent(room.left - sent_around_.left, room.top - sent_around_.top);
        }
        sent_around_ = room;
        if (mapped_) {
            // The answer comes just before the commit has an effect.
            around_callback_.reset(wl_display_sync(connection_.display()));
            wl_callback_add_listener(around_callback_.get(), &Events::around_callback, this);
        } else {
            placed_around_ = room;
        }
    }
    // A new size is only confirmed together with a picture of that size.
    if (unconfirmed_ && !resized_ && may_confirm()) {
        unconfirmed_ = false;
        acknowledge(serial_);
    }
    if (std::exchange(regions_changed_, false)) {
        if (input_area_) {
            send_region(wl_surface_set_input_region, *input_area_);
        } else if (const auto room = around(); room != Margins{}) {
            const auto [width, height] = content_size();
            send_region(wl_surface_set_input_region, {{room.left, room.top, width, height}});
        } else {
            wl_surface_set_input_region(surface_.get(), nullptr);
        }
        send_region(wl_surface_set_opaque_region, opaque_area_);
        send_blur();
    }
}

void Window::send_region(void (*request)(wl_surface *, wl_region *),
                         const std::vector<Area> &areas) {
    const Owned<wl_region> region(
        wl_compositor_create_region(connection_.internal().compositor.get()));
    for (const auto &area : areas) {
        wl_region_add(region.get(), area.x, area.y, area.width, area.height);
    }
    request(surface_.get(), region.get());
}

void Window::send_blur() {
    if (effect_ == nullptr) {
        auto *manager = connection_.internal().manager<ext_background_effect_manager_v1>();
        if (manager == nullptr || blur_area_.empty()) {
            return;
        }
        effect_.reset(
            ext_background_effect_manager_v1_get_background_effect(manager, surface_.get()));
    }
    const Owned<wl_region> region(
        wl_compositor_create_region(connection_.internal().compositor.get()));
    for (const auto &area : blur_area_) {
        wl_region_add(region.get(), area.x, area.y, area.width, area.height);
    }
    ext_background_effect_surface_v1_set_blur_region(effect_.get(), region.get());
}

void Window::set_input_area(std::optional<std::vector<Area>> areas) {
    if (areas != input_area_) {
        input_area_ = std::move(areas);
        regions_changed_ = true;
        changed();
    }
}

void Window::set_opaque_area(std::vector<Area> areas) {
    if (areas != opaque_area_) {
        opaque_area_ = std::move(areas);
        regions_changed_ = true;
        changed();
    }
}

void Window::set_blur_area(std::vector<Area> areas) {
    if (areas != blur_area_) {
        blur_area_ = std::move(areas);
        regions_changed_ = true;
        changed();
    }
}

void Window::set_cursor(Cursor cursor) {
    if (std::exchange(cursor_, cursor) != cursor) {
        for (const auto &seat : connection_.internal().seats) {
            seat->cursor_changed(*this);
        }
    }
}

void Window::set_text_field(std::optional<TextField> field) {
    if (field != text_field_) {
        text_field_ = std::move(field);
        for (const auto &seat : connection_.internal().seats) {
            seat->text_field_changed(*this);
        }
    }
}

void Window::set_buffers(std::unique_ptr<Buffers> buffers) {
    buffers_ = buffers != nullptr ? std::move(buffers) : shared_memory_buffers(connection_);
    buffers_->available = [this] { buffer_available(); };
    buffers_->lost = [this] { start_over(); };
    start_over();
}

void Window::start_over() {
    drawn_size_ = {};
    retry_.stop();
    failing_ = false;
    if (visible()) {
        // A frame may be waiting already, for buffers that will never call or to try again.
        frame_wanted_ = true;
        connection_.internal().schedule(*this);
    }
}

} // namespace minnow::wayland
