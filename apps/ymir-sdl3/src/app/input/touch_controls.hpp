#pragma once

#include "input_context.hpp"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <imgui.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <unordered_map>

namespace app::input {

/// @brief On-screen Saturn control pad for touch-only devices.
///
/// Touches are tracked per finger and translated into gamepad primitives for player 0, so the default Control Pad
/// bindings for port 1 work without any configuration. Fingers may slide between buttons.
class TouchControls {
public:
    explicit TouchControls(InputContext &inputContext);

    /// @brief Enables or disables the overlay. Disabling releases all virtual inputs.
    void SetEnabled(bool enabled);
    bool IsEnabled() const {
        return m_enabled;
    }

    // -- Layout customization --

    /// @brief Sets the file where the layout is stored and loads it if it exists.
    void SetStoragePath(std::filesystem::path path);

    /// @brief Enters or leaves layout editing. While editing, controls can be dragged and don't send inputs.
    /// The layout is saved when leaving the editing mode.
    void SetEditing(bool editing);
    bool IsEditing() const {
        return m_editing;
    }

    /// @brief Index of the control being edited, or -1 if none is selected.
    int SelectedElement() const {
        return m_selected;
    }

    /// @brief Size multiplier of the selected control (1.0 if none is selected).
    float GetSelectedScale() const;
    void SetSelectedScale(float scale);

    /// @brief Whether the A/B/C/X/Y/Z buttons are selected. They are moved and resized together.
    bool IsButtonGroupSelected() const {
        return m_selected == ElButtons;
    }

    /// @brief Distance between the A/B/C/X/Y/Z buttons, from center to center, relative to the default (1.0).
    float GetButtonSpacing() const;
    void SetButtonSpacing(float spacing);

    /// @brief Size multiplier applied to all controls.
    float GetGlobalScale() const {
        return m_globalScale;
    }
    void SetGlobalScale(float scale);

    /// @brief Opacity of the controls, from 0.1 to 1.0.
    float GetOpacity() const {
        return m_opacity;
    }
    void SetOpacity(float opacity);

    /// @brief How strong the haptic feedback of the controls is.
    enum class Haptics { Off, Light, Medium, Strong };
    Haptics GetHaptics() const {
        return m_haptics;
    }
    void SetHaptics(Haptics haptics);

    /// @brief Sets the function that plays haptic feedback, with an intensity from 0 to 1. Called on the thread that
    /// handles the touches.
    void SetHapticPlayer(std::function<void(float intensity)> player) {
        m_playHaptic = std::move(player);
    }

    /// @brief Whether moved controls snap to a grid.
    bool GetSnapToGrid() const {
        return m_snapToGrid;
    }
    void SetSnapToGrid(bool snap);

    /// @brief Restores the default placement and sizes of the controls and of the game screen in the current
    /// orientation.
    void ResetLayout();

    /// @brief Where the player moved the game screen to, if they did, in the current orientation.
    struct ScreenOverride {
        float centerX; ///< center of the screen, from 0 to 1 across the window
        float centerY;
        float scale; ///< size multiplier relative to the normal size
    };
    std::optional<ScreenOverride> GetScreenOverride() const;

    /// @brief Tells the editor where the game screen is drawn, so that it can be selected and moved.
    void SetScreenRect(ImVec2 pos, ImVec2 size);

    /// @brief Set by the main menu while a hardware gamepad is connected to avoid a ghost player 0.
    void SetHardwareGamepadPresent(bool present);

    /// @brief Whether the on-screen "Menu" button asked for the main menu bar to be shown.
    bool IsMenuRequested() const {
        return m_menuRequested;
    }
    void ClearMenuRequest() {
        m_menuRequested = false;
    }

    /// @brief Feeds an SDL finger event. Ignored if ImGui owns the pointer.
    /// @param[in] evt the SDL event (SDL_EVENT_FINGER_*)
    /// @param[in] displaySize size of the ImGui display, which finger coordinates are scaled to
    /// @param[in] imguiWantsPointer true if ImGui wants to capture the pointer
    void ProcessFingerEvent(const SDL_Event &evt, ImVec2 displaySize, bool imguiWantsPointer);

    /// Handles a finger event as soon as it arrives and updates the controls' state right away, without waiting for the
    /// next Update. Called from an SDL event watch, which runs while the events are pumped (on the main thread).
    void HandleFingerEventNow(const SDL_Event &evt);

    /// The display size and whether the UI wants the pointer, for the events handled as they arrive
    void SetPointerContext(ImVec2 displaySize, bool imguiWantsPointer) {
        m_lastDisplaySize = displaySize;
        m_lastImguiWantsPointer = imguiWantsPointer;
    }

    /// @brief Recomputes the pressed controls from active fingers and emits input primitives.
    void Update(SDL_Window *window, ImVec2 displaySize);

    /// @brief Forgets the fingers on the screen and releases every control, for when something else takes the touches
    /// (a native screen over the emulator, the app going to the background).
    void CancelTouches();

    /// @brief Draws the overlay on the foreground draw list.
    /// @param[in] atlas texture with the controller artwork; if not provided, plain shapes are drawn instead
    void Draw(ImDrawList *drawList, std::optional<ImTextureID> atlas = std::nullopt) const;

private:
    enum Control {
        Up,
        Down,
        Left,
        Right,
        A,
        B,
        C,
        X,
        Y,
        Z,
        L,
        R,
        Start,
        Menu,
        _Count,
    };

