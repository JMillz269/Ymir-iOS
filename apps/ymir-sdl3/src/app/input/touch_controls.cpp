#include "touch_controls.hpp"
#include "touch_controls_atlas.hpp"

#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_touch.h>

#include <ymir/util/perf_counters.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>

namespace app::input {

namespace {

    constexpr uint32 kPlayerIndex = 0;

    // The shortest time a control stays pressed. The emulator samples the pad once per frame (16.7 ms), later with
    // Frame Delay, and the touch handling is on the GUI thread, which can run late on heavy frames.
    constexpr std::chrono::milliseconds kMinHold{45};

    // How far outside its drawn shape a button still counts as touched, as a fraction of its half height
    constexpr float kButtonSlop = 0.4f;

    // Shape of the group of buttons, as on the Saturn's pad: two rows, the upper one shifted to the left. In relation
    // to the distance between two buttons of a row.
    constexpr float kButtonRowDistance = 0.95f;
    constexpr float kButtonRowShift = 0.35f;

    // How each element is numbered in the layout file. 1 to 6 are the buttons of the group, which were elements before.
    constexpr int kButtonFileIDs = 1;
    constexpr int kElementFileIDs[] = {0, -1, 7, 8, 9, 10};

    constexpr const char *kLabels[] = {"", "", "", "", "A", "B", "C", "X", "Y", "Z", "L", "R", "START", "MENU"};

