#include "transport/lorax_client.h"

#include <algorithm>

namespace puffy {

namespace {

const char* describe(LoraxError::Kind kind) {
    switch (kind) {
    case LoraxError::Kind::readOnly: return "The connection is read-only.";
    case LoraxError::Kind::notConnected: return "The Peak Pro isn't connected.";
    case LoraxError::Kind::timedOut: return "The Peak Pro didn't answer in time.";
    case LoraxError::Kind::status: return "The Peak Pro refused the request.";
    case LoraxError::Kind::unreadableValue: return "The Peak Pro sent a value that couldn't be read.";
    case LoraxError::Kind::superseded: return "Cancelled by a more urgent command.";
    }
    return "Lorax error.";
}

/// Has to fit into one Bluetooth packet. Longer messages get no reply.
constexpr size_t readPart = 96;
constexpr size_t writePart = 80;

}  // namespace

LoraxError::LoraxError(Kind kind, uint8_t status, std::string detail)
    : std::runtime_error(detail.empty() ? describe(kind) : std::string(describe(kind)) + " (" + detail + ")"),
      kind(kind),
      status(status),
      detail(std::move(detail)) {}

LoraxClient::LoraxClient(Link& link, std::chrono::milliseconds timeout, bool readOnly)
    : link_(link), timeout_(timeout), readOnly_(readOnly) {}

LoraxClient::~LoraxClient() { disconnect(); }

// MARK: Connection

void LoraxClient::connect() {
    disconnect();
    int current = 0;
    {
        std::lock_guard lock(mutex_);
        current = ++connection_;
        isOpen_ = true;
    }
    try {
        link_.open(
            [this, current](const Bytes& bytes) { receive(current, bytes); },
            [this, current] { linkDropped(current); });
        {
            std::lock_guard lock(mutex_);
            // Dropped while opening.
            if (!isOpen_ || connection_ != current) throw LoraxError(LoraxError::Kind::notConnected);
        }
        unlock();
    } catch (...) {
        disconnect();
        throw;
    }
}

void LoraxClient::disconnect() {
    {
        std::lock_guard lock(mutex_);
        dropLocked(connection_);
    }
    // Also while opening, so cancelling ends an attempt in progress.
    link_.close();
}

bool LoraxClient::isConnected() {
    std::lock_guard lock(mutex_);
    return isOpen_;
}

uint16_t LoraxClient::maxPayload() {
    std::lock_guard lock(mutex_);
    return maxPayload_;
}

void LoraxClient::unlock() {
    const auto limits = request(lorax::Opcode::getLimits);
    if (const auto size = readLittleEndian<uint16_t>(limits); size && *size > 0) {
        std::lock_guard lock(mutex_);
        maxPayload_ = *size;
    }
    const auto seed = request(lorax::Opcode::getAccessSeed);
    if (seed.size() < 16) throw LoraxError(LoraxError::Kind::unreadableValue, 0, "access seed");
    request(lorax::Opcode::unlockAccess, lorax::unlockToken(seed));
}

void LoraxClient::linkDropped(int connection) {
    std::lock_guard lock(mutex_);
    dropLocked(connection);
}

void LoraxClient::dropLocked(int connection) {
    if (connection != connection_ || !isOpen_) return;
    isOpen_ = false;
    if (pending_ && !pending_->finished) {
        pending_->finished = true;
        pending_->error = LoraxError(LoraxError::Kind::notConnected);
    }
    for (auto* waiter : urgentQueue_) waiter->error = LoraxError::Kind::notConnected;
    for (auto* waiter : queue_) waiter->error = LoraxError::Kind::notConnected;
    urgentQueue_.clear();
    queue_.clear();
    changed_.notify_all();
}

// MARK: Long values

std::optional<Bytes> LoraxClient::readAllIfAvailable(const Field<Bytes>& field, size_t longest) {
    Bytes value;
    while (value.size() < longest) {
        const auto payload =
            lorax::readPayload(field.path, static_cast<uint16_t>(readPart), static_cast<uint16_t>(value.size()));
        try {
            const auto part = request(lorax::Opcode::readShort, payload);
            append(value, part);
            if (part.size() < readPart) break;
        } catch (const LoraxError& error) {
            if (error.kind != LoraxError::Kind::status) throw;
            // Some firmware returns an error at the end.
            if (value.empty()) return std::nullopt;
            break;
        }
    }
    if (value.empty()) return std::nullopt;
    return value;
}

void LoraxClient::writeAll(const Field<Bytes>& field, const Bytes& value) {
    if (readOnly_) throw LoraxError(LoraxError::Kind::readOnly);
    for (size_t start = 0; start < value.size(); start += writePart) {
        const auto end = std::min(start + writePart, value.size());
        const Bytes part(
            value.begin() + static_cast<std::ptrdiff_t>(start), value.begin() + static_cast<std::ptrdiff_t>(end));
        auto payload = [&](bool replacing) {
            return lorax::writePayload(field.path, part, static_cast<uint16_t>(start), replacing);
        };
        try {
            request(lorax::Opcode::writeShort, payload(start == 0));
        } catch (const LoraxError& error) {
            if (error.kind != LoraxError::Kind::status || start != 0) throw;
            // Fixed-size values can't be replaced, only overwritten.
            request(lorax::Opcode::writeShort, payload(false));
        }
    }
}

// MARK: Requests

Bytes LoraxClient::request(lorax::Opcode opcode, const Bytes& payload, bool urgent) {
    std::unique_lock lock(mutex_);
    takeTurn(lock, urgent);
    try {
        auto reply = exchange(lock, opcode, payload);
        endTurn();
        return reply;
    } catch (...) {
        endTurn();
        throw;
    }
}

/// Holds the lock again whenever it returns or throws.
Bytes LoraxClient::exchange(std::unique_lock<std::mutex>& lock, lorax::Opcode opcode, const Bytes& payload) {
    if (!isOpen_) throw LoraxError(LoraxError::Kind::notConnected);

    sequence_ = sequence_ == 0xffff ? 1 : static_cast<uint16_t>(sequence_ + 1);
    const uint16_t id = sequence_;
    const auto frame = lorax::frame(id, opcode, payload);
    pending_ = Pending{id};

    lock.unlock();
    try {
        link_.send(frame);
    } catch (const std::exception& error) {
        lock.lock();
        pending_.reset();
        // Callers only need to handle Lorax errors.
        if (const auto* lorax = dynamic_cast<const LoraxError*>(&error)) throw *lorax;
        throw LoraxError(LoraxError::Kind::notConnected, 0, error.what());
    }
    lock.lock();

    const bool answered = changed_.wait_for(lock, timeout_, [&] { return pending_ && pending_->finished; });
    auto done = std::move(pending_);
    pending_.reset();
    if (!answered || !done) throw LoraxError(LoraxError::Kind::timedOut);
    if (done->error) throw *done->error;
    return std::move(done->data);
}

void LoraxClient::takeTurn(std::unique_lock<std::mutex>& lock, bool urgent) {
    if (urgent) {
        for (auto* waiter : queue_) waiter->error = LoraxError::Kind::superseded;
        queue_.clear();
        changed_.notify_all();
    }
    if (!busy_) {
        busy_ = true;
        return;
    }
    // The turn is handed over directly, so `busy_` stays true.
    Waiter waiter;
    (urgent ? urgentQueue_ : queue_).push_back(&waiter);
    changed_.wait(lock, [&] { return waiter.go || waiter.error.has_value(); });
    if (waiter.error) throw LoraxError(*waiter.error);
}

void LoraxClient::endTurn() {
    if (!urgentQueue_.empty()) {
        urgentQueue_.front()->go = true;
        urgentQueue_.pop_front();
    } else if (!queue_.empty()) {
        queue_.front()->go = true;
        queue_.pop_front();
    } else {
        busy_ = false;
    }
    changed_.notify_all();
}

void LoraxClient::receive(int connection, const Bytes& bytes) {
    const auto reply = lorax::parseReply(bytes);
    std::lock_guard lock(mutex_);
    if (!reply || connection != connection_ || !pending_ || pending_->finished) return;
    if (reply->sequence != pending_->sequence) return;
    pending_->finished = true;
    if (reply->status == 0) {
        pending_->data = reply->data;
    } else {
        pending_->error = LoraxError(LoraxError::Kind::status, reply->status);
    }
    changed_.notify_all();
}

}  // namespace puffy
