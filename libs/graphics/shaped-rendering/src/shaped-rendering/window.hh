#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/memory/unique_ptr.hh>
#include <clean-core/platform/environment.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics/present/native_window.hh>
#include <shaped-rendering/fwd.hh>
#include <shaped-rendering/input.hh>
#include <typed-geometry/linalg/pos.hh>
#include <typed-geometry/linalg/vec.hh>

namespace sr
{
struct display_info;
} // namespace sr

/// The shape the mouse pointer is drawn as.
///
/// One cursor is showing at a time for the whole process, so this is set on the window_system rather than on a window — see window_system::set_cursor.
///
/// Every shape here is one the platform provides.
/// A shape the platform lacks falls back to the closest one it has, which is the platform's business, not ours; nothing here fails.
enum class sr::cursor_shape : sr::u8
{
    arrow,       ///< the default pointer
    text,        ///< an I-beam, over editable text
    wait,        ///< busy and not interactive — an hourglass or spinner
    progress,    ///< busy but still interactive — usually the arrow with a spinner
    crosshair,   ///< precise selection
    pointer,     ///< a pointing hand, over something that acts like a link
    move,        ///< four-way arrow, for dragging a whole object
    not_allowed, ///< the action is refused here — usually a slashed circle
    resize_ns,   ///< over a horizontal edge
    resize_ew,   ///< over a vertical edge
    resize_nesw, ///< over the bottom-left or top-right corner
    resize_nwse, ///< over the bottom-right or top-left corner
};

/// Whether a window sits on the desktop or covers a whole display.
enum class sr::window_mode : sr::u8
{
    /// An ordinary window, at the size and place it had before it went fullscreen.
    windowed,
    /// A frameless window covering the display it is on, which leaves the display's mode alone, so switching away from it is instant.
    borderless_fullscreen,
    /// The display handed to this window alone, at the display's desktop resolution.
    /// The platform minimizes it when it loses the focus.
    exclusive_fullscreen,
};

/// How a window is created.
/// Defaults describe a resizable, visible 1280x720 window.
struct sr::window_description
{
    /// Caption shown in the title bar and the task switcher.
    /// Copied at creation; set_title changes it later.
    cc::string title = "shaped window";

    /// Client-area size in logical units (points on macOS); both must be > 0.
    /// The window is created high-density, so on a 2x display its back buffer comes out twice this in each axis — window::width()/height() report that pixel size.
    /// This is the client area, not the outer frame size.
    int width = 1280;
    int height = 720;

    /// Whether the user can resize the window.
    /// A resizable window changes size under you — read width()/height() every frame rather than caching them.
    bool is_resizable = true;

    /// Whether the window is mapped on creation.
    /// Create hidden to finish GPU setup before the first frame is visible, then call show().
    bool is_visible = true;

    /// Whether the window has a title bar and a frame.
    /// A UI library that draws its own chrome — imgui's multi-viewport windows, a tooltip, a popup — wants this off, and then owns dragging and resizing itself.
    bool has_decoration = true;

    /// Whether the window stays above ordinary windows.
    /// For a popup or a tooltip that must not be buried by the window it belongs to.
    bool is_always_on_top = false;

    /// Whether the window appears in the task bar and the task switcher.
    /// Off for a window that is part of another window's UI rather than a place the user switches to.
    bool has_taskbar_icon = true;

    /// Whether the window may take the keyboard focus when it is shown.
    /// Off for a tooltip or a menu, which must appear without stealing focus from what the user is typing in.
    bool is_focusable = true;
};

/// A single OS window.
///
/// Two units are in play, and every member names which one it takes.
/// **Pixels** are what a swapchain is sized in: width()/height() and every input_event position.
/// **Logical units** are what the window manager places and sizes windows in: window_description's size, logical_size, set_size, and the desktop coordinates of position and display_info.
/// pixel_density converts between them, and is 1 wherever the platform does no high-density scaling (Windows, X11, a headless system).
/// Input is pixels rather than the logical units SDL reports, because a renderer compares a cursor against rendered pixels, and a conversion owed at every hit test is the one that gets forgotten.
///
/// Created from a window_system, which must outlive it.
/// Destroying the window closes it immediately.
/// Every method must run on the thread that created that system — see window_system.
///
/// A window does not pump its own events.
/// window_system::poll_events refreshes every live window at once, so size, minimized state and the close request all read as of the last poll.
///
///     auto const win = wsys->create_window({.title = "viewer", .width = 1600, .height = 900});
///     auto const sc = ctx->create_swapchain({.window = win->native_window()});
class sr::window
{
public:
    ~window();

