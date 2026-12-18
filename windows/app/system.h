#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

/// Windows plumbing shared by the companion and its installer: where it lives, starting with
/// Windows, the Start menu, Apps & features, and the running copy. Everything is per user.
namespace puffy::system {

inline constexpr const wchar_t* windowClass = L"PuffyCompanion";
inline constexpr const wchar_t* appName = L"Puffy Companion";
inline constexpr const wchar_t* exeName = L"puffy-companion.exe";
/// Sent to the running window.
inline constexpr UINT showMessage = WM_APP + 10;
inline constexpr UINT quitMessage = WM_APP + 11;
/// Shows the window on the Stream Deck setup screen.
inline constexpr UINT setupMessage = WM_APP + 12;

std::filesystem::path exePath();
/// %LOCALAPPDATA%\Programs\Puffy Companion
std::filesystem::path installFolder();
std::filesystem::path startMenuShortcut();
bool isInstalledCopy();

/// Starts hidden in the notification area when Windows starts.
bool startsWithWindows();
bool setStartsWithWindows(bool on, const std::filesystem::path& exe);

bool createShortcut(const std::filesystem::path& link, const std::filesystem::path& target, const std::wstring& description);
bool registerUninstall(const std::filesystem::path& folder, const std::wstring& version, DWORD sizeKilobytes);
void unregisterUninstall();
/// The installed version, from Apps & features. Empty when not installed.
std::wstring installedVersion();

/// Where Stream Deck keeps the Puffy plugin: %APPDATA%\Elgato\StreamDeck\Plugins\dev.puffy.peak.sdPlugin
std::filesystem::path streamDeckPluginFolder();
/// While this file exists, a running Puffy plugin removes itself (see streamdeck/plugin.cpp).
std::filesystem::path pluginRemovalMarker();
/// Removes the plugin from Stream Deck. If Stream Deck is running it, the plugin's own files are
/// locked, so this leaves the marker and the plugin finishes the job once it exits. True when it's
/// already gone.
bool removeStreamDeckPlugin();
/// Installing again keeps the plugin.
void cancelPluginRemoval();

HWND runningWindow();
/// Asks the running companion to quit and waits for it. True when none is left running.
bool closeRunningCopy(DWORD timeoutMilliseconds);

}  // namespace puffy::system
