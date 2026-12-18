#include "ipc/pipe.h"

#include <sddl.h>
#include <shlobj.h>

#include <memory>
#include <vector>

namespace puffy::ipc {

namespace {

std::wstring userSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    std::wstring result;
    if (GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        LPWSTR text = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) {
            result = text;
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return result;
}

/// Waits for an overlapped operation, or gives up when `cancel` is signaled.
bool finish(HANDLE handle, OVERLAPPED& overlapped, HANDLE cancel, DWORD* transferred) {
    HANDLE events[2] = {overlapped.hEvent, cancel};
    const DWORD count = cancel ? 2 : 1;
    const DWORD result = WaitForMultipleObjects(count, events, FALSE, INFINITE);
    if (result != WAIT_OBJECT_0) {
        CancelIoEx(handle, &overlapped);
        GetOverlappedResult(handle, &overlapped, transferred, TRUE);
        return false;
    }
    return GetOverlappedResult(handle, &overlapped, transferred, FALSE) != FALSE;
}

}  // namespace

std::wstring pipeName() { return L"\\\\.\\pipe\\puffy-companion-" + userSid(); }

std::wstring dataFolder() {
    PWSTR folder = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder))) path = folder;
    CoTaskMemFree(folder);
    return path + L"\\Puffy";
}

Channel::Channel(HANDLE pipe) : pipe_(pipe), readEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

Channel::~Channel() {
    CancelIoEx(pipe_, nullptr);
    CloseHandle(pipe_);
    CloseHandle(readEvent_);
}

bool Channel::readLine(std::string& line, HANDLE cancel) {
    while (true) {
        if (const auto end = buffer_.find('\n'); end != std::string::npos) {
            line = buffer_.substr(0, end);
            buffer_.erase(0, end + 1);
            return true;
        }
        // A line that never ends isn't from Puffy.
        if (buffer_.size() > 1 << 20) return false;
        char chunk[4096];
        OVERLAPPED overlapped{};
        overlapped.hEvent = readEvent_;
        ResetEvent(readEvent_);
        DWORD read = 0;
        if (!ReadFile(pipe_, chunk, sizeof(chunk), &read, &overlapped)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (!finish(pipe_, overlapped, cancel, &read)) return false;
        } else if (!GetOverlappedResult(pipe_, &overlapped, &read, FALSE)) {
            return false;
        }
        if (read == 0) continue;
        buffer_.append(chunk, read);
    }
}

bool Channel::writeLine(const std::string& line) {
    std::lock_guard lock(writeMutex_);
    const std::string data = line + "\n";
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    bool ok = WriteFile(pipe_, data.data(), static_cast<DWORD>(data.size()), &written, &overlapped) != FALSE;
    if (!ok && GetLastError() == ERROR_IO_PENDING) ok = finish(pipe_, overlapped, nullptr, &written);
    CloseHandle(overlapped.hEvent);
    return ok && written == data.size();
}

std::unique_ptr<Channel> acceptClient(HANDLE cancel, const std::wstring& name) {
    // Only this user may open it.
    const std::wstring sddl = L"D:P(A;;GA;;;" + userSid() + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        return nullptr;
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    HANDLE pipe = CreateNamedPipeW(
        name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES,
        64 * 1024, 64 * 1024, 0, &attributes);
    LocalFree(descriptor);
    if (pipe == INVALID_HANDLE_VALUE) return nullptr;

    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool connected = ConnectNamedPipe(pipe, &overlapped) != FALSE;
    if (!connected) {
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            connected = true;
        } else if (error == ERROR_IO_PENDING) {
            DWORD ignored = 0;
            connected = finish(pipe, overlapped, cancel, &ignored);
        }
    }
    CloseHandle(overlapped.hEvent);
    if (!connected) {
        CloseHandle(pipe);
        return nullptr;
    }
    return std::make_unique<Channel>(pipe);
}

std::unique_ptr<Channel> connectToCompanion(const std::wstring& name) {
    HANDLE pipe = CreateFileW(
        name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return nullptr;
    return std::make_unique<Channel>(pipe);
}

}  // namespace puffy::ipc