    window(window const&) = delete;
    window(window&&) = delete;
    window& operator=(window const&) = delete;
    window& operator=(window&&) = delete;

    /// The OS window, tagged with the windowing system it belongs to — feeds sg::swapchain_description::window.
    /// Win32, X11 (xlib and xcb name the same window) or wayland, whichever SDL is driving this session.
    /// Invalid under a headless window_system, and for a windowing system sr has no mapping for — nothing can present against those.
    [[nodiscard]] sg::native_window native_window() const;

    /// Client-area size in pixels, as of the last poll_events — the size a swapchain on this window has.
    /// Both are 0 while minimized — skip the frame rather than sizing a swapchain against that.
    [[nodiscard]] int width() const { return _width; }
    [[nodiscard]] int height() const { return _height; }

    /// Client-area size in logical units, as of the last poll_events or the last set_size — the unit window_description and set_size take.
    /// (0, 0) while minimized, like width()/height().
    [[nodiscard]] tg::vec2i logical_size() const { return _logical_size; }

    /// Pixels per logical unit, as of the last poll_events: 2 on a Retina display, 1 wherever the platform does no high-density scaling.
    /// It changes when the window moves to a display of another density, together with width()/height().
    /// Not necessarily whole — a fractionally scaled wayland output has 1.5.
    [[nodiscard]] float pixel_density() const { return _pixel_density; }

    /// Pixels per logical UI unit: pixel_density times the content scale of the display the window is on (see display_info::content_scale).
    /// What a UI multiplies its sizes by to come out at the size the user chose — 2 on a Retina Mac, 1.5 on Windows at 150%.
    [[nodiscard]] float display_scale() const { return _display_scale; }

    /// Top-left of the client area in desktop coordinates, as of the last poll_events or the last set_position.
    /// Desktop coordinates are logical units, the same space display_info reports in.
    /// Multi-monitor desktops put origins wherever they like, so a coordinate may be negative.
    [[nodiscard]] tg::pos2i position() const { return _position; }

    /// Moves the window so its client area starts at `position`, in desktop coordinates.
    /// Takes effect immediately, and position() reads back the new value without waiting for a poll.
    /// The window manager may refuse or adjust the move — the next poll_events reports where it actually landed.
    void set_position(tg::pos2i position);

    /// Resizes the client area to `size` logical units; both components must be > 0.
    /// Like set_position, this is write-through: logical_size() reads back the request at once, and width()/height() the request at the current pixel_density.
    /// The next poll_events reports what the window manager granted.
    void set_size(tg::vec2i size);

    /// Puts the window in `mode`, on the display it is on.
    /// Write-through like set_size: mode() reads back the request at once, and the next poll_events reports the size the platform granted.
    /// A headless window only records the mode, since the dummy video driver has no display to cover.
    /// A platform refusing the switch is logged, and leaves mode() at what it was.
    void set_mode(window_mode mode);

    /// The mode last set, windowed until then.
    [[nodiscard]] window_mode mode() const { return _mode; }

    /// Whether the window is minimized and so has no drawable area.
    [[nodiscard]] bool is_minimized() const { return _is_minimized; }

    /// Whether this window has the keyboard focus, as of the last poll_events.
    /// At most one window in the process has it, and none does while another application is in front.
    [[nodiscard]] bool is_focused() const { return _is_focused; }

    /// Asks the window manager to raise this window and give it the keyboard focus.
    /// A request, not a guarantee — a window manager may refuse to steal focus, so read is_focused after the next poll_events rather than assuming it took.
    void focus();

    /// Asks the window manager to put this window behind every other one, without touching the focus.
    /// The opposite half of `focus`, for a run that should be watchable without being in the way.
    ///
    /// Best-effort and unverifiable: there is no portable way to read the z-order back, and a window manager may decline.
    /// Windows-only today, and a no-op elsewhere.
    /// A background window_system applies this on every poll_events until the window is focused, because creating a
    /// swapchain raises the window again — see window_system_description::background.
    void send_to_back();