    bool InsideEllipse(ImVec2 p, ImVec2 center, ImVec2 halfSize, float slop) {
        const float dx = (p.x - center.x) / (halfSize.x + slop);
        const float dy = (p.y - center.y) / (halfSize.y + slop);
        return dx * dx + dy * dy <= 1.0f;
    }

} // namespace

TouchControls::TouchControls(InputContext &inputContext)
    : m_inputContext(inputContext) {}

void TouchControls::SetEnabled(bool enabled) {
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    if (!m_enabled) {
        m_fingers.clear();
        ReleaseAll();
    }
}

void TouchControls::SetHardwareGamepadPresent(bool present) {
    if (m_hardwareGamepad == present) {
        return;
    }
    m_hardwareGamepad = present;
    if (present) {
        m_fingers.clear();
        ReleaseAll();
    }
}

void TouchControls::HandleFingerEventNow(const SDL_Event &evt) {
    if (m_lastDisplaySize.x <= 0.0f || m_lastDisplaySize.y <= 0.0f) {
        return; // not laid out yet; the event is handled with the others
    }
    ProcessFingerEvent(evt, m_lastDisplaySize, m_lastImguiWantsPointer);
    if (!m_editing && m_enabled && !m_hardwareGamepad) {
        RefreshState();
    }
}

void TouchControls::ProcessFingerEvent(const SDL_Event &evt, ImVec2 displaySize, bool imguiWantsPointer) {
    const SDL_TouchFingerEvent &finger = evt.tfinger;
    const ImVec2 pos{finger.x * displaySize.x, finger.y * displaySize.y};
    m_lastDisplaySize = displaySize;
    m_lastImguiWantsPointer = imguiWantsPointer;

    // With the performance log on, note touches that reach the app late: the event's time is when the system took the
    // touch, so this is the whole delay before the app sees it
    if (ymir::perf::detailedLog.load(std::memory_order_relaxed) && !m_logPath.empty() &&
        (evt.type == SDL_EVENT_FINGER_DOWN || evt.type == SDL_EVENT_FINGER_UP) && finger.timestamp != 0) {
        const Uint64 nowNs = SDL_GetTicksNS();
        const double lateMs = nowNs > finger.timestamp ? (double)(nowNs - finger.timestamp) / 1e6 : 0.0;
        if (lateMs >= 40.0) {
            std::ofstream log{m_logPath, std::ios::app};
            if (log) {
                const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                char stamp[32]{};
                std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
                log << stamp << ": touch " << (evt.type == SDL_EVENT_FINGER_DOWN ? "down" : "up") << " at ("
                    << static_cast<int>(pos.x) << ", " << static_cast<int>(pos.y) << ") reached the app "
                    << static_cast<int>(lateMs) << " ms after it happened\n";
            }
        }
    }

    if (m_editing) {
        ProcessEditingFingerEvent(evt, pos);
        return;
    }

    if (!m_enabled || m_hardwareGamepad) {
        return;
    }

    switch (evt.type) {
    case SDL_EVENT_FINGER_DOWN:
        // Don't steal touches from menus and windows (but a touch on a control is the game's: an overlay of the emulator,
        // the messages for example, must not make the control miss it)
        {
            const std::array<bool, _Count> hit = ControlsAt(pos);
            const bool onControl = std::any_of(hit.begin(), hit.end(), [](bool b) { return b; });
            if (!imguiWantsPointer || onControl) {
                m_fingers[finger.fingerID] = pos;
                // Even if the finger is lifted before the controls are updated, what it touched counts as pressed
                const auto until = std::chrono::steady_clock::now() + kMinHold;
                for (int c = 0; c < _Count; ++c) {
                    if (hit[c]) {
                        m_holdUntil[c] = std::max(m_holdUntil[c], until);
                    }
                }
            }
        }
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (auto it = m_fingers.find(finger.fingerID); it != m_fingers.end()) {
            it->second = pos;
        }
        break;
    case SDL_EVENT_FINGER_UP: [[fallthrough]];
    case SDL_EVENT_FINGER_CANCELED: m_fingers.erase(finger.fingerID); break;
    default: break;
    }
}

void TouchControls::ComputeLayout(SDL_Window *window, ImVec2 displaySize) {
    // Keep controls clear of notches, the Dynamic Island and the home indicator
    SDL_Rect safe{0, 0, (int)displaySize.x, (int)displaySize.y};
    if (window != nullptr) {
        SDL_GetWindowSafeArea(window, &safe);
    }
    const float left = (float)safe.x;
    const float top = (float)safe.y;
    const float right = (float)(safe.x + safe.w);
    const float bottom = (float)(safe.y + safe.h);
    const float safeW = std::max(1.0f, right - left);
    const float safeH = std::max(1.0f, bottom - top);
    const float unit = std::min(safeW, safeH);
    m_safeRect = {left, top, right, bottom};
    m_displaySize = displaySize;
    m_gridSize = unit / 16.0f;

    // Default layout, which also gives the base size of every control
    Layout base{};

    // D-pad on the left, vertically in the lower half
    base.dpadRadius = unit * 0.24f;
    base.dpadCenter = {left + base.dpadRadius * 1.25f, bottom - base.dpadRadius * 1.35f};

    // Face buttons on the right in the Saturn's two-row arrangement (X Y Z over A B C)
    const float rb = unit * 0.095f;
    const float defaultPitch = rb * kDefaultSpacing;
    const ImVec2 offsetC = ButtonOffset(C, defaultPitch);
    const ImVec2 groupCenter{right - rb * 1.6f - offsetC.x, bottom - rb * 1.7f - offsetC.y};

    // Shoulder buttons at the top corners
    const float shoulderW = unit * 0.20f;
    const float shoulderH = unit * 0.075f;
    base.centers[L] = {left + shoulderW * 1.1f, top + shoulderH * 1.6f};
    base.centers[R] = {right - shoulderW * 1.1f, top + shoulderH * 1.6f};
    base.halfSizes[L] = base.halfSizes[R] = {shoulderW, shoulderH};

    // Start and Menu along the bottom edge
    const float midX = (left + right) * 0.5f;
    const float pillW = unit * 0.13f;
    const float pillH = unit * 0.05f;
    base.centers[Menu] = {midX - pillW * 1.3f, bottom - pillH * 1.8f};
    base.centers[Start] = {midX + pillW * 1.3f, bottom - pillH * 1.8f};
    base.halfSizes[Menu] = base.halfSizes[Start] = {pillW, pillH};

    // Each orientation has its own layout, initialized from the defaults
    m_orientation = safeW > safeH ? 1 : 0;
    Placements &placements = m_placements[m_orientation];
    if (!m_placementsReady[m_orientation]) {
        placements[ElDPad] = {(base.dpadCenter.x - left) / safeW, (base.dpadCenter.y - top) / safeH, 1.0f};
        placements[ElButtons] = {(groupCenter.x - left) / safeW, (groupCenter.y - top) / safeH, 1.0f};
        for (int e = ElL; e < ElCount; ++e) {
            const ImVec2 center = base.centers[ElementControl(e)];
            placements[e] = {(center.x - left) / safeW, (center.y - top) / safeH, 1.0f};
        }
        if (m_orientation == 0) {
            // The controls don't fit beside each other at full size in portrait, so they are smaller there and take
            // three rows at the bottom: L and R, the D-pad and the buttons, Menu and Start. On a phone that's about the
            // space below a picture in the middle of the display. Distances are fractions of the width.
            const auto place = [&](float x, float fromBottom, float scale) {
                return Placement{x, std::max(0.0f, 1.0f - fromBottom * safeW / safeH), scale};
            };
            placements[ElL] = place(0.22f, 0.588f, 0.7f);
            placements[ElR] = place(0.78f, 0.588f, 0.7f);
            placements[ElDPad] = place(0.22f, 0.32f, 0.75f);
            placements[ElButtons] = place(0.705f, 0.32f, 0.735f);
            placements[ElMenu] = place(0.36f, 0.06f, 0.8f);
            placements[ElStart] = place(0.64f, 0.06f, 0.8f);
        }
        m_buttonSpacing[m_orientation] = kDefaultSpacing;
        m_groupPending[m_orientation] = false;
        m_placementsReady[m_orientation] = true;
    } else if (m_groupPending[m_orientation]) {
        GroupButtons(m_buttonPlacements[m_orientation], rb);
    }

    // Apply the placements and sizes
    Layout &l = m_layout;
    auto place = [&](int element) {
        const Placement &pl = placements[element];
        return ImVec2{left + std::clamp(pl.x, 0.0f, 1.0f) * safeW, top + std::clamp(pl.y, 0.0f, 1.0f) * safeH};
    };

    const float dpadScale = placements[ElDPad].scale * m_globalScale;
    l.dpadRadius = base.dpadRadius * dpadScale;
    l.dpadCenter = place(ElDPad);
    const float arm = l.dpadRadius * 0.62f;
    l.centers[Up] = {l.dpadCenter.x, l.dpadCenter.y - arm};
    l.centers[Down] = {l.dpadCenter.x, l.dpadCenter.y + arm};
    l.centers[Left] = {l.dpadCenter.x - arm, l.dpadCenter.y};
    l.centers[Right] = {l.dpadCenter.x + arm, l.dpadCenter.y};
    for (int c : {Up, Down, Left, Right}) {
        l.halfSizes[c] = {l.dpadRadius * 0.42f, l.dpadRadius * 0.42f};
    }

    // The buttons keep their arrangement around the center of the group. All of them stay within reach: the group is
    // kept from going over the edges any further than the middle of its outer buttons.
    {
        const Placement &group = placements[ElButtons];
        const float radius = rb * group.scale * m_globalScale;
        const float pitch = radius * m_buttonSpacing[m_orientation];
        // Half the size of the group, measured between the buttons' centers
        const ImVec2 reach = ButtonOffset(C, pitch);
        const auto keepInside = [](float v, float min, float max) {
            return min <= max ? std::clamp(v, min, max) : (min + max) * 0.5f;
        };
        ImVec2 center = place(ElButtons);
        center.x = keepInside(center.x, left + reach.x, right - reach.x);
        center.y = keepInside(center.y, top + reach.y, bottom - reach.y);
        l.buttonsCenter = center;
        for (int c = A; c <= Z; ++c) {
            const ImVec2 offset = ButtonOffset(c, pitch);
            l.centers[c] = {center.x + offset.x, center.y + offset.y};
            l.halfSizes[c] = {radius, radius};
            m_buttonPlacements[m_orientation][c - A] = {(l.centers[c].x - left) / safeW, (l.centers[c].y - top) / safeH,
                                                        group.scale};
        }
    }

    for (int e = ElL; e < ElCount; ++e) {
        const int c = ElementControl(e);
        const float scale = placements[e].scale * m_globalScale;
        l.centers[c] = place(e);
        l.halfSizes[c] = {base.halfSizes[c].x * scale, base.halfSizes[c].y * scale};
    }
}

ImVec2 TouchControls::ButtonOffset(int control, float pitch) {
    const bool upperRow = control >= X;
    const int column = (control - A) % 3 - 1;
    const float side = upperRow ? -0.5f : 0.5f;
    return {(column + side * kButtonRowShift) * pitch, side * kButtonRowDistance * pitch};
}

void TouchControls::GroupButtons(const ButtonPlacements &buttons, float baseRadius) {
    const float safeW = std::max(1.0f, m_safeRect.z - m_safeRect.x);
    const auto at = [&](int c) -> const Placement & { return buttons[c - A]; };

    // The group goes where the buttons were on average, with their average size and distance
    Placement group{0.0f, 0.0f, 0.0f};
    for (const Placement &pl : buttons) {
        group.x += pl.x / kNumButtons;
        group.y += pl.y / kNumButtons;
        group.scale += pl.scale / kNumButtons;
    }
    group.scale = std::clamp(group.scale, 0.4f, 2.5f);
    const float pitch = ((at(C).x - at(A).x) + (at(Z).x - at(X).x)) * 0.25f * safeW;
    const float radius = std::max(1.0f, baseRadius * group.scale * m_globalScale);

    m_placements[m_orientation][ElButtons] = group;
    m_buttonSpacing[m_orientation] = std::clamp(pitch / radius, kMinSpacing, kMaxSpacing);
    m_groupPending[m_orientation] = false;
    MarkDirty();
}

ImVec4 TouchControls::ButtonGroupRect() const {
    const float radius = m_layout.halfSizes[A].x;
    return {m_layout.centers[X].x - radius, m_layout.centers[X].y - radius, m_layout.centers[C].x + radius,
            m_layout.centers[C].y + radius};
}

ImVec2 TouchControls::ElementCenter(int element) const {
    if (element == kScreenElement) {
        return {m_screenRect.x + m_screenRect.z * 0.5f, m_screenRect.y + m_screenRect.w * 0.5f};
    }
    switch (element) {
    case ElDPad: return m_layout.dpadCenter;
    case ElButtons: return m_layout.buttonsCenter;
    default: return m_layout.centers[ElementControl(element)];
    }
}

int TouchControls::HitTestElement(ImVec2 pos) const {
    // Later elements are drawn on top
    for (int e = ElCount - 1; e >= 0; --e) {
        if (e == ElDPad) {
            const float dx = pos.x - m_layout.dpadCenter.x;
            const float dy = pos.y - m_layout.dpadCenter.y;
            if (std::sqrt(dx * dx + dy * dy) <= m_layout.dpadRadius * 1.1f) {
                return e;
            }
        } else if (e == ElButtons) {
            // Between the buttons counts too, but controls that lie there come first
            for (int c = A; c <= Z; ++c) {
                if (InsideEllipse(pos, m_layout.centers[c], m_layout.halfSizes[c], m_layout.halfSizes[c].y * 0.2f)) {
                    return e;
                }
            }
        } else {
            const int c = ElementControl(e);
            if (InsideEllipse(pos, m_layout.centers[c], m_layout.halfSizes[c], m_layout.halfSizes[c].y * 0.2f)) {
                return e;
            }
        }
    }
    const ImVec4 group = ButtonGroupRect();
    if (pos.x >= group.x && pos.x <= group.z && pos.y >= group.y && pos.y <= group.w) {
        return ElButtons;
    }
    return -1;
}

void TouchControls::ProcessEditingFingerEvent(const SDL_Event &evt, ImVec2 pos) {
    const SDL_TouchFingerEvent &finger = evt.tfinger;
    switch (evt.type) {
    case SDL_EVENT_FINGER_DOWN:
        if (m_dragging) {
            break; // one finger moves a control at a time
        }
        m_selected = HitTestElement(pos);
        if (m_selected < 0 && pos.x >= m_screenRect.x && pos.x <= m_screenRect.x + m_screenRect.z &&
            pos.y >= m_screenRect.y && pos.y <= m_screenRect.y + m_screenRect.w) {
            m_selected = kScreenElement; // controls are on top of the game screen
        }
        if (m_selected >= 0) {
            const ImVec2 center = ElementCenter(m_selected);
            m_dragOffset = {center.x - pos.x, center.y - pos.y};
            m_dragFinger = finger.fingerID;
            m_dragging = true;
        }
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (m_dragging && finger.fingerID == m_dragFinger && m_selected >= 0) {
            const float left = m_safeRect.x, top = m_safeRect.y, right = m_safeRect.z, bottom = m_safeRect.w;
            float cx = std::clamp(pos.x + m_dragOffset.x, left, right);
            float cy = std::clamp(pos.y + m_dragOffset.y, top, bottom);
            if (m_snapToGrid && m_gridSize > 1.0f) {
                cx = left + std::round((cx - left) / m_gridSize) * m_gridSize;
                cy = top + std::round((cy - top) / m_gridSize) * m_gridSize;
                cx = std::clamp(cx, left, right);
                cy = std::clamp(cy, top, bottom);
            }
            if (m_selected == kScreenElement) {
                // The game screen is positioned relative to the whole window rather than the safe area
                ScreenPlacement &sp = m_screenPlacements[m_orientation];
                sp.custom = true;
                sp.x = std::clamp(cx / std::max(1.0f, m_displaySize.x), 0.0f, 1.0f);
                sp.y = std::clamp(cy / std::max(1.0f, m_displaySize.y), 0.0f, 1.0f);
            } else {
                if (m_selected == ElButtons) {
                    // (as far as the group goes, see ComputeLayout, so that it follows the finger right away on the way
                    // back)
                    const ImVec2 mid = m_layout.buttonsCenter;
                    const float reachX = std::min(m_layout.centers[C].x - mid.x, (right - left) * 0.5f);
                    const float reachY = std::min(m_layout.centers[C].y - mid.y, (bottom - top) * 0.5f);
                    cx = std::clamp(cx, left + reachX, right - reachX);
                    cy = std::clamp(cy, top + reachY, bottom - reachY);
                }
                Placement &pl = m_placements[m_orientation][m_selected];
                pl.x = (cx - left) / std::max(1.0f, right - left);
                pl.y = (cy - top) / std::max(1.0f, bottom - top);
            }
            MarkDirty();
        }
        break;
    case SDL_EVENT_FINGER_UP: [[fallthrough]];
    case SDL_EVENT_FINGER_CANCELED:
        if (m_dragging && finger.fingerID == m_dragFinger) {
            m_dragging = false;
        }
        break;
    default: break;
    }
}

// -------------------------------------------------------------------------------------------------------------------
// Customization

void TouchControls::SetEditing(bool editing) {
    if (m_editing == editing) {
        return;
    }
    m_editing = editing;
    m_dragging = false;
    m_selected = -1;
    m_fingers.clear();
    if (editing) {
        // Make sure nothing is held down and that the controls are visible
        ReleaseAll();
        m_enabled = true;
    } else {
        Save();
    }
}

float TouchControls::GetSelectedScale() const {
    if (m_selected == kScreenElement) {
        return m_screenPlacements[m_orientation].scale;
    }
    return m_selected >= 0 ? m_placements[m_orientation][m_selected].scale : 1.0f;
}

void TouchControls::SetSelectedScale(float scale) {
    if (m_selected == kScreenElement) {
        ScreenPlacement &sp = m_screenPlacements[m_orientation];
        sp.scale = std::clamp(scale, 0.3f, 3.0f);
        // Resizing keeps the current position, whether the screen was moved or not
        if (!sp.custom) {
            sp.custom = true;
            const ImVec2 center = ElementCenter(kScreenElement);
            sp.x = std::clamp(center.x / std::max(1.0f, m_displaySize.x), 0.0f, 1.0f);
            sp.y = std::clamp(center.y / std::max(1.0f, m_displaySize.y), 0.0f, 1.0f);
        }
        MarkDirty();
    } else if (m_selected >= 0) {
        m_placements[m_orientation][m_selected].scale = std::clamp(scale, 0.4f, 2.5f);
        MarkDirty();
    }
}

float TouchControls::GetButtonSpacing() const {
    return m_buttonSpacing[m_orientation] / kDefaultSpacing;
}

void TouchControls::SetButtonSpacing(float spacing) {
    m_buttonSpacing[m_orientation] = std::clamp(spacing * kDefaultSpacing, kMinSpacing, kMaxSpacing);
    MarkDirty();
}

void TouchControls::SetHaptics(Haptics haptics) {
    if (m_haptics == haptics) {
        return;
    }
    m_haptics = haptics;
    PlayHaptic(1.0f); // lets the player feel what they picked
    MarkDirty();
}

void TouchControls::PlayHaptic(float strength) const {
    if (!m_playHaptic) {
        return;
    }
    switch (m_haptics) {
    case Haptics::Off: break;
    case Haptics::Light: m_playHaptic(0.45f * strength); break;
    case Haptics::Medium: m_playHaptic(0.7f * strength); break;
    case Haptics::Strong: m_playHaptic(1.0f * strength); break;
    }
}

void TouchControls::SetGlobalScale(float scale) {
    m_globalScale = std::clamp(scale, 0.5f, 1.6f);
    MarkDirty();
}

void TouchControls::SetOpacity(float opacity) {
    m_opacity = std::clamp(opacity, 0.1f, 1.0f);
    MarkDirty();
}

void TouchControls::SetSnapToGrid(bool snap) {
    m_snapToGrid = snap;
    MarkDirty();
}

std::optional<TouchControls::ScreenOverride> TouchControls::GetScreenOverride() const {
    const ScreenPlacement &sp = m_screenPlacements[m_orientation];
    if (!sp.custom) {
        return std::nullopt;
    }
    return ScreenOverride{sp.x, sp.y, sp.scale};
}

void TouchControls::SetScreenRect(ImVec2 pos, ImVec2 size) {
    m_screenRect = {pos.x, pos.y, size.x, size.y};
}

void TouchControls::ResetLayout() {
    m_screenPlacements[m_orientation] = {};
    // Placements are rebuilt from the defaults on the next layout computation
    m_placementsReady[m_orientation] = false;
    m_globalScale = 1.0f;
    m_selected = -1;
    m_dragging = false;
    MarkDirty();
}

void TouchControls::MarkDirty() {
    m_dirty = true;
    m_dirtyTime = std::chrono::steady_clock::now();
}

void TouchControls::SetStoragePath(std::filesystem::path path) {
    m_storagePath = std::move(path);
    m_logPath = m_storagePath.parent_path() / "touch_log.txt";
    Load();
}

void TouchControls::CancelTouches() {
    m_holdUntil = {};
    if (m_fingers.empty()) {
        return;
    }
    m_fingers.clear();
    ReleaseAll();
}

void TouchControls::DropEndedFingers() {
    if (m_fingers.empty()) {
        return;
    }
    // The fingers SDL still has on the screen, over all touch devices
    int numDevices = 0;
    SDL_TouchID *devices = SDL_GetTouchDevices(&numDevices);
    if (devices == nullptr) {
        return;
    }
    std::unordered_set<SDL_FingerID> active;
    for (int d = 0; d < numDevices; ++d) {
        int numFingers = 0;
        SDL_Finger **fingers = SDL_GetTouchFingers(devices[d], &numFingers);
        if (fingers != nullptr) {
            for (int i = 0; i < numFingers; ++i) {
                active.insert(fingers[i]->id);
            }
            SDL_free(fingers);
        }
    }
    SDL_free(devices);

    // A finger whose release never arrived would keep its control pressed: drop it, and note it (to tell how often
    // that happens)
    for (auto it = m_fingers.begin(); it != m_fingers.end();) {
        if (active.contains(it->first)) {
            ++it;
            continue;
        }
        if (!m_logPath.empty()) {
            std::ofstream log{m_logPath, std::ios::app};
            if (log) {
                const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                char stamp[32]{};
                std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
                log << stamp << ": a finger at (" << static_cast<int>(it->second.x) << ", "
                    << static_cast<int>(it->second.y) << ") was still held although the touch had ended; released it\n";
            }
        }
        it = m_fingers.erase(it);
    }
}

void TouchControls::Load() {
    std::ifstream in{m_storagePath};
    if (!in) {
        return;
    }
    // What there is in the file for each orientation: the elements, by their number in the file, and the group
    std::array<uint32, 2> elements{};
    std::array<bool, 2> group{};
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ss{line};
        std::string key;
        ss >> key;
        if (key == "scale") {
            float v;
            if (ss >> v) {
                m_globalScale = std::clamp(v, 0.5f, 1.6f);
            }
        } else if (key == "alpha") {
            float v;
            if (ss >> v) {
                m_opacity = std::clamp(v, 0.1f, 1.0f);
            }
        } else if (key == "snap") {
            int v;
            if (ss >> v) {
                m_snapToGrid = v != 0;
            }
        } else if (key == "haptics") {
            int v;
            if (ss >> v) {
                m_haptics = static_cast<Haptics>(std::clamp(v, 0, static_cast<int>(Haptics::Strong)));
            }
        } else if (key == "s") {
            int orientation, custom;
            ScreenPlacement sp;
            if ((ss >> orientation >> custom >> sp.x >> sp.y >> sp.scale) && orientation >= 0 && orientation < 2) {
                sp.custom = custom != 0;
                sp.x = std::clamp(sp.x, 0.0f, 1.0f);
                sp.y = std::clamp(sp.y, 0.0f, 1.0f);
                sp.scale = std::clamp(sp.scale, 0.3f, 3.0f);
                m_screenPlacements[orientation] = sp;
            }
        } else if (key == "p") {
            int orientation, id;
            Placement pl;
            if ((ss >> orientation >> id >> pl.x >> pl.y >> pl.scale) && orientation >= 0 && orientation < 2) {
                pl.scale = std::clamp(pl.scale, 0.4f, 2.5f);
                if (id >= kButtonFileIDs && id < kButtonFileIDs + kNumButtons) {
                    m_buttonPlacements[orientation][id - kButtonFileIDs] = pl;
                    elements[orientation] |= 1u << id;
                }
                for (int e = 0; e < ElCount; ++e) {
                    if (id == kElementFileIDs[e]) {
                        m_placements[orientation][e] = pl;
                        elements[orientation] |= 1u << id;
                    }
                }
            }
        } else if (key == "g") {
            int orientation;
            Placement pl;
            float spacing;
            if ((ss >> orientation >> pl.x >> pl.y >> pl.scale >> spacing) && orientation >= 0 && orientation < 2) {
                pl.scale = std::clamp(pl.scale, 0.4f, 2.5f);
                m_placements[orientation][ElButtons] = pl;
                m_buttonSpacing[orientation] = std::clamp(spacing, kMinSpacing, kMaxSpacing);
                group[orientation] = true;
            }
        }
    }
    // Orientations whose elements were all loaded don't need the defaults
    constexpr uint32 kAllElements = (1u << (kElementFileIDs[ElCount - 1] + 1)) - 1u;
    for (int o = 0; o < 2; ++o) {
        m_placementsReady[o] = elements[o] == kAllElements;
        m_groupPending[o] = m_placementsReady[o] && !group[o];
    }
}

