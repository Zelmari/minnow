#include "ui/node.hpp"

#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace minnow::ui {
bool tidy(const PropInfo &row, Value &value) {
    const auto fix = [&](float number) { return std::clamp(number, row.low, row.high); };
    const auto finite = [](std::initializer_list<float> numbers) {
        return std::ranges::all_of(numbers, [](float number) { return std::isfinite(number); });
    };
    switch (value.kind()) {
    case Value::Kind::number:
        if (!finite({value.number()})) {
            return false;
        }
        value = Value::number(fix(value.number()));
        return true;
    case Value::Kind::percent:
        if (!finite({value.number()})) {
            return false;
        }
        value = Value::percent(fix(value.number()));
        return true;
    case Value::Kind::choice:
        return !choice_name(row.choices, value.index()).empty();
    case Value::Kind::edges: {
        const paint::Edges edges = value.edges();
        if (!finite({edges.top, edges.right, edges.bottom, edges.left})) {
            return false;
        }
        if (const paint::Edges fixed{fix(edges.top), fix(edges.right), fix(edges.bottom),
                                     fix(edges.left)};
            fixed != edges) {
            value = Value::edges(fixed);
        }
        return true;
    }
    case Value::Kind::corners: {
        const paint::Corners corners = value.corners();
        if (!finite(
                {corners.top_left, corners.top_right, corners.bottom_right, corners.bottom_left})) {
            return false;
        }
        if (const paint::Corners fixed{fix(corners.top_left), fix(corners.top_right),
                                       fix(corners.bottom_right), fix(corners.bottom_left)};
            fixed != corners) {
            value = Value::corners(fixed);
        }
        return true;
    }
    case Value::Kind::gradient:
        return finite({value.fill().angle}) &&
               std::ranges::all_of(value.fill().stops, [&](const paint::Stop &stop) {
                   return finite({stop.position});
               });
    case Value::Kind::shadows:
        return std::ranges::all_of(value.shadows(), [&](const paint::Shadow &shadow) {
            constexpr float most = farthest_shadow;
            return finite({shadow.x, shadow.y, shadow.blur, shadow.spread}) &&
                   std::abs(shadow.x) <= most && std::abs(shadow.y) <= most && shadow.blur >= 0 &&
                   shadow.blur <= most && std::abs(shadow.spread) <= most;
        });
    case Value::Kind::transitions:
        return std::ranges::all_of(value.transitions(), [&](const Transition &transition) {
            return finite({transition.duration, transition.delay, transition.easing.x1,
                           transition.easing.y1, transition.easing.x2, transition.easing.y2});
        });
    case Value::Kind::numbers:
        return std::ranges::all_of(value.numbers(),
                                   [](float number) { return std::isfinite(number); });
    case Value::Kind::inputs:
        return std::ranges::all_of(value.inputs(), [](const ShaderInput &input) {
            return input.name.back() == 0 && std::isfinite(input.number);
        });
    default:
        return true;
    }
}

namespace {

std::unique_ptr<Part> make_part(Type type) {
    switch (type) {
    case Type::scroll:
        return std::make_unique<ScrollPart>();
    case Type::list:
        return std::make_unique<ListPart>();
    case Type::icon:
    case Type::image:
        return std::make_unique<PicturePart>();
    case Type::entry:
        return std::make_unique<EditPart>();
    case Type::shader:
        return std::make_unique<ShaderPart>();
    default:
        return nullptr;
    }
}

// Properties where another one can be for the same side. Which of them counts may
// change although their values do not, see Node::nearness().
constexpr bool shares_sides(Prop prop) noexcept {
    return (prop >= Prop::margin && prop <= Prop::padding_left) ||
           (prop >= Prop::gap && prop <= Prop::column_gap);
}

constexpr unsigned every_state(unsigned states) noexcept {
    return states | 1U << running;
}

} // namespace

Node::Node(Context &context, Type type)
    : context_(context), part_(make_part(type)), slot_(context.take_slot(*this)), type_(type) {
    refresh_input();
    refresh_gpu();
}