    [[nodiscard]] cc::string_view title() const { return _title; }

    /// Whether anything has asked this window to close — the title bar's X, Alt+F4, a system quit, request_close.
    /// Latched: it stays true until clear_close_request, so a frame loop cannot miss it between polls.
    /// Closing is the caller's decision.
    /// The window stays alive and usable until it is destroyed.
    [[nodiscard]] bool is_close_requested() const { return _is_close_requested; }

    void set_title(cc::string_view title);

    void show();
    void hide();

    /// Raise the close request from code, exactly as the title bar's X would.
    /// Keeps an app-driven quit and a user-driven one on one code path.
    void request_close() { _is_close_requested = true; }

    /// Drop the close request and keep the window open, e.g. once a "discard unsaved changes?" prompt is declined.
    void clear_close_request() { _is_close_requested = false; }

    /// Capture the cursor: it is hidden, confined to this window, and stops having a position.
    /// mouse_move_event::dx/dy keep reporting motion and become unbounded, which is what an FPS-style camera wants;
    /// x/y stop being meaningful.
    /// Release it before showing any UI the user has to click.
    void set_relative_mouse_mode(bool enabled);

    [[nodiscard]] bool is_relative_mouse_mode() const { return _is_relative_mouse_mode; }

    /// Move the cursor to `pixel`, in the pixels mouse_move_event::cursor_pos reports, from the client area's top left.
    /// Leaving relative mouse mode puts the cursor back wherever the platform last kept it, so a UI shown on release warps it after.
    /// The move arrives as a mouse_move_event, as a hand's would.
    void warp_mouse(tg::pos2f pixel);

    /// Begin delivering text_events for this window, and let the platform's IME and on-screen keyboard engage.
    /// Off until asked for, because while it is on the OS may swallow keystrokes to compose a character.
    /// Turn it on around a focused text field, not for the whole app.
    void start_text_input();
    void stop_text_input();

    [[nodiscard]] bool is_text_input_active() const { return _is_text_input_active; }

    /// The system this window came from, and which must outlive it.
    /// Saves threading a window_system& alongside a window& through code that already has one.
    [[nodiscard]] window_system& system() const;

private:
    /// Windows come from window_system::try_create_window, which fills in everything below.
    /// Private only keeps one off the stack — cc::make_unique still reaches it through the friend below.
    /// So that origin is a convention, not something the type enforces.
    /// A window built any other way has no system and null-derefs on first use.
    window() = default;

    friend class window_system;
    friend struct cc::node_allocation<window>; // cc::make_unique constructs through it

    /// Re-reads logical_size, pixel_density and display_scale from the backend, keeping width()/height() as they are.
    void refresh_scale();

    window_system* _system = nullptr;

    /// The backend's window object, opaque here because its type is not part of this API.
    void* _native_window = nullptr;

    /// The CAMetalLayer-backed view on cocoa, and null on every other platform.
    ///
    /// Created with the window rather than on demand, because `native_window()` is const and a layer has to outlive
    /// every swapchain built on it.
    /// Opaque for `_native_window`'s reason.
    void* _metal_view = nullptr;

    cc::string _title;
    int _width = 0;
    int _height = 0;
    tg::vec2i _logical_size = tg::vec2i(0, 0);
    float _pixel_density = 1.0f;
    float _display_scale = 1.0f;
    tg::pos2i _position = tg::pos2i(0, 0);
    window_mode _mode = window_mode::windowed;
    bool _is_minimized = false;
    bool _is_focused = false;
    bool _is_close_requested = false;
    bool _is_relative_mouse_mode = false;
    bool _is_text_input_active = false;
};

/// One monitor attached to the desktop, as of the last poll_events.
///
/// All coordinates are in the same desktop space as window::position — logical units, not pixels — so a window is on the display whose bounds contain it.
/// A multi-monitor desktop puts origins wherever the user arranged them, which is why a coordinate here may be negative.
struct sr::display_info
{
    /// The display's full rectangle.
    tg::pos2i position;
    tg::vec2i size;