void TouchControls::Save() {
    m_dirty = false;
    if (m_storagePath.empty()) {
        return;
    }
    std::ofstream out{m_storagePath, std::ios::trunc};
    if (!out) {
        return;
    }
    out << "scale " << m_globalScale << "\n";
    out << "alpha " << m_opacity << "\n";
    out << "snap " << (m_snapToGrid ? 1 : 0) << "\n";
    out << "haptics " << static_cast<int>(m_haptics) << "\n";
    for (int o = 0; o < 2; ++o) {
        const ScreenPlacement &sp = m_screenPlacements[o];
        out << "s " << o << " " << (sp.custom ? 1 : 0) << " " << sp.x << " " << sp.y << " " << sp.scale << "\n";
    }
    for (int o = 0; o < 2; ++o) {
        if (!m_placementsReady[o]) {
            continue;
        }
        const auto write = [&](int id, const Placement &pl) {
            out << "p " << o << " " << id << " " << pl.x << " " << pl.y << " " << pl.scale << "\n";
        };
        for (int e = 0; e < ElCount; ++e) {
            if (e != ElButtons) {
                write(kElementFileIDs[e], m_placements[o][e]);
            }
        }
        for (int i = 0; i < kNumButtons; ++i) {
            write(kButtonFileIDs + i, m_buttonPlacements[o][i]);
        }
        if (!m_groupPending[o]) {
            const Placement &pl = m_placements[o][ElButtons];
            out << "g " << o << " " << pl.x << " " << pl.y << " " << pl.scale << " " << m_buttonSpacing[o] << "\n";
        }
    }
}

