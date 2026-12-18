#pragma once

#include "protocol/field.h"
#include "protocol/lorax.h"
#include "transport/link.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>

namespace puffy {

class LoraxError : public std::runtime_error {
public:
    enum class Kind {
        readOnly,
        notConnected,
        timedOut,
        /// Error code from the device, e.g. for a path its firmware lacks.
        status,
        unreadableValue,
        /// Dropped from the queue by an urgent command.
        superseded,
    };

    explicit LoraxError(Kind kind, uint8_t status = 0, std::string detail = {});

    Kind kind;
    uint8_t status;
    std::string detail;
};

/// Sends one request at a time. Port of PuffyKit's LoraxClient.swift.
///
/// Calls block until the reply arrives. Any thread may call; requests are taken in order,
/// except that urgent ones go first and cancel everything else that's waiting, so a stop
/// never queues behind other traffic and nothing runs after it.
class LoraxClient {
public:
    explicit LoraxClient(
        Link& link, std::chrono::milliseconds timeout = std::chrono::seconds(2), bool readOnly = false);
    ~LoraxClient();

    LoraxClient(const LoraxClient&) = delete;
    LoraxClient& operator=(const LoraxClient&) = delete;

    /// Opens the link and unlocks the device.
    void connect();
    void disconnect();
    bool isConnected();

    template <class T>
    T read(const Field<T>& field, bool urgent = false) {
        const auto data = request(lorax::Opcode::readShort, lorax::readPayload(field.path, maxPayload()), urgent);
        auto value = field.decode(data);
        if (!value) throw LoraxError(LoraxError::Kind::unreadableValue, 0, field.path);
        return std::move(*value);
    }

    /// Nil when the firmware doesn't have the value or stores it differently.
    template <class T>
    std::optional<T> readIfAvailable(const Field<T>& field) {
        try {
            return read(field);
        } catch (const LoraxError& error) {
            if (error.kind == LoraxError::Kind::status || error.kind == LoraxError::Kind::unreadableValue) {
                return std::nullopt;
            }
            throw;
        }
    }

    template <class T>
    void write(const Field<T>& field, const T& value, bool urgent = false) {
        if (readOnly_) throw LoraxError(LoraxError::Kind::readOnly);
        request(lorax::Opcode::writeShort, lorax::writePayload(field.path, field.encode(value)), urgent);
    }

    /// Values longer than one packet, read in parts.
    std::optional<Bytes> readAllIfAvailable(const Field<Bytes>& field, size_t longest = 1024);
    void writeAll(const Field<Bytes>& field, const Bytes& value);

    uint16_t maxPayload();

private:
    struct Waiter {
        bool go = false;
        std::optional<LoraxError::Kind> error;
    };

    struct Pending {
        uint16_t sequence = 0;
        bool finished = false;
        Bytes data;
        std::optional<LoraxError> error;
    };

    void unlock();
    Bytes request(lorax::Opcode opcode, const Bytes& payload = {}, bool urgent = false);
    Bytes exchange(std::unique_lock<std::mutex>& lock, lorax::Opcode opcode, const Bytes& payload);
    void takeTurn(std::unique_lock<std::mutex>& lock, bool urgent);
    void endTurn();
    void receive(int connection, const Bytes& bytes);
    void linkDropped(int connection);
    void dropLocked(int connection);

    Link& link_;
    const std::chrono::milliseconds timeout_;
    const bool readOnly_;

    std::mutex mutex_;
    std::condition_variable changed_;
    int connection_ = 0;
    bool isOpen_ = false;
    uint16_t sequence_ = 0;
    std::optional<Pending> pending_;
    bool busy_ = false;
    std::deque<Waiter*> urgentQueue_;
    std::deque<Waiter*> queue_;
    uint16_t maxPayload_ = 128;
};

}  // namespace puffy
