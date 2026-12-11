#pragma once

#include <clean-core/container/variant.hh> // cc::variant (input_event's payload)
#include <clean-core/string/string.hh>
#include <shaped-rendering/fwd.hh>
#include <typed-geometry/linalg/pos.hh> // tg::pos2f
#include <typed-geometry/linalg/vec.hh> // tg::vec2f

/// A key by physical position on the keyboard, independent of layout.
/// W is the key above A on QWERTY and above Q on AZERTY, so WASD stays WASD everywhere.
/// For "which character did this produce", read key_event::character or take a text_event instead.
///
/// Names describe the US-QWERTY legend, which is only a naming convention — the value is the position.
/// Our own vocabulary of positions, not a platform scancode number: the underlying values mean nothing outside sr.
/// It deliberately stops at F12 and skips the media, `AC_*` and `INTERNATIONAL*` keys; they read as `scancode::unknown`.
enum class sr::scancode : sr::u16
{
    unknown = 0,

    // letters, by US-QWERTY legend
    a,
    b,
    c,
    d,
    e,
    f,
    g,
    h,
    i,
    j,
    k,
    l,
    m,
    n,
    o,
    p,
    q,
    r,
    s,
    t,
    u,
    v,
    w,
    x,
    y,
    z,

    // the number row
    num_0,
    num_1,
    num_2,
    num_3,
    num_4,
    num_5,
    num_6,
    num_7,
    num_8,
    num_9,

    // whitespace and editing
    enter,
    escape,
    backspace,
    tab,
    space,
    insert,
    del,
    home,
    end,
    page_up,
    page_down,

    // arrows
    left,
    right,
    up,
    down,

    // punctuation, by US-QWERTY legend
    minus,
    equals,
    left_bracket,
    right_bracket,
    backslash,
    semicolon,
    apostrophe,
    grave,
    comma,
    period,
    slash,

    // modifiers — the left and right instances are distinct positions
    left_shift,
    right_shift,
    left_ctrl,
    right_ctrl,
    left_alt,
    right_alt,
    left_super,
    right_super,

    // locks and system
    caps_lock,
    num_lock,
    scroll_lock,
    print_screen,
    pause,
    menu,

    // function row
    f1,
    f2,
    f3,
    f4,
    f5,
    f6,
    f7,
    f8,
    f9,
    f10,
    f11,
    f12,

    // keypad
    kp_0,
    kp_1,
    kp_2,
    kp_3,
    kp_4,
    kp_5,
    kp_6,
    kp_7,
    kp_8,
    kp_9,
    kp_divide,
    kp_multiply,
    kp_minus,
    kp_plus,
    kp_enter,
    kp_period,
};

enum class sr::mouse_button : sr::u8
{
    left,
    middle,
    right,
    x1, ///< the first extra button, usually "back"
    x2, ///< the second extra button, usually "forward"
};

/// A gamepad button by position, so `south` is A on an Xbox pad and cross on a PlayStation one.
/// The extra paddles and touchpads some pads have are not modelled and produce no event.
enum class sr::gamepad_button : sr::u8
{
    south,
    east,
    west,
    north,
    back,
    guide,
    start,
    left_stick,
    right_stick,
    left_shoulder,
    right_shoulder,
    dpad_up,
    dpad_down,
    dpad_left,
    dpad_right,
};

/// A gamepad axis.
/// Sticks read -1 to 1 with up and right positive, and triggers 0 to 1.
enum class sr::gamepad_axis : sr::u8
{
    left_x,
    left_y,
    right_x,
    right_y,
    left_trigger,
    right_trigger,
};

/// The make of a gamepad as far as the platform can tell, which is what a prompt draws it as.
/// `standard` is a pad of the common layout whose make is not known, and `unknown` one the platform cannot place at all.
enum class sr::gamepad_kind : sr::u8
{
    unknown,
    standard,
    xbox_360,
    xbox_one,
    playstation_3,
    playstation_4,
    playstation_5,
    switch_pro,
    switch_joycon_left,
    switch_joycon_right,
    switch_joycon_pair,
    gamecube,
};

/// The legends of a pad's four face buttons, named south, east, west, north.
/// The platform decides it per pad, and not by kind alone: a Switch pad can be set to Xbox legends.
enum class sr::gamepad_face : sr::u8
{
    abxy,   ///< Xbox, and the default
    axby,   ///< GameCube
    bayx,   ///< Nintendo Switch
    shapes, ///< PlayStation: cross, circle, square, triangle
};