Node::~Node() {
    if (tree_ != nullptr) {
        tree_->forget(*this);
    }
    children_.clear();
    leave_layout();
    if (slot_ != 0) {
        context_.free_slot(slot_);
    }
}

// Takes it out of the layout first: when a node is only freed, Yoga does not notice
// that there is less in the one around it.
void Node::leave_layout() noexcept {
    if (yoga_ == nullptr) {
        return;
    }
    if (const YGNodeRef around = YGNodeGetOwner(yoga_)) {
        YGNodeRemoveChild(around, yoga_);
    }
    YGNodeFree(yoga_);
    yoga_ = nullptr;
}

Handle Node::handle() const noexcept {
    return slot_ != 0 ? Handle{slot_, context_.slots_[slot_].generation} : Handle{};
}

// Fading out after it was removed.
bool Node::gone() const noexcept {
    return has(flag::leaving);
}

const Value *Node::effective(Prop prop, unsigned states) const noexcept {
    const Value *best = nullptr;
    for (const Value &value : values_) {
        if (value.prop_ == prop && (states >> value.state_ & 1U) != 0 &&
            (best == nullptr || value.state_ > best->state_)) {
            best = &value;
        }
    }
    return best;
}

// The defaults that are for this element. The root is the content of a window, and
// the rows of a list are only there to hold what is in them.
std::optional<Defaults::Group> Node::group() const noexcept {
    if (parent_ == nullptr) {
        return tree_->surface_ ? std::optional<Defaults::Group>(*tree_->surface_) : std::nullopt;
    }
    return parent_->type_ == Type::list ? std::nullopt : std::optional<Defaults::Group>(type_);
}

bool Node::has_values_for(State state) const noexcept {
    bool found = false;
    each_value([&](const Value &value) {
        found |=
            value.state_ == static_cast<std::uint8_t>(state) && info(value.prop_).accepts(type_);
    });
    return found;
}

const Value *Node::given(Prop prop, unsigned states) const noexcept {
    const Value *best = effective(prop, states);
    if (tree_ == nullptr || tree_->defaults_ == nullptr) {
        return best;
    }
    const auto own = group();
    if (!own) {
        return best;
    }
    states &= ~1U; // others count before the usual look of an element
    const auto consider = [&](Defaults::Group group) {
        const Value *value = tree_->defaults_->find(group, prop, states);
        if (value != nullptr && (best == nullptr || value->state_ > best->state_)) {
            best = value;
        }
    };
    consider(*own);
    if (parent_ != nullptr) {
        consider(Defaults::Group::all());
    }
    return best;
}

const Value *Node::special(Prop prop, unsigned states) const noexcept {
    if (const Value *value = given(prop, states)) {
        return value;
    }
    const auto own = tree_ != nullptr && tree_->defaults_ != nullptr ? group() : std::nullopt;
    return own ? tree_->defaults_->find(*own, prop, 1) : nullptr;
}

// Where the value of a property comes from: 3 for the element itself, whose states
// can also be in the defaults, 2 for its kind, 1 for all elements and 0 for Minnow.
int Node::nearness(Prop prop) const noexcept {
    if (given(prop, states_) != nullptr) {
        return 3;
    }
    const auto own = tree_ != nullptr && tree_->defaults_ != nullptr ? group() : std::nullopt;
    if (!own) {
        return 0;
    }
    if (tree_->defaults_->find(*own, prop, 1) != nullptr) {
        return 2;
    }
    return parent_ != nullptr && tree_->defaults_->find(Defaults::Group::all(), prop, 1) != nullptr
               ? 1
               : 0;
}

// Whether it uses what the elements around it say. The text in a tooltip also
// takes from the box how it is broken into lines.
bool Node::inherits(Prop prop) const noexcept {
    if (inherited(prop)) {
        return type_ != Type::icon || prop != Prop::size;
    }
    return type_ == Type::text && breaks_lines(prop) && tree_ != nullptr &&
           (tree_->surface_ == Surface::tooltip || tree_->surface_ == Surface::mistakes) &&
           parent_ == tree_->root_.get();
}