void TouchControls::Update(SDL_Window *window, ImVec2 displaySize) {
    if (m_dirty && std::chrono::steady_clock::now() - m_dirtyTime > std::chrono::milliseconds(800)) {
        Save();
    }

    // Always keep the layout up to date, even while the controls are hidden: it also tracks the orientation, which picks
    // where the game screen goes. Skipping it while a controller was connected left the screen placed for the
    // orientation the app had before (portrait), pushing the picture off the display in landscape.
    ComputeLayout(window, displaySize);

    if (m_editing) {
        // The controls are only being arranged: send no inputs
        return;
    }

    if (!m_enabled || m_hardwareGamepad) {
        return;
    }

    DropEndedFingers();
    RefreshState();
}

void TouchControls::RefreshState() {
    std::array<bool, _Count> state{};
    for (const auto &[id, pos] : m_fingers) {
        const std::array<bool, _Count> hit = ControlsAt(pos);
        for (int c = 0; c < _Count; ++c) {
            state[c] |= hit[c];
        }
    }

    // Hold every control for a minimum time from when it was pressed
    const auto now = std::chrono::steady_clock::now();
    for (int c = 0; c < _Count; ++c) {
        if (state[c] && !m_state[c]) {
            m_holdUntil[c] = std::max(m_holdUntil[c], now + kMinHold);
        }
        if (!state[c] && now < m_holdUntil[c]) {
            state[c] = true;
        }
    }

    // A tap for every control pressed, a lighter one when a finger that is on the D-pad already goes on to another
    // direction. Several at once are felt as one.
    float haptic = 0.0f;
    const bool wasOnDPad = m_state[Up] || m_state[Down] || m_state[Left] || m_state[Right];
    for (int c = 0; c < _Count; ++c) {
        if (state[c] && !m_state[c]) {
            haptic = std::max(haptic, c <= Right && wasOnDPad ? 0.6f : 1.0f);
        }
    }

    ApplyState(state);

    // (after the press has been handed on: the feedback must not hold it up)
    if (haptic > 0.0f) {
        PlayHaptic(haptic);
    }
}

