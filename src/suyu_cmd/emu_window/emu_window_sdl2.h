// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <functional>
#include <set>
#include <string>
#include <utility>

#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"

struct SDL_Window;

namespace Core {
class System;
}

/// Defined in suyu.cpp. True once native recompiled CPU modules are
/// registered — the running process is a standalone game export, so window
/// chrome (title/icon) should read as the game, not the suyu dev frontend.
extern bool g_native_export_mode;

/// Defined in suyu.cpp. True when this executable runs as an exported package (a static
/// build, or a copy with the exporter's README beside it), whatever its CPU backend.
extern bool g_export_package;

namespace InputCommon {
class InputSubsystem;
enum class MouseButton;
} // namespace InputCommon

class EmuWindow_SDL2 : public Core::Frontend::EmuWindow {
public:
    explicit EmuWindow_SDL2(InputCommon::InputSubsystem* input_subsystem_, Core::System& system_);
    ~EmuWindow_SDL2();

    /// Whether the window is still open, and a close request hasn't yet been sent
    bool IsOpen() const;

    /// Returns if window is shown (not minimized)
    bool IsShown() const override;

    /// Wait for the next event on the main thread.
    void WaitEvent();

    /// Supplies the frontend configuration writer used by the F12 controls panel.
    void SetConfigSaveCallback(std::function<void()> callback);

    // Sets the window icon from suyu.bmp
    void SetWindowIcon();

    /// Boot-time shader precompile progress (see LoadDiskResources in suyu.cpp): the title
    /// bar everywhere, plus a progress bar window on Windows. Main thread only; the
    /// precompile itself runs on another thread and only reports counts.
    void ShowBuildProgress(std::size_t built, std::size_t total);
    void HideBuildProgress();

    /// Pumps window events while the main loop isn't running yet, so the window keeps
    /// responding. Returns false once the player has asked to close the window; the
    /// request stays queued for the main loop.
    bool PumpEventsWhileLoading();

    /// Enables TAS playback for this window.
    void EnableTasPlayback();

    /// Refreshes the title bar and controller assignments.
    void RefreshWindowStatus();

    /// Auto-assigns connected controllers to players.
    void AutoAssignControllers();

    /// Persists native controller mappings.
    void SaveNativeControls();

protected:
    /// Called by WaitEvent when a key is pressed or released.
    void OnKeyEvent(int key, u8 state);

    /// Converts a SDL mouse button into MouseInput mouse button
    InputCommon::MouseButton SDLButtonToMouseButton(u32 button) const;

    /// Translates pixel position to float position
    std::pair<float, float> MouseToTouchPos(s32 touch_x, s32 touch_y) const;

    /// Called by WaitEvent when a mouse button is pressed or released
    void OnMouseButton(u32 button, u8 state, s32 x, s32 y);

    /// Called by WaitEvent when the mouse moves.
    void OnMouseMotion(s32 x, s32 y);

    /// Called by WaitEvent when a finger starts touching the touchscreen
    void OnFingerDown(float x, float y, std::size_t id);

    /// Called by WaitEvent when a finger moves while touching the touchscreen
    void OnFingerMotion(float x, float y, std::size_t id);

    /// Called by WaitEvent when a finger stops touching the touchscreen
    void OnFingerUp();

    /// Called by WaitEvent when any event that may cause the window to be resized occurs
    void OnResize();

    /// Called when users want to hide the mouse cursor
    void ShowCursor(bool show_cursor);

    /// Called when user passes the fullscreen parameter flag
    void Fullscreen();

    /// Called when a configuration change affects the minimal size of the window
    void OnMinimalClientAreaChangeRequest(std::pair<u32, u32> minimal_size) override;

    /// Called by the renderer after each presented frame. Drives TAS playback,
    /// which advances one command per displayed frame.
    void OnFrameDisplayed() override;

    /// Whether --tas asked us to replay a script.
    bool tas_playback = false;

    /// Whether playback has been started. Set on the first displayed frame.
    bool tas_started = false;

    /// Last progress seen while running. The driver rewinds its counter to zero
    /// when the script ends, so the final status cannot report how far it got.
    std::size_t tas_progress = 0;

    /// Is the window still open?
    bool is_open = true;

    /// Is the window being shown?
    bool is_shown = true;

    /// Internal SDL2 render window
    SDL_Window* render_window{};

    /// Boot shader precompile progress window (Windows HWND), or null.
    void* build_progress_window{};
    u64 last_build_title_ticks = 0;

    /// Keeps track of how often to update the title bar during gameplay
    u64 last_time = 0;

    /// Set at startup and whenever a gamepad comes or goes; see AutoAssignControllers.
    bool gamepad_check_pending = true;
    /// Further looks for a gamepad SDL lists before the input backend does.
    static constexpr int kGamepadRetries = 4;
    int gamepad_retries = kGamepadRetries;
    /// Pads connected at any point this session ("guid:port").
    std::set<std::string> pads_seen;
    /// Assignments reach the game at once but the config file at most every 2 s.
    bool controls_save_pending = false;
    u64 last_controls_save = 0;

    /// Input subsystem to use with this window.
    InputCommon::InputSubsystem* input_subsystem;

    /// suyu core instance
    Core::System& system;

    /// Persists live input changes made through the F12 controls panel.
    std::function<void()> config_save_callback;
};

class DummyContext : public Core::Frontend::GraphicsContext {};