// Minnow's message and tooltips have a color that goes with their background. The
// defaults for texts and for everything know neither of them, so they do not count
// in there.
bool Node::has_fixed_look(Prop prop) const noexcept {
    return (prop == Prop::color || prop == Prop::background) &&
           (tree_->surface_ == Surface::tooltip || tree_->surface_ == Surface::mistakes);
}

// First what elements say themselves, from here to the root. Then the defaults,
// in the same order.
const Value *Node::configured(Prop prop, unsigned states) const noexcept {
    if (const Value *value = given(prop, states)) {
        return value;
    }
    const bool passes = inherits(prop);
    if (passes) {
        for (const Node *node = parent_; node != nullptr; node = node->parent_) {
            if (const Value *value = node->given(prop, every_state(node->states_))) {
                return value;
            }
        }
    }
    if (tree_ == nullptr || tree_->defaults_ == nullptr) {
        return nullptr;
    }
    const bool fixed = has_fixed_look(prop);
    for (const Node *node = this; node != nullptr; node = passes ? node->parent_ : nullptr) {
        if (const auto own = node->group(); own && !(fixed && *own == Type::text)) {
            if (const Value *value = tree_->defaults_->find(*own, prop, 1)) {
                return value;
            }
        }
    }
    return !fixed && (passes || (parent_ != nullptr && group()))
               ? tree_->defaults_->find(Defaults::Group::all(), prop, 1)
               : nullptr;
}

const Value &Node::resolved(Prop prop, unsigned states) const noexcept {
    if (const Value *value = configured(prop, states)) {
        return *value;
    }
    if (tree_ != nullptr && tree_->surface_ && (parent_ == nullptr || inherits(prop))) {
        if (const Value &value = initial_value(*tree_->surface_, prop)) {
            return value;
        }
    }
    return initial_value(type_, prop);
}

const Value &Node::get(Prop prop) const noexcept {
    return resolved(prop, every_state(states_));
}

const Value &Node::target(Prop prop) const noexcept {
    return resolved(prop, states_);
}

void Node::store(Prop prop, std::uint8_t state, Value value) {
    value.prop_ = prop;
    value.state_ = state;
    for (Value &old : values_) {
        if (old.prop_ == prop && old.state_ == state) {
            old = std::move(value);
            return;
        }
    }
    // Grow by two at a time: most elements have a handful of properties.
    if (values_.size() == values_.capacity()) {
        values_.reserve(values_.size() + 2);
    }
    values_.push_back(std::move(value));
}

