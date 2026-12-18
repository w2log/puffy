#pragma once

#include "device/peak_pro.h"
#include "ipc/pipe.h"

#include <functional>
#include <thread>

/// Serves the Stream Deck plugin over the local pipe: sends it every change, runs its commands.
namespace puffy {

class PluginLink {
public:
    struct Command {
        std::string type;
        int slot = -1;
        /// For a cleaning.
        float fahrenheit = 0;
    };

    using CommandHandler = std::function<void(const Command&)>;

    ~PluginLink();

    void start(CommandHandler onCommand);
    void stop();

    void sendState(const PeakSnapshot& snapshot, bool busy);
    void sendError(const std::string& message);
    bool isConnected();

private:
    void send(const std::string& line);
    void serve();

    CommandHandler onCommand_;
    HANDLE cancel_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::shared_ptr<ipc::Channel> channel_;
    std::string lastState_;
};

/// The state as the plugin reads it. Temperatures in °F, as on the keys.
std::string stateJson(const PeakSnapshot& snapshot, bool busy);

}  // namespace puffy