/// The legend printed on a gamepad button; `none` for a button that is not a face button.
enum class sr::gamepad_button_label : sr::u8
{
    none,
    a,
    b,
    x,
    y,
    cross,
    circle,
    square,
    triangle,
};

/// Modifier keys held when an event was produced, as a bit set.
/// Each covers both instances — shift is set for either shift key.
enum class sr::key_modifiers : sr::u8
{
    none = 0,
    shift = 1 << 0,
    ctrl = 1 << 1,
    alt = 1 << 2,
    super = 1 << 3, ///< Windows key / Command
};

namespace sr
{

/// The bit `gamepad_state::held_buttons` sets for `b`.
[[nodiscard]] constexpr u32 gamepad_button_bit(gamepad_button b)
{
    return 1u << u8(b);
}

/// The legend `b` carries on a pad with face `face`.
[[nodiscard]] constexpr gamepad_button_label label_of(gamepad_face face, gamepad_button button)
{
    using l = gamepad_button_label;
    // south, east, west, north, per face
    constexpr l labels[4][4] = {{l::a, l::b, l::x, l::y},
                                {l::a, l::x, l::b, l::y},
                                {l::b, l::a, l::y, l::x},
                                {l::cross, l::circle, l::square, l::triangle}};
    return u8(button) <= u8(gamepad_button::north) ? labels[u8(face)][u8(button)] : l::none;
}

/// The bit `mouse_move_event::held_buttons` sets for `b`.
[[nodiscard]] constexpr u8 mouse_button_bit(mouse_button b)
{
    return u8(1u << u8(b));
}

[[nodiscard]] constexpr key_modifiers operator|(key_modifiers a, key_modifiers b)
{
    return key_modifiers(u8(a) | u8(b));
}
[[nodiscard]] constexpr key_modifiers operator&(key_modifiers a, key_modifiers b)
{
    return key_modifiers(u8(a) & u8(b));
}
constexpr key_modifiers& operator|=(key_modifiers& a, key_modifiers b)
{
    return a = a | b;
}

/// Whether every modifier in `query` is held.
[[nodiscard]] constexpr bool has_all(key_modifiers held, key_modifiers query)
{
    return (held & query) == query;
}

/// The modifier the key at `code` is, either side's; none for every other key.
[[nodiscard]] constexpr key_modifiers modifier_of(scancode code)
{
    switch (code)
    {
    case scancode::left_shift:
    case scancode::right_shift:
        return key_modifiers::shift;
    case scancode::left_ctrl:
    case scancode::right_ctrl:
        return key_modifiers::ctrl;
    case scancode::left_alt:
    case scancode::right_alt:
        return key_modifiers::alt;
    case scancode::left_super:
    case scancode::right_super:
        return key_modifiers::super;
    default:
        return key_modifiers::none;
    }
}

} // namespace sr

/// A key going down or coming up.
/// Auto-repeat produces further is_down events with is_repeat set; there is no repeat for release.
struct sr::key_event
{
    /// Physical position (see sr::scancode).
    /// What to test for movement and anything spatial.
    sr::scancode scancode = scancode::unknown;

    /// The character this key produces under the current layout, or 0 when it produces none.
    /// What to test for a shortcut a user would describe by letter, like ctrl+Z, which follows the layout.
    /// Not text input — a held key repeats here but composes properly only through text_event.
    ///
    /// Non-zero is not the same as printable: enter, tab, escape and backspace report the C0 control they
    /// stand for (U+000D, U+0009, U+001B, U+0008). Match those on scancode instead.
    char32_t character = 0;

    key_modifiers modifiers = key_modifiers::none;

    bool is_down = false;
    bool is_repeat = false;
};

/// Committed text, UTF-8.
/// Only delivered between window::start_text_input and stop_text_input.
///
/// One event is not one key: an IME commits a whole composed phrase at once, a dead key commits nothing until
/// the following keystroke, and a paste arrives as one event.
/// Append it to your buffer — never reconstruct text from key_events.
struct sr::text_event
{
    cc::string text;
};

/// Cursor motion.
/// In relative mouse mode cursor_pos stops being meaningful and only delta is — see
/// window::set_relative_mouse_mode.
struct sr::mouse_move_event
{
    /// Cursor position in pixels, relative to the window's client area.
    /// The pixels of window::width()/height(), so on a Retina display it is twice the logical position — divide by window::pixel_density for that.
    tg::pos2f cursor_pos;