bool Node::discard(Prop prop, std::uint8_t state) noexcept {
    for (std::size_t i = 0; i < values_.size(); ++i) {
        if (values_[i].prop_ == prop && values_[i].state_ == state) {
            values_.erase(values_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

bool Node::set(Prop prop, Value value, State state) {
    const PropInfo &row = info(prop);
    if (state == State::tooltip ? !for_tooltip(prop) : !row.accepts(type_)) {
        return false;
    }
    if (prop == Prop::visible && parent_ != nullptr && parent_->type_ == Type::list) {
        return false; // the list decides which rows there are
    }
    if (!value) {
        unset(prop, state);
        return true;
    }
    if (!row.accepts(value.kind()) || !tidy(row, value)) {
        return false;
    }
    if (state != State::normal &&
        (!allowed_in(prop, state) || (type_ == Type::entry && prop == Prop::text))) {
        return false;
    }
    if (type_ == Type::entry && prop == Prop::text) {
        if (value.kind() == Value::Kind::parts) {
            return false;
        }
        auto &edit = part<EditPart>();
        edit.buffer.set_limit(static_cast<std::size_t>(get(Prop::max_length).number()));
        if (edit.buffer.set(value.text()) && tree_ != nullptr) {
            tree_->edit_changed(*this, false);
        }
        return true;
    }
    const auto number = static_cast<std::uint8_t>(state);
    const Value *old = effective(prop, 1U << number);
    if (old != nullptr && *old == value) {
        return true;
    }
    const bool parts = prop == Prop::text && (value.kind() == Value::Kind::parts ||
                                              (old != nullptr && !old->parts().empty()));
    const bool counts = tree_ != nullptr && (states_ >> number & 1U) != 0;
    const Value before = counts ? get(prop) : Value();
    const Ring ring_before = counts ? ring() : Ring();
    store(prop, number, std::move(value));
    if (row.effect == Effect::input || state != State::normal || parts) {
        refresh_input();
    }
    follow(prop);
    if (counts) {
        changed(prop, before);
        refresh_ring(ring_before);
    }
    refresh_tooltip(state);
    return true;
}

void Node::unset(Prop prop, State state) {
    if (type_ == Type::entry && prop == Prop::text) {
        if (state == State::normal) {
            clear();
        }
        return;
    }
    const auto number = static_cast<std::uint8_t>(state);
    const bool counts = tree_ != nullptr && (states_ >> number & 1U) != 0;
    const Value before = counts ? get(prop) : Value();
    const Ring ring_before = counts ? ring() : Ring();
    if (!discard(prop, number)) {
        return;
    }
    refresh_input();
    follow(prop);
    if (counts) {
        changed(prop, before);
        refresh_ring(ring_before);
    }
    refresh_tooltip(state);
}

// Properties that also change something outside of the list of values.
void Node::follow(Prop prop) {
    if (prop == Prop::enabled) {
        refresh_enabled();
    } else if (prop == Prop::password) {
        part<EditPart>().buffer.set_secret(get(prop).boolean());
    } else if (prop == Prop::blur || prop == Prop::source || prop == Prop::code) {
        flags_ &= ~flag::failed; // another one may work
        // While it shows its fallback, nothing else may notice.
        if (type_ == Type::image && part<PicturePart>().window != nullptr) {
            part<PicturePart>().window.reset();
            if (tree_ != nullptr) {
                tree_->request_frame();
            }
        }
        refresh_gpu();
    }
}

// Whether it may ask for the GPU or for a window in one of its states.
void Node::refresh_gpu() {
    bool may = type_ == Type::shader;
    const auto consider = [&](const Value &value) {
        may |= (value.prop_ == Prop::blur && value.number() > 0) ||
               (value.prop_ == Prop::source && (is_live(value.text()) || is_still(value.text())));
    };
    if (tree_ != nullptr && tree_->defaults_ != nullptr && tree_->defaults_->blurs()) {
        each_value(consider);
    } else {
        std::ranges::for_each(values_, consider);
    }
    if (may == has(flag::special)) {
        return;
    }
    flags_ ^= flag::special;
    if (tree_ != nullptr) {
        may ? tree_->special_.push_back(this) : void(std::erase(tree_->special_, this));
    }
}

// The value that counts may be another one now. Before is what was visible.
void Node::changed(Prop prop, const Value &before) {
    if (tree_ == nullptr) {
        return;
    }
    const bool animated = tree_->animate(*this, prop, before, target(prop));
    if (shares_sides(prop) || (!animated && !(get(prop) == before))) {
        tree_->invalidate(*this, prop, before);
    }
}

void Node::set_state(State state, bool on) {
    const auto number = static_cast<std::uint8_t>(state);
    if (has_state(state) == on) {
        return;
    }
    // Only properties with a value for this state can change.
    struct Change {
        Prop prop;
        Value visible, target;
    };
    std::vector<Change> changes;
    each_value([&](const Value &value) {
        if (value.state_ == number && info(value.prop_).accepts(type_) &&
            !std::ranges::contains(changes, value.prop_, &Change::prop)) {
            changes.push_back({value.prop_, get(value.prop_), target(value.prop_)});
        }
    });
    const Ring ring_before = ring();
    states_ = static_cast<std::uint16_t>(on ? states_ | 1U << number : states_ & ~(1U << number));
    for (const Change &change : changes) {
        if (shares_sides(change.prop) || !(target(change.prop) == change.target)) {
            // The fallback itself must not be a reason to try again.
            if (state != State::fallback &&
                (change.prop == Prop::blur || change.prop == Prop::source ||
                 change.prop == Prop::code)) {
                flags_ &= ~flag::failed; // another one may work
            }
            changed(change.prop, change.visible);
        }
    }
    refresh_ring(ring_before);
}

Node::Ring Node::ring() const noexcept {
    const float width = tree_ != nullptr ? tree_->ring_width(*this) : 0;
    return width > 0 ? Ring{width, get(Prop::focus_offset).number()} : Ring{};
}

// Whether there is a ring also depends on which properties have a value, so it can
// come and go although no property looks different.
void Node::refresh_ring(const Ring &before) {
    if (const Ring now = ring(); !(now == before)) {
        tree_->damage_ring(*this, before.width, before.offset);
        tree_->damage_ring(*this, now.width, now.offset);
        tree_->request_frame();
    }
}

void Node::refresh_tooltip(State state) {
    if (state == State::tooltip && tree_ != nullptr) {
        tree_->tooltip_stale_ = true;
        tree_->request_frame();
    }
}

void Node::refresh_input() noexcept {
    bool reacts = type_ == Type::button || type_ == Type::slider || type_ == Type::switch_ ||
                  type_ == Type::entry || is_scroller(type_);
    each_value([&](const Value &value) {
        reacts |= (value.prop_ >= Prop::on_click && value.prop_ <= Prop::on_leave) ||
                  value.prop_ == Prop::cursor || value.prop_ == Prop::tooltip ||
                  (value.prop_ == Prop::text && std::ranges::any_of(value.parts(),
                                                                    [](const StyledPart &part) {
                                                                        return part.on_click != 0 ||
                                                                               part.cursor;
                                                                    })) ||
                  value.state_ == static_cast<std::uint8_t>(State::hover) ||
                  value.state_ == static_cast<std::uint8_t>(State::pressed);
    });
    flags_ = reacts ? flags_ | flag::interactive : flags_ & ~flag::interactive;
    if (tree_ != nullptr) {
        tree_->hover_stale_ = true;
    }
}

void Node::refresh_enabled() {
    const bool on = (parent_ == nullptr || parent_->enabled()) && get(Prop::enabled).boolean();
    if (!on) {
        set_state(State::hover, false);
        if (tree_ != nullptr) {
            tree_->end_presses(*this);
        }
    }
    set_state(State::disabled, !on);
    if (tree_ != nullptr) {
        tree_->hover_stale_ = true;
    }
    for (const NodePtr &child : children_) {
        child->refresh_enabled();
    }
}

void Node::enter_tree(Tree *tree) {
    tree_ = tree;
    flags_ |= flag::to_sync;
    if (has(flag::special)) {
        tree->special_.push_back(this);
    }
    if (tree->defaults_ != nullptr) {
        refresh_input();
        refresh_gpu();
    }
    for (const NodePtr &child : children_) {
        child->enter_tree(tree);
    }
}

std::size_t Node::child_count() const noexcept {
    return static_cast<std::size_t>(
        std::ranges::count_if(children_, [](const NodePtr &child) { return !child->gone(); }));
}

// Turns a position that skips elements which are fading out into one that
// counts all of them.
std::size_t Node::raw_index(std::size_t index) const noexcept {
    for (std::size_t i = 0; i < children_.size(); ++i) {
        if (!children_[i]->gone() && index-- == 0) {
            return i;
        }
    }
    return children_.size();
}

Node *Node::child(std::size_t index) const noexcept {
    const std::size_t raw = raw_index(index);
    return raw < children_.size() ? children_[raw].get() : nullptr;
}

// How many levels there are below. Never more than max_depth.
std::size_t Node::height() const noexcept {
    std::size_t height = 0;
    for (const NodePtr &child : children_) {
        height = std::max(height, child->height() + 1);
    }
    return height;
}

Node *Node::insert(NodePtr child, std::size_t index) {
    if (!holds_children(type_) || child == nullptr) {
        return nullptr;
    }
    std::size_t depth = child->height() + 1;
    for (const Node *node = parent_; node != nullptr; node = node->parent_) {
        ++depth;
    }
    if (depth >= max_depth) {
        return nullptr;
    }
    Node *node = child.get();
    children_.insert(children_.begin() + static_cast<std::ptrdiff_t>(raw_index(index)),
                     std::move(child));
    node->parent_ = this;
    node->refresh_enabled();
    if (tree_ != nullptr) {
        node->enter_tree(tree_);
        tree_->mark(*this, flag::children, flag::inside);
        tree_->autofocus_ = true;
        tree_->request_frame();
    }
    return node;
}

void Node::move_to(std::size_t index) {
    if (parent_ == nullptr || parent_->type_ == Type::list) {
        return;
    }
    auto &siblings = parent_->children_;
    const auto from =
        std::ranges::find_if(siblings, [&](const NodePtr &node) { return node.get() == this; }) -
        siblings.begin();
    NodePtr self = std::move(siblings[static_cast<std::size_t>(from)]);
    siblings.erase(siblings.begin() + from);
    const auto to = static_cast<std::ptrdiff_t>(parent_->raw_index(index));
    siblings.insert(siblings.begin() + to, std::move(self));
    if (to != from && tree_ != nullptr) {
        tree_->mark(*parent_, flag::children, flag::inside);
        // Which one is on top may be all that changes.
        tree_->damage_everything(*this);
        tree_->request_frame();
    }
}

void Node::erase(const Node &child) {
    const auto found =
        std::ranges::find_if(children_, [&](const NodePtr &node) { return node.get() == &child; });
    if (found == children_.end()) {
        return;
    }
    // Take it out first, so nothing finds it while it is being destroyed.
    const NodePtr gone = std::move(*found);
    children_.erase(found);
    if (tree_ != nullptr) {
        tree_->mark(*this, flag::children, flag::inside);
        tree_->request_frame();
    }
}

void Node::remove() {
    if (parent_ == nullptr || parent_->type_ == Type::list) {
        return;
    }
    if (tree_ != nullptr) {
        tree_->destroy(*this);
    } else {
        parent_->erase(*this);
    }
}

void Node::remove_children() {
    if (type_ == Type::list) {
        return;
    }
    for (std::size_t i = children_.size(); i-- != 0;) {
        if (i < children_.size() && !children_[i]->gone()) {
            children_[i]->remove();
        }
    }
}

paint::Rect Node::box() const noexcept {
    if (tree_ == nullptr || !has(flag::placed)) {
        return {};
    }
    const float scale = tree_->scale();
    const paint::Rect box = to_rect(box_);
    return {box.x / scale, box.y / scale, box.width / scale, box.height / scale};
}

bool Node::shown() const noexcept {
    if (tree_ == nullptr || !tree_->shown()) {
        return false;
    }
    for (const Node *node = this; node != nullptr; node = node->parent_) {
        if (node->gone() || !node->get(Prop::visible).boolean()) {
            return false;
        }
    }
    return true;
}

void Node::style_tooltip(Node &box) const {
    box.values_.clear();
    each_value([&](const Value &value) {
        if (value.state_ == static_cast<std::uint8_t>(State::tooltip)) {
            box.store(value.prop_, 0, value);
        }
    });
}

bool Node::focus() {
    return tree_ == nullptr || tree_->set_focus(this, !tree_->uses_pointer_);
}

std::string_view Node::text() const noexcept {
    return type_ == Type::entry ? part<EditPart>().buffer.text() : get(Prop::text).text();
}

std::span<const char> Node::secret() const noexcept {
    if (type_ != Type::entry) {
        return {};
    }
    const Secret *secret = part<EditPart>().buffer.secret();
    return secret != nullptr ? secret->bytes() : std::span<const char>();
}

void Node::select_all() {
    if (type_ == Type::entry) {
        auto &buffer = part<EditPart>().buffer;
        buffer.select(0, buffer.size());
        if (tree_ != nullptr) {
            tree_->edit_changed(*this, false);
        }
    }
}

void Node::clear() {
    if (type_ == Type::entry && part<EditPart>().buffer.set("") && tree_ != nullptr) {
        tree_->edit_changed(*this, false);
    }
}

} // namespace minnow::ui
