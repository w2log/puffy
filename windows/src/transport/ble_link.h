#pragma once

#include "transport/link.h"

#include <chrono>
#include <memory>
#include <stdexcept>

// Calls block. Make them from a worker thread in a multithreaded apartment, never the UI thread.
namespace puffy {

class BluetoothError : public std::runtime_error {
public:
    enum class Kind {
        unavailable,
        poweredOff,
        deviceNotFound,
        notAPeakPro,
        firmwareTooOld,
        pairingRefused,
        messageTooLong,
        disconnected,
    };

    BluetoothError(Kind kind, std::string message);

    Kind kind;
};

struct DiscoveredPeak {
    uint64_t address = 0;
    std::string name;
    int16_t rssi = 0;
};

// Includes Peaks that Windows has paired or connected, with an RSSI of 0, since those don't advertise.
std::vector<DiscoveredPeak> scanForPeaks(std::chrono::milliseconds duration);

std::string formatAddress(uint64_t address);
std::optional<uint64_t> parseAddress(std::string_view text);

class BleLink : public Link {
public:
    using StepHandler = std::function<void(const char* step)>;

    explicit BleLink(uint64_t address, StepHandler onStep = {});
    ~BleLink() override;

    void open(ReplyHandler onReply, DropHandler onDrop) override;
    void send(const Bytes& frame) override;
    void close() override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace puffy
