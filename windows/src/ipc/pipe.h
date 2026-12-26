#pragma once

#include <windows.h>

#include <memory>
#include <mutex>
#include <optional>
#include <string>

// A named pipe between the companion and the Stream Deck plugin, one JSON message per line. Only the
// current Windows user can open it.
namespace puffy::ipc {

std::wstring pipeName();

class Channel {
public:
    explicit Channel(HANDLE pipe);
    ~Channel();

    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    // False once the other side is gone or `cancel` is signaled.
    bool readLine(std::string& line, HANDLE cancel);
    // Safe from any thread.
    bool writeLine(const std::string& line);

private:
    HANDLE pipe_;
    HANDLE readEvent_;
    std::string buffer_;
    std::mutex writeMutex_;
};

// Tests pass their own `name` so they don't meet a running companion.
std::unique_ptr<Channel> acceptClient(HANDLE cancel, const std::wstring& name = pipeName());

std::unique_ptr<Channel> connectToCompanion(const std::wstring& name = pipeName());

std::wstring dataFolder();

}  // namespace puffy::ipc
