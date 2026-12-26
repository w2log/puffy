#pragma once

#include "device/peak_pro.h"
#include "ipc/pipe.h"

#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace puffy {

class PluginLink {
public:
    struct Command {
        std::string type;
        int slot = -1;
        float fahrenheit = 0;
    };

    using CommandHandler = std::function<void(const Command&)>;

    struct DeckInfo {
        bool known = false;
        std::string streamDeckVersion;
        std::string pluginVersion;
        std::vector<std::string> devices;
    };

    ~PluginLink();

    void start(CommandHandler onCommand);
    void stop();

    void sendState(const PeakSnapshot& snapshot, bool busy);
    void sendError(const std::string& message);
    bool isConnected();
    DeckInfo deckInfo();

private:
    void send(const std::string& line);
    void handle(const std::string& line);
    void serve();

    CommandHandler onCommand_;
    HANDLE cancel_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::shared_ptr<ipc::Channel> channel_;
    std::string lastState_;
    DeckInfo deckInfo_;
};

// Temperatures in °F, as on the keys.
std::string stateJson(const PeakSnapshot& snapshot, bool busy);

}  // namespace puffy
