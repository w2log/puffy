#include "system.h"

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace puffy::system {

namespace {

constexpr const wchar_t* runKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* uninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PuffyCompanion";

std::filesystem::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR folder = nullptr;
    std::filesystem::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &folder))) path = folder;
    CoTaskMemFree(folder);
    return path;
}

bool setString(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool setNumber(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

std::wstring quoted(const std::filesystem::path& path) { return L"\"" + path.wstring() + L"\""; }

}  // namespace

std::filesystem::path exePath() {
    std::wstring path(MAX_PATH, L'\0');
    while (true) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

std::filesystem::path installFolder() { return knownFolder(FOLDERID_UserProgramFiles) / appName; }

std::filesystem::path startMenuShortcut() { return knownFolder(FOLDERID_Programs) / (std::wstring(appName) + L".lnk"); }

bool isInstalledCopy() {
    std::error_code error;
    return std::filesystem::equivalent(exePath().parent_path(), installFolder(), error);
}

bool startsWithWindows() {
    wchar_t value[1024];
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, runKey, appName, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return false;
    // Only counts if it starts this copy.
    return std::wstring(value).find(exePath().wstring()) != std::wstring::npos;
}

bool setStartsWithWindows(bool on, const std::filesystem::path& exe) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, runKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = true;
    if (on) {
        ok = setString(key, appName, quoted(exe) + L" --background");
    } else {
        const LSTATUS status = RegDeleteValueW(key, appName);
        ok = status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
    }
    RegCloseKey(key);
    return ok;
}

bool createShortcut(const std::filesystem::path& link, const std::filesystem::path& target, const std::wstring& description) {
    const HRESULT started = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    IShellLinkW* shell = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell)))) {
        shell->SetPath(target.c_str());
        shell->SetWorkingDirectory(target.parent_path().c_str());
        shell->SetDescription(description.c_str());
        shell->SetIconLocation(target.c_str(), 0);
        IPersistFile* file = nullptr;
        if (SUCCEEDED(shell->QueryInterface(IID_PPV_ARGS(&file)))) {
            std::error_code ignored;
            std::filesystem::create_directories(link.parent_path(), ignored);
            ok = SUCCEEDED(file->Save(link.c_str(), TRUE));
            file->Release();
        }
        shell->Release();
    }
    if (SUCCEEDED(started)) CoUninitialize();
    return ok;
}

bool registerUninstall(const std::filesystem::path& folder, const std::wstring& version, DWORD sizeKilobytes) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, uninstallKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const auto exe = folder / exeName;
    bool ok = setString(key, L"DisplayName", appName);
    ok = ok && setString(key, L"DisplayVersion", version);
    ok = ok && setString(key, L"Publisher", L"Puffy");
    ok = ok && setString(key, L"DisplayIcon", exe.wstring());
    ok = ok && setString(key, L"InstallLocation", folder.wstring());
    ok = ok && setString(key, L"UninstallString", quoted(exe) + L" --uninstall");
    ok = ok && setNumber(key, L"NoModify", 1);
    ok = ok && setNumber(key, L"NoRepair", 1);
    ok = ok && setNumber(key, L"EstimatedSize", sizeKilobytes);
    RegCloseKey(key);
    return ok;
}

void unregisterUninstall() { RegDeleteKeyW(HKEY_CURRENT_USER, uninstallKey); }

std::wstring installedVersion() {
    wchar_t value[64];
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, uninstallKey, L"DisplayVersion", RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) {
        return {};
    }
    return value;
}

std::filesystem::path streamDeckPluginFolder() {
    return knownFolder(FOLDERID_RoamingAppData) / L"Elgato" / L"StreamDeck" / L"Plugins" / L"dev.puffy.peak.sdPlugin";
}

std::filesystem::path pluginRemovalMarker() { return knownFolder(FOLDERID_LocalAppData) / L"Puffy" / L"remove-plugin"; }

bool removeStreamDeckPlugin() {
    const auto folder = streamDeckPluginFolder();
    std::error_code error;
    if (!std::filesystem::exists(folder, error)) return true;
    std::filesystem::create_directories(pluginRemovalMarker().parent_path(), error);
    HANDLE marker = CreateFileW(pluginRemovalMarker().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
    // Whatever isn't in use goes now.
    std::filesystem::remove_all(folder, error);
    if (std::filesystem::exists(folder, error)) return false;
    cancelPluginRemoval();
    return true;
}

void cancelPluginRemoval() {
    std::error_code ignored;
    std::filesystem::remove(pluginRemovalMarker(), ignored);
}

HWND runningWindow() { return FindWindowW(windowClass, nullptr); }

bool closeRunningCopy(DWORD timeoutMilliseconds) {
    HWND window = runningWindow();
    if (!window) return true;
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, processId);
    PostMessageW(window, quitMessage, 0, 0);
    bool closed = true;
    if (process) {
        closed = WaitForSingleObject(process, timeoutMilliseconds) == WAIT_OBJECT_0;
        CloseHandle(process);
    } else {
        Sleep(1000);
        closed = runningWindow() == nullptr;
    }
    return closed;
}

}  // namespace puffy::system