    // Movable parts of the overlay: the D-pad and the A/B/C/X/Y/Z buttons as a whole, and every other button
    enum Element {
        ElDPad,
        ElButtons,
        ElL,
        ElR,
        ElStart,
        ElMenu,
        ElCount,
    };

    // Where an element is, relative to the safe area, and how large it is
    struct Placement {
        float x = 0.0f;
        float y = 0.0f;
        float scale = 1.0f;
    };

    using Placements = std::array<Placement, ElCount>;

    // The buttons of the group: A, B, C, X, Y, Z
    static constexpr int kNumButtons = Z - A + 1;
    using ButtonPlacements = std::array<Placement, kNumButtons>;

    // The distance between the buttons of the group relative to their radius, unless changed
    static constexpr float kDefaultSpacing = 2.25f;
    static constexpr float kMinSpacing = 2.05f;
    static constexpr float kMaxSpacing = 4.5f;

    // The game screen is selected and edited like an element, with this index
    static constexpr int kScreenElement = ElCount;

    struct ScreenPlacement {
        bool custom = false;
        float x = 0.5f; // center, relative to the window
        float y = 0.5f;
        float scale = 1.0f;
    };

    struct Layout {
        ImVec2 dpadCenter;
        float dpadRadius;
        ImVec2 buttonsCenter; // of the group of buttons
        std::array<ImVec2, _Count> centers;
        std::array<ImVec2, _Count> halfSizes; // for pill-shaped buttons; x==y means circle
    };

    void ComputeLayout(SDL_Window *window, ImVec2 displaySize);

    // The position of a button of the group (A to Z) relative to the center of the group
    static ImVec2 ButtonOffset(int control, float pitch);

    // Places the group where the buttons were when each of them had a place of its own
    void GroupButtons(const ButtonPlacements &buttons, float baseRadius);

    // The area the buttons of the group take, as left, top, right, bottom
    ImVec4 ButtonGroupRect() const;

    // The single control an element stands for (not for the D-pad and the buttons)
    static int ElementControl(int element) {
        return L + element - ElL;
    }

    int HitTestElement(ImVec2 pos) const;
    void ProcessEditingFingerEvent(const SDL_Event &evt, ImVec2 pos);
    void Load();
    void Save();
    void MarkDirty();
    ImVec2 ElementCenter(int element) const;
    void ApplyState(const std::array<bool, _Count> &state);

    // Plays haptic feedback of the strength the player picked, times this
    void PlayHaptic(float strength) const;

    // Works out which controls the fingers press and hands the change to the emulator
    void RefreshState();

    // The controls a finger at this position is on (the D-pad directions included)
    std::array<bool, _Count> ControlsAt(ImVec2 pos) const;
    void ReleaseAll();
    void DropEndedFingers();

    InputContext &m_inputContext;
    bool m_enabled = true;
    bool m_hardwareGamepad = false;
    bool m_menuRequested = false;
    bool m_gamepadConnected = false;

    Layout m_layout{};

    // Customization
    std::filesystem::path m_storagePath;
    std::filesystem::path m_logPath; ///< where fingers SDL no longer reports are noted (next to the layout)
    bool m_editing = false;
    bool m_snapToGrid = false;
    float m_globalScale = 1.0f;
    float m_opacity = 0.9f;
    std::array<Placements, 2> m_placements{}; // [0]=portrait, [1]=landscape
    std::array<bool, 2> m_placementsReady{};
    std::array<float, 2> m_buttonSpacing{kDefaultSpacing, kDefaultSpacing};
    // Where each button is. Layouts saved before the buttons were grouped only have this (m_groupPending) and get their
    // group when they are first used; it's still saved, so that older versions can read the layout.
    std::array<ButtonPlacements, 2> m_buttonPlacements{};
    std::array<bool, 2> m_groupPending{};
    Haptics m_haptics = Haptics::Medium;
    std::function<void(float)> m_playHaptic;
    int m_orientation = 0;
    int m_selected = -1;
    SDL_FingerID m_dragFinger = 0;
    bool m_dragging = false;
    ImVec2 m_dragOffset{};
    ImVec4 m_safeRect{}; // left, top, right, bottom
    ImVec2 m_displaySize{};
    std::array<ScreenPlacement, 2> m_screenPlacements{};
    ImVec4 m_screenRect{}; // x, y, width, height of the game screen as drawn
    float m_gridSize = 0.0f;
    bool m_dirty = false;
    std::chrono::steady_clock::time_point m_dirtyTime;
    std::unordered_map<SDL_FingerID, ImVec2> m_fingers;
    std::array<bool, _Count> m_state{};
    // What the last ProcessFingerEvent call was given, for events handled as soon as they arrive
    ImVec2 m_lastDisplaySize{0.0f, 0.0f};
    bool m_lastImguiWantsPointer = false;
    // A control stays pressed until this time at least: the emulator reads the pad once per frame, so a tap shorter than
    // that (or one whose press and release are both handled between two frames) would never be seen
    std::array<std::chrono::steady_clock::time_point, _Count> m_holdUntil{};
};

} // namespace app::input