    /// The part not covered by task bars, docks and other permanent desktop furniture.
    /// This is where a window should open; `size` is what a fullscreen window covers.
    tg::pos2i work_position;
    tg::vec2i work_size;

    /// Pixels per logical unit on this display — 2 on a Retina display, 1 wherever the platform does no high-density scaling.
    /// A window on this display reports the same value as window::pixel_density.
    float pixel_density = 1.0f;

    /// The UI scale the user chose for this display, on top of pixel_density — 1.5 on Windows at 150%.
    /// 1 on macOS, where the density alone does the scaling.
    /// This is what ImGuiPlatformMonitor::DpiScale means; window::display_scale is the product of the two.
    float content_scale = 1.0f;
};

/// How a window_system is created.
/// The environment variable that asks a run not to steal focus (see window_system_description::background).
///
/// An escape hatch rather than an API: a tool that launches a program it did not write — `dev.py example` is the one that made this necessary — has no other way to say
/// "show your window, but do not take over my screen".
/// Named here so the convention has one home, and can be replaced by a real API without hunting for getenv calls.
namespace sr
{
inline constexpr cc::string_view background_request_env_var = "SC_REQUEST_BACKGROUND";
} // namespace sr

struct sr::window_system_description
{
    /// Run without a display: windows are created and tracked as usual but never appear.
    /// Their native handles stay null, so nothing can present.
    /// This is what lets a window test run unattended.
    bool headless = false;

    /// Show windows without activating them, and keep them at the bottom of the z-order until one is focused.
    /// Everything else is unchanged — a background window is fully usable the moment it IS clicked.
    ///
    /// Defaults to whatever `SC_REQUEST_BACKGROUND` says, so a launcher can ask for it without the program opting in.
    /// Set it explicitly to override the environment in either direction.
    bool background = cc::is_environment_flag_set(sr::background_request_env_var);
};

/// The window subsystem: owns the platform-level init and shutdown and the event pump, and creates windows.
///
/// Main-thread bound.
/// Create it, create windows from it, poll it and destroy it all on one thread.
/// On macOS that thread must be the process main thread.
/// Violations assert.
///
/// At most one may be alive per process — the OS event queue is process-global, so two would steal each other's events.
///
/// It must outlive every window created from it.
/// Windows are owned by the caller and may be created and destroyed freely between polls.
/// The system holds only non-owning references, enough to route events.
///
///     auto const wsys = sr::window_system::create();
///     auto const win = wsys->create_window({.title = "viewer"});
///     while (!win->is_close_requested())
///     {
///         wsys->poll_events();
///         // ... render and present ...
///     }
class sr::window_system
{
public:
    /// Brings the window subsystem up, or fails with the reason.
    /// Fails when no display is available and headless was not requested.
    ///
    /// Also fails when shaped-rendering was built without a window backend, which is the only thing SR_HAS_WINDOW changes —
    /// the API is always here, so code compiles either way and finds out now.
    /// Check this result rather than the macro unless you need the answer at compile time.
    [[nodiscard]] static cc::result<cc::unique_ptr<window_system>> try_create(window_system_description const& desc = {});

    /// Throwing counterpart of try_create.
    [[nodiscard]] static cc::unique_ptr<window_system> create(window_system_description const& desc = {});

    /// Shuts the subsystem down.
    /// Every window created from it must already be destroyed.
    ~window_system();

    window_system(window_system const&) = delete;
    window_system(window_system&&) = delete;
    window_system& operator=(window_system const&) = delete;
    window_system& operator=(window_system&&) = delete;

    /// Opens a window, or fails with the platform's reason.
    /// The returned window is owned by the caller and must not outlive this system.
    [[nodiscard]] cc::result<cc::unique_ptr<window>> try_create_window(window_description const& desc = {});

    /// Throwing counterpart of try_create_window.
    [[nodiscard]] cc::unique_ptr<window> create_window(window_description const& desc = {});

    /// Whether this system shows its windows without activating them (see window_system_description::background).
    [[nodiscard]] bool is_background() const { return _is_background; }

    /// Every window currently alive, in creation order.
    /// Non-owning — an element dangles as soon as its owner destroys it.
    [[nodiscard]] cc::span<window* const> windows() const { return _windows; }