std::array<bool, TouchControls::_Count> TouchControls::ControlsAt(ImVec2 pos) const {
    std::array<bool, _Count> state{};

    // D-pad: one finger drives up to two adjacent directions, so diagonals work and sliding feels natural
    const float dx = pos.x - m_layout.dpadCenter.x;
    const float dy = pos.y - m_layout.dpadCenter.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    // It reaches further than it's drawn, for thumbs that slide off its edge, but not over other controls
    bool onOtherControl = false;
    if (dist > m_layout.dpadRadius) {
        for (int c = A; c < _Count; ++c) {
            onOtherControl |= InsideEllipse(pos, m_layout.centers[c], m_layout.halfSizes[c], 0.0f);
        }
    }
    if (!onOtherControl && dist <= m_layout.dpadRadius * 1.5f && dist >= m_layout.dpadRadius * 0.18f) {
        // Inclusion threshold: sin(22.5deg) of the distance on the minor axis counts as a diagonal
        const float t = dist * 0.38f;
        state[Left] = dx < -t;
        state[Right] = dx > t;
        state[Up] = dy < -t;
        state[Down] = dy > t;
        return state;
    }

    for (int c = A; c < _Count; ++c) {
        if (InsideEllipse(pos, m_layout.centers[c], m_layout.halfSizes[c], m_layout.halfSizes[c].y * kButtonSlop)) {
            state[c] = true;
        }
    }
    return state;
}

