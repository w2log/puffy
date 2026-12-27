// Installs Puffy Companion for the current user, no administrator rights needed. The companion and
// the Stream Deck plugin are inside as resources.

#include "system.h"
#include "version.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <filesystem>
#include <string>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using namespace puffy;

namespace {

constexpr int companionResource = 101;
constexpr int pluginResource = 102;
constexpr const wchar_t* pluginFile = L"dev.puffy.peak.streamDeckPlugin";
constexpr const wchar_t* title = L"Puffy Companion Setup";

struct Payload {
    const void* data = nullptr;
    DWORD size = 0;
};

Payload payload(int id) {
    HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!found) return {};
    HGLOBAL loaded = LoadResource(nullptr, found);
    if (!loaded) return {};
    return {LockResource(loaded), SizeofResource(nullptr, found)};
}

// Writes beside the file, then swaps it in, so a failed write never leaves half a file.
bool write(const std::filesystem::path& path, const Payload& data) {
    if (!data.data) return false;
    const auto temporary = path.wstring() + L".new";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, data.data, data.size, &written, nullptr) && written == data.size && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

HICON icon(int size) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0));
}

void fail(const std::wstring& message) {
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    dialog.pszWindowTitle = title;
    dialog.pszMainIcon = TD_ERROR_ICON;
    dialog.pszMainInstruction = L"Puffy Companion wasn't installed";
    dialog.pszContent = message.c_str();
    TaskDialogIndirect(&dialog, nullptr, nullptr, nullptr);
}

// Started by Puffy itself, which has already asked or found a quiet moment. No dialogs, and choices like
// starting with Windows stay as they are.
int update(bool showWindow) {
    const auto folder = system::installFolder();
    const auto exe = folder / system::exeName;
    const auto companion = payload(companionResource);
    const auto plugin = payload(pluginResource);
    std::error_code error;
    if (!std::filesystem::exists(exe, error)) return 1;
    system::closeRunningCopy(15000);
    // Windows doesn't replace a program that's still closing.
    bool written = false;
    for (int attempt = 0; attempt < 60 && !written; ++attempt) {
        if (attempt > 0) Sleep(500);
        written = write(exe, companion);
    }
    if (written) {
        write(folder / pluginFile, plugin);
        system::registerUninstall(folder, PUFFY_VERSION_WIDE, (companion.size + plugin.size) / 1024 + 1);
    }
    // The old copy, if it couldn't be replaced.
    ShellExecuteW(nullptr, L"open", exe.c_str(), showWindow ? nullptr : L"--background", folder.c_str(), SW_SHOWNORMAL);
    return written ? 0 : 1;
}

std::wstring heading() {
    const auto installed = system::installedVersion();
    if (installed.empty()) return L"Install Puffy Companion";
    if (installed == PUFFY_VERSION_WIDE) return L"Reinstall Puffy Companion " PUFFY_VERSION_WIDE;
    return L"Update Puffy Companion from " + installed + L" to " PUFFY_VERSION_WIDE;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const std::wstring_view arguments = commandLine ? commandLine : L"";
    if (arguments.find(L"--update") != std::wstring_view::npos) return update(arguments.find(L"--show") != std::wstring_view::npos);
    const auto folder = system::installFolder();
    const auto exe = folder / system::exeName;

    const auto instruction = heading();
    const std::wstring content =
        L"Controls your Peak Pro from this PC and sets up Puffy for Stream Deck.\n\n"
        L"Installs for you only, without administrator rights, in:\n" + folder.wstring();
    const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Install"}};
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.hInstance = instance;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_HICON_MAIN | TDF_VERIFICATION_FLAG_CHECKED;
    dialog.hMainIcon = icon(48);
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pButtons = buttons;
    dialog.cButtons = 1;
    dialog.nDefaultButton = IDOK;
    dialog.pszWindowTitle = title;
    dialog.pszMainInstruction = instruction.c_str();
    dialog.pszContent = content.c_str();
    dialog.pszVerificationText = L"Start Puffy Companion when Windows starts";
    dialog.pszFooter = L"Version " PUFFY_VERSION_WIDE;
    int pressed = 0;
    BOOL startsWithWindows = TRUE;
    if (FAILED(TaskDialogIndirect(&dialog, &pressed, nullptr, &startsWithWindows)) || pressed != IDOK) return 1;

    if (!system::closeRunningCopy(15000)) {
        fail(L"Puffy Companion is still running. Quit it from its icon in the notification area, then run Setup again.");
        return 1;
    }
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) {
        fail(L"Setup couldn't make the folder " + folder.wstring() + L".");
        return 1;
    }
    const auto companion = payload(companionResource);
    const auto plugin = payload(pluginResource);
    if (!write(exe, companion) || !write(folder / pluginFile, plugin)) {
        fail(L"Setup couldn't write its files to " + folder.wstring() + L". Check that the disk has space, then try again.");
        return 1;
    }
    system::createShortcut(system::startMenuShortcut(), exe, L"Controls your Peak Pro and sets up Puffy for Stream Deck");
    system::registerUninstall(folder, PUFFY_VERSION_WIDE, (companion.size + plugin.size) / 1024 + 1);
    system::setStartsWithWindows(startsWithWindows != FALSE, exe);
    // An uninstall may have asked the plugin to remove itself.
    system::cancelPluginRemoval();

    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, folder.c_str(), SW_SHOWNORMAL);
    return 0;
}
