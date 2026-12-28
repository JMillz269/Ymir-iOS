#pragma once

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_video.h>

#include <chrono>
#include <filesystem>

namespace util::ios {

/// @brief Retrieves the app's Documents directory.
///
/// This is the directory exposed in the Files app (under "On My iPhone" > "Ymir"), and is where the profile lives.
std::filesystem::path GetDocumentsPath();

/// @brief Shows a file dialog backed by the system document picker, mimicking SDL_ShowFileDialogWithProperties.
///
/// Opened files are copied into <Documents>/games so that they stay accessible after the app restarts. SDL's own file
/// dialogs are not implemented on iOS.
///
/// Save file dialogs don't exist on iOS; they resolve immediately to <Documents>/exports/<default file name> and folder
/// dialogs resolve to <Documents>/exports, both reachable from the Files app.
///
/// @param[in] window the window to present from
/// @param[in] type the type of dialog
/// @param[in] allowMany whether multiple files can be selected (open file dialogs only)
/// @param[in] location default location; only its file name is used for save dialogs
/// @param[in] userdata user pointer passed to the callback
/// @param[in] callback the callback invoked with the selected paths, or an empty list if cancelled
void ShowFileDialog(SDL_Window *window, SDL_FileDialogType type, bool allowMany, const char *location, void *userdata,
                    SDL_DialogFileCallback callback);

/// @brief Registers the window that hosts the emulator view so that the native UI can be presented on top of it.
void AttachGameWindow(SDL_Window *window);

/// @brief Presents the native game library and settings (full screen) over the emulator view.
void ShowLauncher();

/// @brief Presents the native in-game menu (sheet) over the emulator view.
void ShowGameMenu();

/// @brief Opens the in-game menu, or closes it if it is already open.
void ToggleGameMenu();

/// @brief Runs the main run loop for the given time, so that UIKit can handle touches and animations.
void PumpNativeUI(double seconds);

/// @brief Sleeps in the main run loop, which hands touches to UIKit the moment they come, until something has been
/// handled in it, `WakeMainRunLoop` is called or the time is reached. The main thread uses no processor time meanwhile.
/// Call on the main thread, in a loop that checks what is being waited for.
void WaitInRunLoop(std::chrono::steady_clock::time_point until);

/// @brief Ends the wait of the main thread in `WaitInRunLoop`, or the next one if it isn't waiting. Can be called on any
/// thread.
void WakeMainRunLoop();

/// @brief Releases the Objective-C objects handed out while it exists. A thread that never returns to a run loop would
/// otherwise keep the temporary objects of the system frameworks (Metal's command buffers and encoders, for example)
/// for as long as it runs.
class AutoreleasePool {
public:
    AutoreleasePool();
    ~AutoreleasePool();

    AutoreleasePool(const AutoreleasePool &) = delete;
    AutoreleasePool &operator=(const AutoreleasePool &) = delete;

private:
    void *m_pool;
};

/// @brief Plays a short tap on the Taptic Engine, for the on-screen controls. Does nothing on devices without one and
/// while System Haptics is off in the device's settings.
/// @param[in] intensity how strong the tap is, from 0 to 1
void PlayTapHaptic(float intensity);

/// @brief Whether any native UI is currently covering the emulator view.
bool IsNativeUIVisible();

} // namespace util::ios