void TouchControls::ApplyState(const std::array<bool, _Count> &state) {
    if (!m_gamepadConnected) {
        m_inputContext.ConnectGamepad(kPlayerIndex);
        m_gamepadConnected = true;
    }

    auto button = [&](Control c, GamepadButton btn) {
        if (state[c] != m_state[c]) {
            m_inputContext.ProcessPrimitive(kPlayerIndex, btn, state[c]);
        }
    };
    auto trigger = [&](Control c, GamepadAxis1D axis) {
        if (state[c] != m_state[c]) {
            m_inputContext.ProcessPrimitive(kPlayerIndex, axis, state[c] ? 1.0f : 0.0f);
        }
    };

    button(Up, GamepadButton::DpadUp);
    button(Down, GamepadButton::DpadDown);
    button(Left, GamepadButton::DpadLeft);
    button(Right, GamepadButton::DpadRight);

    // Same physical layout the SDL gamepad defaults use: A=X, B=A, C=B, X=LB, Y=Y, Z=RB
    button(A, GamepadButton::X);
    button(B, GamepadButton::A);
    button(C, GamepadButton::B);
    button(X, GamepadButton::LeftBumper);
    button(Y, GamepadButton::Y);
    button(Z, GamepadButton::RightBumper);
    button(Start, GamepadButton::Start);
    trigger(L, GamepadAxis1D::LeftTrigger);
    trigger(R, GamepadAxis1D::RightTrigger);

    if (state[Menu] && !m_state[Menu]) {
        m_menuRequested = !m_menuRequested;
    }

    m_state = state;
}