    /// Motion since the previous event, in pixels.
    /// Scaled by pixel_density like cursor_pos, so the same hand motion reports twice the delta on a Retina display.
    /// It stays correct when the cursor is captured or hits the screen edge, which is why a camera is driven by it —
    /// through logical_delta, so a drag turns it as far on every display.
    tg::vec2f delta;

    /// The window's pixels per logical unit when this event was read, which cursor_pos and delta were scaled by.
    /// The event's own rather than the window's current one: motion queued before a move to another display keeps it.
    float pixel_density = 1.0f;

    /// The buttons held during this motion, one `mouse_button_bit` each.
    /// A drag should end on it as well as on the button's release: a release outside an uncaptured window never arrives.
    u8 held_buttons = 0;

    [[nodiscard]] bool is_held(mouse_button b) const { return (held_buttons & mouse_button_bit(b)) != 0; }

    /// delta in logical units: the same hand motion gives the same value at every pixel density.
    [[nodiscard]] tg::vec2f logical_delta() const { return delta / pixel_density; }
};

struct sr::mouse_button_event
{
    sr::mouse_button button = mouse_button::left;

    /// Modifiers as of this event's position in the stream.
    /// The platform does not stamp them onto a mouse event, so they are carried forward from the last key event,
    /// which does carry them — a shift pressed earlier in this same frame is therefore already accounted for.
    /// Re-synced when a window takes focus, since modifiers can change while another application has it.
    key_modifiers modifiers = key_modifiers::none;

    bool is_down = false;

    /// How many presses in quick succession this one completes: 1 for a single click, 2 for a double-click, and so on.
    /// The platform decides what counts as quick and close enough, so a double-click honors the user's system setting.
    /// A release carries the count of the press it ends.
    int clicks = 1;

    /// Cursor position when the button changed, in pixels relative to the window's client area.
    tg::pos2f cursor_pos;
};

/// A scroll, already corrected for the platform's scroll direction.
struct sr::mouse_wheel_event
{
    /// Scroll amount in ticks; positive is right and away from the user.
    /// Fractional on trackpads and high-resolution wheels, so do not assume whole steps.
    tg::vec2f delta;

    /// Cursor position when the scroll happened, in pixels relative to the window's client area.
    /// Where the pointer was, not any position of the wheel itself.
    tg::pos2f cursor_pos;
};

/// A file dropped onto a window, one event per file: dropping three files yields three.
struct sr::file_drop_event
{
    /// The dropped file's path, as the platform spells it.
    cc::string path;

    /// Where it was dropped, in pixels relative to the window's client area.
    tg::pos2f cursor_pos;
};

/// A gamepad appearing or going away, which every pad already plugged in also reports on the first poll.
/// `window_system::gamepads()` holds it from this event on.
struct sr::gamepad_connection_event
{
    /// Which pad, stable while it stays connected and never reused within a run.
    u32 gamepad = 0;
    cc::string name;
    sr::gamepad_kind kind = gamepad_kind::unknown;
    sr::gamepad_face face = gamepad_face::abxy;
    bool is_connected = false;
};

/// A gamepad button going down or coming up.
/// Gamepads have no focus of their own: nothing arrives while no window of this application has it.
struct sr::gamepad_button_event
{
    u32 gamepad = 0;
    sr::gamepad_button button = gamepad_button::south;
    bool is_down = false;
};

/// A gamepad axis moving, with no dead zone applied: a stick at rest may report small values forever.
/// A game loop usually reads `window_system::gamepads()` instead, since a held stick sends no event.
struct sr::gamepad_axis_event
{
    u32 gamepad = 0;
    sr::gamepad_axis axis = gamepad_axis::left_x;
    float value = 0.0f;
};

/// One connected gamepad as of the last poll_events, from the same events input_event carries.
struct sr::gamepad_state
{
    u32 gamepad = 0;
    cc::string name;
    sr::gamepad_kind kind = gamepad_kind::unknown;
    sr::gamepad_face face = gamepad_face::abxy;
    /// The buttons held, one `gamepad_button_bit` each.
    u32 held_buttons = 0;
    /// Up and right positive, -1 to 1, with no dead zone applied.
    tg::vec2f left_stick;
    tg::vec2f right_stick;
    /// 0 to 1.
    float left_trigger = 0.0f;
    float right_trigger = 0.0f;

