#pragma once

#include "protocol/bytes.h"
#include "transfer/transfer.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>

// Bluetooth LE to the iPhone app while one of its transfer screens is open. No pairing. Calls block,
// so make them from a worker thread in a multithreaded apartment.
namespace puffy::transfer {

// Empty once the time is up or `cancelled` is set. Throws BluetoothError when Bluetooth is off or missing.
std::optional<uint64_t> findPhone(
    std::chrono::milliseconds limit, const std::atomic<bool>& cancelled, Direction direction = Direction::toPC);

class PhoneLink {
public:
    using PieceHandler = std::function<void(const Bytes& piece)>;
    using DropHandler = std::function<void()>;

    PhoneLink();
    ~PhoneLink();

    void open(uint64_t address, PieceHandler onPiece, DropHandler onDrop, Direction direction = Direction::toPC);
    void send(const Bytes& message);
    void close();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace puffy::transfer
