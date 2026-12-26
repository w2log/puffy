#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

namespace puffy::system {

inline constexpr const wchar_t* windowClass = L"PuffyCompanion";
inline constexpr const wchar_t* appName = L"Puffy Companion";
inline constexpr const wchar_t* exeName = L"puffy-companion.exe";
inline constexpr UINT showMessage = WM_APP + 10;
inline constexpr UINT quitMessage = WM_APP + 11;
inline constexpr UINT setupMessage = WM_APP + 12;

std::filesystem::path exePath();
// %LOCALAPPDATA%\Programs\Puffy Companion
std::filesystem::path installFolder();
std::filesystem::path startMenuShortcut();
bool isInstalledCopy();

bool startsWithWindows();
bool setStartsWithWindows(bool on, const std::filesystem::path& exe);

bool createShortcut(const std::filesystem::path& link, const std::filesystem::path& target, const std::wstring& description);
bool registerUninstall(const std::filesystem::path& folder, const std::wstring& version, DWORD sizeKilobytes);
void unregisterUninstall();
std::wstring installedVersion();

// %APPDATA%\Elgato\StreamDeck\Plugins\dev.puffy.peak.sdPlugin
std::filesystem::path streamDeckPluginFolder();
// While this file exists, a running Puffy plugin removes itself (see streamdeck/plugin.cpp).
std::filesystem::path pluginRemovalMarker();
// Stream Deck locks the files of a running plugin. In that case this leaves the marker and the plugin
// finishes the job once it exits. True when it's already gone.
bool removeStreamDeckPlugin();
void cancelPluginRemoval();

HWND runningWindow();
bool closeRunningCopy(DWORD timeoutMilliseconds);

}  // namespace puffy::system
