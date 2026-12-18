#pragma once

#include "protocol/field.h"
#include "protocol/models.h"
#include "transport/link.h"

#include <chrono>
#include <map>
#include <mutex>

namespace puffy {

/// Speaks real Lorax frames, for the demo mode and tests. Port of PuffyKit's SimulatedPeak.swift.
/// Time advances whenever it gets a request, so there's no timer.
class SimulatedPeak : public Link {
public:
    /// `speed` scales simulated time.
    explicit SimulatedPeak(double speed = 1);

    void open(ReplyHandler onReply, DropHandler onDrop) override;
    void send(const Bytes& frame) override;
    void close() override;

    // Test controls

    template <class T>
    void set(const Field<T>& field, const T& value) {
        std::lock_guard lock(mutex_);
        values_[field.path] = field.encode(value);
    }

    template <class T>
    std::optional<T> value(const Field<T>& field) {
        std::lock_guard lock(mutex_);
        const auto found = values_.find(field.path);
        return found == values_.end() ? std::nullopt : field.decode(found->second);
    }

    void setIgnoresStop(bool on);
    void setSilent(bool on);
    void setCelsius(float celsius);
    /// Firmware that won't heat below this, not even when the session target says so.
    void setMinimumTarget(float celsius);
    PeakState currentState();
    float currentTarget();
    float currentTotal();
    void dropConnection();

private:
    struct Answer {
        uint8_t status = 0;
        Bytes data;
    };

    Answer answer(uint8_t opcode, const Bytes& payload);
    std::optional<Bytes> read(const std::string& path);
    void write(const std::string& path, const Bytes& data);
    void perform(ModeCommand command);
    void enter(PeakState next, float seconds);
    void advance();
    void move(float seconds);
    float target() const;
    template <class T>
    std::optional<T> stored(const Field<T>& field) const;

    const double speed_;
    std::mutex mutex_;
    std::chrono::steady_clock::time_point lastStep_;
    std::map<std::string, Bytes> values_;
    ReplyHandler reply_;
    DropHandler drop_;
    Bytes seed_;
    bool unlocked_ = false;
    PeakState state_ = PeakState::idle;
    float celsius_;
    /// Session target before added heat.
    float base_ = 0;
    /// Like the real firmware, a single value with an upper limit.
    float offset_ = 0;
    float elapsed_ = 0;
    float total_ = 0;
    float addedTime_ = 0;
    bool ignoresStop_ = false;
    bool silent_ = false;
    float minimumTarget_ = 0;
    uint32_t random_ = 0x2545f491;
};

}  // namespace puffy