    [[nodiscard]] bool is_held(gamepad_button b) const { return (held_buttons & gamepad_button_bit(b)) != 0; }
};

/// One thing the user did.
///
/// Obtained from window_system::events(), oldest first, across every window in the order the OS reported them.
/// Both the span and any text inside it live until the next poll_events.
///
///     for (auto const& e : wsys->events())
///         e.payload.visit(
///             [&](sr::key_event const& k)
///             {
///                 if (k.is_down && k.scancode == sr::scancode::escape)
///                     e.window->request_close();
///             },
///             [](auto const&) {});
struct sr::input_event
{
    /// The window the event went to, or null when none had focus, as for every gamepad event, which belongs to no window.
    /// Never dangles within one frame: a window destroyed mid-frame drops its events from this span.
    sr::window* window = nullptr;

    /// The pixel density the event's positions and deltas were converted at: the window's as of the event's place in the stream, 1 for an event naming no window.
    /// Divide by it, not by window::pixel_density, to get logical units — the window's own changes mid-poll when it moves to another display.
    float pixel_density = 1.0f;

    /// When the OS reported it, on clean-core's steady clock (cc::current_time_steady_secs), so it compares with the caller's own readings:
    /// how long an input waited before a frame took it, and how long until the frame answering it was shown.
    /// 0 for an event the backend could not time.
    double time_secs = 0.0;

    /// What happened, as one of the nine event payloads.
    ///
    /// Visiting it is the way to consume an event: each handler receives its payload named and typed, with no probe first.
    /// Handlers are combined into one overload set, so a trailing `[](auto const&) {}` absorbs the kinds a handler does not care about
    /// — spell all nine instead, and a tenth event kind becomes a compile error here rather than silence.
    /// The `is_*` / `as_*` accessors below are for what a visit cannot express: a predicate, or a loop body that must `continue`.
    cc::variant<key_event,
                text_event,
                mouse_move_event,
                mouse_button_event,
                mouse_wheel_event,
                file_drop_event,
                gamepad_connection_event,
                gamepad_button_event,
                gamepad_axis_event>
        payload;

    /// Which kind the payload holds.
    /// For a predicate — code that then wants the payload is usually a visit instead.
    [[nodiscard]] bool is_key() const { return payload.is<key_event>(); }
    [[nodiscard]] bool is_text() const { return payload.is<text_event>(); }
    [[nodiscard]] bool is_mouse_move() const { return payload.is<mouse_move_event>(); }
    [[nodiscard]] bool is_mouse_button() const { return payload.is<mouse_button_event>(); }
    [[nodiscard]] bool is_mouse_wheel() const { return payload.is<mouse_wheel_event>(); }
    [[nodiscard]] bool is_file_drop() const { return payload.is<file_drop_event>(); }
    [[nodiscard]] bool is_gamepad_connection() const { return payload.is<gamepad_connection_event>(); }
    [[nodiscard]] bool is_gamepad_button() const { return payload.is<gamepad_button_event>(); }
    [[nodiscard]] bool is_gamepad_axis() const { return payload.is<gamepad_axis_event>(); }

    /// The payload as one specific kind, which the event must hold.
    /// Ask the matching is_* first unless the kind is already known.
    [[nodiscard]] key_event const& as_key() const { return payload.as<key_event>(); }
    [[nodiscard]] text_event const& as_text() const { return payload.as<text_event>(); }
    [[nodiscard]] mouse_move_event const& as_mouse_move() const { return payload.as<mouse_move_event>(); }
    [[nodiscard]] mouse_button_event const& as_mouse_button() const { return payload.as<mouse_button_event>(); }
    [[nodiscard]] mouse_wheel_event const& as_mouse_wheel() const { return payload.as<mouse_wheel_event>(); }
    [[nodiscard]] file_drop_event const& as_file_drop() const { return payload.as<file_drop_event>(); }
    [[nodiscard]] gamepad_connection_event const& as_gamepad_connection() const
    {
        return payload.as<gamepad_connection_event>();
    }
    [[nodiscard]] gamepad_button_event const& as_gamepad_button() const { return payload.as<gamepad_button_event>(); }
    [[nodiscard]] gamepad_axis_event const& as_gamepad_axis() const { return payload.as<gamepad_axis_event>(); }
};