    /// Drains the OS event queue once and refreshes every live window's size, minimized state and close request.
    /// Call it once per frame before rendering — nothing else advances a window's state.
    /// An unpumped window is one the OS considers hung.
    /// Events naming a window that no longer exists are discarded.
    void poll_events();

    /// What the user did during the last poll_events, oldest first (see sr::input_event).
    /// One stream across every window, in the order the OS reported them, each event naming the window it went to.
    /// Invalidated by the next poll_events, text included — copy anything you need to keep.
    [[nodiscard]] cc::span<input_event const> events() const { return _events; }

    /// Every connected gamepad as of the last poll_events, oldest connection first.
    /// Invalidated by the next poll_events, like events().
    [[nodiscard]] cc::span<gamepad_state const> gamepads() const { return _gamepads; }

    /// Whether the OS asked the application as a whole to quit — a session logout, the platform's quit gesture.
    /// Latched, like a window's close request.
    /// A quit also raises the close request on every live window, so a single-window app can ignore this.
    [[nodiscard]] bool is_quit_requested() const { return _is_quit_requested; }

    void clear_quit_request() { _is_quit_requested = false; }

    /// Whether this system was created headless (see window_system_description).
    [[nodiscard]] bool is_headless() const { return _is_headless; }

    /// Every monitor attached to the desktop, primary first, queried fresh on each call.
    /// Never empty while a display is available; a headless system reports one synthetic display,
    /// so code that places windows against a monitor has something well-formed to work with either way.
    [[nodiscard]] cc::vector<display_info> displays() const;

    // Mouse cursor.
    //
    // Process-global, not per-window: one cursor is showing at a time, whichever window the pointer is over.
    // Cheap to set every frame — the platform cursor is only touched when the shape actually changes, which is what a UI library driving this from its hover state needs.

    void set_cursor(cursor_shape shape);
    [[nodiscard]] cursor_shape cursor() const { return _cursor; }

    /// Whether the pointer is drawn at all.
    /// Independent of its shape, so hiding and showing it again restores the shape that was set.
    /// Note window::set_relative_mouse_mode hides it too, for as long as it is on.
    void set_cursor_visible(bool visible);
    [[nodiscard]] bool is_cursor_visible() const { return _is_cursor_visible; }

    // System clipboard.
    //
    // Process-global and shared with every other application, so treat a read as untrusted input of unbounded size.
    // Text only; images and files are not modelled.

    /// The clipboard's text, or empty when it holds none (including when it holds something that is not text).
    /// Returns a copy — the platform's buffer is not ours to hold.
    [[nodiscard]] cc::string clipboard_text() const;

    void set_clipboard_text(cc::string_view text);

    [[nodiscard]] bool has_clipboard_text() const;

private:
    /// Systems come from try_create, which brings the platform up first.
    /// Private the same way window is, and with the same caveat.
    window_system() = default;

    friend class window;
    friend struct cc::node_allocation<window_system>; // cc::make_unique constructs through it

    /// Drops a window from the dispatch table.
    /// Called from ~window.
    void unregister_window(window* w);

    /// Asserts the calling thread is the one this system was created on.
    void assert_owning_thread() const;

    cc::vector<window*> _windows;

    /// This frame's events, cleared at the top of every poll_events and handed out by events().
    cc::vector<input_event> _events;

    /// Every connected gamepad, kept up to date by the events poll_events reads.
    cc::vector<gamepad_state> _gamepads;

    /// Modifiers as of the last key event seen, carried across polls.
    /// Mouse events are stamped from this rather than from a live query, so a click reads the state as of its own position in the event stream.
    /// See mouse_button_event::modifiers.
    key_modifiers _modifiers = key_modifiers::none;

    /// The cursor as last set.
    /// Tracked so set_cursor can skip the platform call when nothing changed, and so hiding and showing the pointer restores the shape rather than resetting it to an arrow.
    cursor_shape _cursor = cursor_shape::arrow;
    bool _is_cursor_visible = true;

    u64 _owning_thread_id = 0;
    bool _is_headless = false;
    bool _is_background = false;
    bool _is_quit_requested = false;
};