void TouchControls::ReleaseAll() {
    if (m_gamepadConnected) {
        ApplyState({});
        m_inputContext.ProcessAxes();
        m_inputContext.ResetGamepadInputs(kPlayerIndex);
    }
}

void TouchControls::Draw(ImDrawList *drawList, std::optional<ImTextureID> atlas) const {
    if (drawList == nullptr || (!m_editing && (!m_enabled || m_hardwareGamepad))) {
        return;
    }

    const ImU32 selectedFill = IM_COL32(60, 150, 255, 60);
    const ImU32 selectedOutline = IM_COL32(120, 190, 255, 255);

    if (m_editing) {
        // Dim the game so that the controls stand out, and show the grid if snapping is on
        drawList->AddRectFilled({-1.0f, -1.0f}, {16384.0f, 16384.0f}, IM_COL32(0, 0, 0, 120));
        if (m_snapToGrid && m_gridSize > 1.0f) {
            const ImU32 gridColor = IM_COL32(255, 255, 255, 40);
            for (float x = m_safeRect.x; x <= m_safeRect.z + 0.5f; x += m_gridSize) {
                drawList->AddLine({x, m_safeRect.y}, {x, m_safeRect.w}, gridColor);
            }
            for (float y = m_safeRect.y; y <= m_safeRect.w + 0.5f; y += m_gridSize) {
                drawList->AddLine({m_safeRect.x, y}, {m_safeRect.z, y}, gridColor);
            }
        }
        drawList->AddRect({m_safeRect.x, m_safeRect.y}, {m_safeRect.z, m_safeRect.w}, IM_COL32(255, 255, 255, 70), 0.0f,
                          0, 1.5f);

        // The game screen can be moved and resized too
        if (m_screenRect.z > 1.0f && m_screenRect.w > 1.0f) {
            const ImVec2 p0{m_screenRect.x, m_screenRect.y};
            const ImVec2 p1{m_screenRect.x + m_screenRect.z, m_screenRect.y + m_screenRect.w};
            if (m_selected == kScreenElement) {
                drawList->AddRectFilled(p0, p1, selectedFill);
                drawList->AddRect(p0, p1, selectedOutline, 0.0f, 0, 3.0f);
            } else {
                drawList->AddRect(p0, p1, IM_COL32(255, 255, 255, 110), 0.0f, 0, 1.5f);
            }
            drawList->AddText({p0.x + 8.0f, p0.y + 6.0f}, IM_COL32(255, 255, 255, 170), "GAME SCREEN");
        }
    }

    // One outline around the buttons, which are moved and resized together
    if (m_editing && m_selected == ElButtons) {
        const ImVec4 r = ButtonGroupRect();
        const float radius = m_layout.halfSizes[A].x;
        const float pad = radius * 0.15f;
        const ImVec2 p0{r.x - pad, r.y - pad};
        const ImVec2 p1{r.z + pad, r.w + pad};
        drawList->AddRectFilled(p0, p1, selectedFill, radius + pad);
        drawList->AddRect(p0, p1, selectedOutline, radius + pad, 0, 3.0f);
    }

    const int alpha = (int)std::clamp(m_opacity * 255.0f, 0.0f, 255.0f);
    const ImU32 idleTint = IM_COL32(225, 225, 225, alpha);
    const ImU32 pressedTint = IM_COL32(255, 255, 255, alpha);

    // Draws a sprite so that the control itself (without the soft glow around it) is bodyWidth wide
    const auto drawSprite = [&](const touch_atlas::Rect &r, ImVec2 center, float bodyWidth, bool pressed) {
        const float factor = bodyWidth / std::max(1.0f, (float)r.bodyW) * (pressed ? 0.94f : 1.0f);
        const float w = r.w * factor;
        const float h = r.h * factor;
        const ImVec2 p0{center.x - w * 0.5f, center.y - h * 0.5f};
        const ImVec2 p1{p0.x + w, p0.y + h};
        const ImVec2 uv0{(float)r.x / touch_atlas::kWidth, (float)r.y / touch_atlas::kHeight};
        const ImVec2 uv1{(float)(r.x + r.w) / touch_atlas::kWidth, (float)(r.y + r.h) / touch_atlas::kHeight};
        drawList->AddImage(*atlas, p0, p1, uv0, uv1, pressed ? pressedTint : idleTint);
    };

    if (atlas) {
        const bool dpadSelected = m_editing && m_selected == ElDPad;
        if (dpadSelected) {
            drawList->AddCircleFilled(m_layout.dpadCenter, m_layout.dpadRadius * 1.08f, selectedFill, 48);
            drawList->AddCircle(m_layout.dpadCenter, m_layout.dpadRadius * 1.08f, selectedOutline, 48, 3.0f);
        }
        // The D-pad stays in place; the arms held down look pushed in: each is drawn again over itself, a little smaller
        // and darker, so that it sits inside its rim
        {
            const touch_atlas::Rect &r = touch_atlas::kDpad;
            const float factor = m_layout.dpadRadius * 2.08f / std::max(1.0f, (float)r.bodyW);
            const float hw = r.w * factor * 0.5f;
            const float hh = r.h * factor * 0.5f;
            const ImVec2 c = m_layout.dpadCenter;
            const float u0 = (float)r.x / touch_atlas::kWidth;
            const float v0 = (float)r.y / touch_atlas::kHeight;
            const float u1 = (float)(r.x + r.w) / touch_atlas::kWidth;
            const float v1 = (float)(r.y + r.h) / touch_atlas::kHeight;
            drawList->AddImage(*atlas, {c.x - hw, c.y - hh}, {c.x + hw, c.y + hh}, {u0, v0}, {u1, v1}, idleTint);

            const ImU32 pushedTint = IM_COL32(150, 150, 150, alpha);
            for (int arm : {Up, Down, Left, Right}) {
                if (!m_state[arm]) {
                    continue;
                }
                // The arm's square on screen and the part of the sprite drawn there
                const ImVec2 ctr = m_layout.centers[arm];
                const ImVec2 hs = m_layout.halfSizes[arm];
                const ImVec2 p0{ctr.x - hs.x, ctr.y - hs.y};
                const ImVec2 p1{ctr.x + hs.x, ctr.y + hs.y};
                auto u = [&](float x) { return u0 + (u1 - u0) * (x - (c.x - hw)) / (2.0f * hw); };
                auto v = [&](float y) { return v0 + (v1 - v0) * (y - (c.y - hh)) / (2.0f * hh); };
                // Drawn 88% as large, nudged a little towards the middle of the pad, like a key pressed down
                const float k = 0.88f;
                const ImVec2 q{ctr.x + (c.x - ctr.x) * 0.04f, ctr.y + (c.y - ctr.y) * 0.04f};
                drawList->AddImage(*atlas, {q.x - hs.x * k, q.y - hs.y * k}, {q.x + hs.x * k, q.y + hs.y * k},
                                   {u(p0.x), v(p0.y)}, {u(p1.x), v(p1.y)}, pushedTint);
            }
        }

        const touch_atlas::Rect *sprites[_Count] = {};
        sprites[A] = &touch_atlas::kA;
        sprites[B] = &touch_atlas::kB;
        sprites[C] = &touch_atlas::kC;
        sprites[X] = &touch_atlas::kX;
        sprites[Y] = &touch_atlas::kY;
        sprites[Z] = &touch_atlas::kZ;
        sprites[L] = &touch_atlas::kL;
        sprites[R] = &touch_atlas::kR;
        sprites[Start] = &touch_atlas::kStart;
        sprites[Menu] = &touch_atlas::kMode;

        for (int c = A; c < _Count; ++c) {
            const ImVec2 ctr = m_layout.centers[c];
            const ImVec2 hs = m_layout.halfSizes[c];
            if (m_editing && c >= L && m_selected == c - L + ElL) {
                const ImVec2 pad{hs.x * 0.04f, hs.y * 0.15f};
                drawList->AddRectFilled({ctr.x - hs.x - pad.x, ctr.y - hs.y - pad.y},
                                        {ctr.x + hs.x + pad.x, ctr.y + hs.y + pad.y}, selectedFill, hs.y);
                drawList->AddRect({ctr.x - hs.x - pad.x, ctr.y - hs.y - pad.y},
                                  {ctr.x + hs.x + pad.x, ctr.y + hs.y + pad.y}, selectedOutline, hs.y, 0, 3.0f);
            }
            drawSprite(*sprites[c], ctr, hs.x * 2.0f, m_state[c]);
        }
        return;
    }

    // No artwork available: plain shapes
    const float scaleAlpha = m_opacity / 0.9f;
    const auto a = [&](int v) { return (int)std::clamp(v * scaleAlpha, 0.0f, 255.0f); };
    const ImU32 idle = IM_COL32(255, 255, 255, a(70));
    const ImU32 active = IM_COL32(255, 255, 255, a(150));
    const ImU32 outline = IM_COL32(255, 255, 255, a(140));
    const ImU32 text = IM_COL32(255, 255, 255, a(200));

    const bool dpadSelected = m_editing && m_selected == ElDPad;
    for (int c : {Up, Down, Left, Right}) {
        const ImVec2 ctr = m_layout.centers[c];
        const ImVec2 hs = m_layout.halfSizes[c];
        drawList->AddRectFilled({ctr.x - hs.x, ctr.y - hs.y}, {ctr.x + hs.x, ctr.y + hs.y},
                                dpadSelected ? selectedOutline : (m_state[c] ? active : idle), hs.x * 0.3f);
        drawList->AddRect({ctr.x - hs.x, ctr.y - hs.y}, {ctr.x + hs.x, ctr.y + hs.y},
                          dpadSelected ? selectedOutline : outline, hs.x * 0.3f);
    }

    for (int c = A; c < _Count; ++c) {
        const ImVec2 ctr = m_layout.centers[c];
        const ImVec2 hs = m_layout.halfSizes[c];
        const bool selected = m_editing && c >= L && m_selected == c - L + ElL;
        const ImU32 fill = selected ? selectedOutline : (m_state[c] ? active : idle);
        const ImU32 line = selected ? selectedOutline : outline;
        if (hs.x == hs.y) {
            drawList->AddCircleFilled(ctr, hs.x, fill, 32);
            drawList->AddCircle(ctr, hs.x, line, 32, 2.0f);
        } else {
            drawList->AddRectFilled({ctr.x - hs.x, ctr.y - hs.y}, {ctr.x + hs.x, ctr.y + hs.y}, fill, hs.y);
            drawList->AddRect({ctr.x - hs.x, ctr.y - hs.y}, {ctr.x + hs.x, ctr.y + hs.y}, line, hs.y, 0, 2.0f);
        }
        const ImVec2 textSize = ImGui::CalcTextSize(kLabels[c]);
        drawList->AddText({ctr.x - textSize.x * 0.5f, ctr.y - textSize.y * 0.5f}, text, kLabels[c]);
    }
}

} // namespace app::input
