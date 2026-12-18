#pragma once

#include <windows.h>

#include <memory>
#include <mutex>
#include <optional>
#include <string>

/// The local connection between the companion and the Stream Deck plugin: a named pipe that only
/// the current Windows user can open, carrying one JSON message per line.
namespace puffy::ipc {

/// Includes the user's SID, so each user on the PC gets their own.
std::wstring pipeName();

class Channel {
public:
    explicit Channel(HANDLE pipe);
    ~Channel();

    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    /// False once the other side is gone or `cancel` is signaled.
    bool readLine(std::string& line, HANDLE cancel);
    /// Safe from any thread. False once the other side is gone.
    bool writeLine(const std::string& line);

private:
    HANDLE pipe_;
    HANDLE readEvent_;
    std::string buffer_;
    std::mutex writeMutex_;
};

/// Waits for the plugin. Nil when `cancel` is signaled.
/// `name` is for tests, which must not meet a companion that's running.
std::unique_ptr<Channel> acceptClient(HANDLE cancel, const std::wstring& name = pipeName());

/// Nil when the companion isn't running.
std::unique_ptr<Channel> connectToCompanion(const std::wstring& name = pipeName());

/// Where the companion keeps its files: %LOCALAPPDATA%\Puffy.
std::wstring dataFolder();

}  // namespace puffy::ipc
