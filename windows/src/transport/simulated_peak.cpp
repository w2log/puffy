#include "transport/simulated_peak.h"

#include "protocol/lorax.h"
#include "protocol/peak_fields.h"

#include <algorithm>
#include <tuple>

namespace puffy {

namespace {
constexpr uint8_t denied = 1;
constexpr uint8_t notFound = 2;
constexpr uint8_t invalid = 22;
constexpr float roomCelsius = 24;
constexpr size_t longestMessage = 128;
constexpr float maximumOffset = 15.0f * 5 / 9;
}  // namespace

SimulatedPeak::SimulatedPeak(double speed) : speed_(speed), lastStep_(std::chrono::steady_clock::now()), celsius_(roomCelsius) {
    auto put = [this](const auto& field, const auto& value) { values_[field.path] = field.encode(value); };
    put(fields::apiVersion, uint32_t{46});
    put(fields::firmware, uint32_t{39});
    put(fields::firmwareBuild, std::string("simulated"));
    put(fields::serialNumber, std::string("SIMULATED"));
    put(fields::name, std::string("Demo Peak"));
    put(fields::chamber, static_cast<uint8_t>(Chamber::classic));
    put(fields::totalDabs, 128.0f);
    put(fields::battery, 82.0f);
    put(fields::chargeLimit, 90.0f);
    put(fields::sessionsLeft, 24.0f);
    put(fields::chargeState, static_cast<uint8_t>(ChargeState::charging));
    put(fields::timeToFull, 1500.0f);
    put(fields::chargeSource, static_cast<uint8_t>(ChargeSource::wireless));
    put(fields::selectedProfile, int8_t{1});
    put(fields::readyProfile, -1.0f);
    put(fields::stealth, uint8_t{0});
    put(fields::brightness, Bytes(4, 191));
    put(fields::lanternRemaining, 0.0f);
    put(fields::lanternColor, LightColor{255, 255, 255, LightColor::Animation::steady});
    const std::tuple<const char*, float, float, LightColor> profiles[] = {
        {"Low", 450, 45, {61, 139, 255}},
        {"Medium", 490, 45, {47, 191, 113}},
        {"High", 520, 40, {255, 120, 40}},
        {"Max", 550, 30, {240, 240, 240}},
    };
    for (int slot = 0; slot < 4; ++slot) {
        const auto& [name, fahrenheit, seconds, color] = profiles[slot];
        put(fields::profileName(slot), std::string(name));
        put(fields::profileTemperature(slot), temperature::celsius(fahrenheit));
        put(fields::profileTime(slot), seconds);
        put(fields::profileLight(slot), color.wire());
        put(fields::profileBoostHeat(slot), 10.0f);
        put(fields::profileBoostTime(slot), 15.0f);
        put(fields::profileVapor(slot), 0.0f);
    }
}

void SimulatedPeak::open(ReplyHandler onReply, DropHandler onDrop) {
    std::lock_guard lock(mutex_);
    reply_ = std::move(onReply);
    drop_ = std::move(onDrop);
    unlocked_ = false;
}

void SimulatedPeak::close() {
    std::lock_guard lock(mutex_);
    reply_ = nullptr;
    drop_ = nullptr;
}

void SimulatedPeak::send(const Bytes& frame) {
    ReplyHandler reply;
    Bytes out;
    {
        std::lock_guard lock(mutex_);
        if (!reply_) throw std::runtime_error("The simulated Peak isn't connected.");
        advance();
        if (silent_ || frame.size() < 3) return;
        const auto [status, data] = answer(frame[2], Bytes(frame.begin() + 3, frame.end()));
        out = {frame[0], frame[1], status};
        append(out, data);
        reply = reply_;
    }
    reply(out);
}

void SimulatedPeak::setIgnoresStop(bool on) {
    std::lock_guard lock(mutex_);
    ignoresStop_ = on;
}

void SimulatedPeak::setSilent(bool on) {
    std::lock_guard lock(mutex_);
    silent_ = on;
}

void SimulatedPeak::pressButton() {
    std::lock_guard lock(mutex_);
    advance();
    perform(ModeCommand::startHeating);
}

void SimulatedPeak::setCelsius(float celsius) {
    std::lock_guard lock(mutex_);
    celsius_ = celsius;
}

PeakState SimulatedPeak::currentState() {
    std::lock_guard lock(mutex_);
    // A real Peak's timer runs whether or not anyone is asking.
    advance();
    return state_;
}

float SimulatedPeak::currentTarget() {
    std::lock_guard lock(mutex_);
    return target();
}

float SimulatedPeak::currentTotal() {
    std::lock_guard lock(mutex_);
    return total_;
}

void SimulatedPeak::dropConnection() {
    DropHandler drop;
    {
        std::lock_guard lock(mutex_);
        drop = drop_;
        reply_ = nullptr;
        drop_ = nullptr;
    }
    if (drop) drop();
}

template <class T>
std::optional<T> SimulatedPeak::stored(const Field<T>& field) const {
    const auto found = values_.find(field.path);
    return found == values_.end() ? std::nullopt : field.decode(found->second);
}

float SimulatedPeak::target() const {
    return std::max(base_, minimumTarget_) + offset_;
}

void SimulatedPeak::setMinimumTarget(float celsius) {
    std::lock_guard lock(mutex_);
    minimumTarget_ = celsius;
}

SimulatedPeak::Answer SimulatedPeak::answer(uint8_t opcode, const Bytes& payload) {
    switch (static_cast<lorax::Opcode>(opcode)) {
    case lorax::Opcode::getLimits:
        return {0, {0xf1, 0x00, 0x24, 0x00, 0x08, 0x00}};
    case lorax::Opcode::getAccessSeed:
        seed_.clear();
        for (int i = 0; i < 16; ++i) {
            random_ ^= random_ << 13;
            random_ ^= random_ >> 17;
            random_ ^= random_ << 5;
            seed_.push_back(static_cast<uint8_t>(random_));
        }
        return {0, seed_};
    case lorax::Opcode::unlockAccess:
        unlocked_ = seed_.size() == 16 && payload == lorax::unlockToken(seed_);
        return {static_cast<uint8_t>(unlocked_ ? 0 : denied), {}};
    case lorax::Opcode::readShort: {
        if (!unlocked_) return {denied, {}};
        if (payload.size() < 4) return {invalid, {}};
        const size_t offset = payload[0] | payload[1] << 8;
        const size_t size = payload[2] | payload[3] << 8;
        const auto value = read(std::string(payload.begin() + 4, payload.end()));
        if (!value) return {notFound, {}};
        const auto start = std::min(offset, value->size());
        const auto end = std::min(start + size, value->size());
        return {0, Bytes(value->begin() + static_cast<std::ptrdiff_t>(start), value->begin() + static_cast<std::ptrdiff_t>(end))};
    }
    case lorax::Opcode::writeShort: {
        if (!unlocked_) return {denied, {}};
        // A real link drops messages longer than one packet.
        if (payload.size() + 3 > longestMessage || payload.size() < 3) return {invalid, {}};
        const size_t offset = payload[0] | payload[1] << 8;
        const auto zero = std::find(payload.begin() + 3, payload.end(), uint8_t{0});
        if (zero == payload.end()) return {invalid, {}};
        const std::string path(payload.begin() + 3, zero);
        const Bytes data(zero + 1, payload.end());
        if (offset == 0) {
            write(path, data);
            return {0, {}};
        }
        auto found = values_.find(path);
        if (found == values_.end() || found->second.size() < offset) return {invalid, {}};
        found->second.resize(offset);
        append(found->second, data);
        return {0, {}};
    }
    }
    return {invalid, {}};
}

std::optional<Bytes> SimulatedPeak::read(const std::string& path) {
    if (path == fields::state.path) return fields::state.encode(static_cast<uint8_t>(state_));
    if (path == fields::temperature.path) return fields::temperature.encode(celsius_);
    if (path == fields::target.path) return fields::target.encode(target());
    if (path == fields::sessionTarget.path) return fields::sessionTarget.encode(base_);
    if (path == fields::temperatureBoost.path) return fields::temperatureBoost.encode(offset_);
    if (path == fields::timeBoost.path) return fields::timeBoost.encode(addedTime_);
    if (path == fields::elapsed.path) return fields::elapsed.encode(elapsed_);
    if (path == fields::total.path) return fields::total.encode(total_);
    const auto found = values_.find(path);
    if (found == values_.end()) return std::nullopt;
    return found->second;
}

void SimulatedPeak::write(const std::string& path, const Bytes& data) {
    if (path == fields::mode.path) {
        if (const auto command = fields::mode.decode(data)) perform(*command);
    } else if (path == fields::temperatureBoost.path) {
        if (isHeating(state_)) offset_ = std::min(maximumOffset, fields::temperatureBoost.decode(data).value_or(0));
    } else if (path == fields::sessionTarget.path) {
        if (isHeating(state_)) base_ = fields::sessionTarget.decode(data).value_or(base_);
    } else if (path == fields::timeBoost.path) {
        const auto seconds = fields::timeBoost.decode(data);
        if (state_ != PeakState::active || !seconds) return;
        total_ += *seconds;
        addedTime_ = *seconds;
    } else if (path == fields::lantern.path) {
        if (!data.empty() && data[0] == 0) values_[fields::lanternRemaining.path] = fields::lanternRemaining.encode(0);
    } else if (path == fields::lanternTime.path) {
        values_[fields::lanternRemaining.path] = data;
    } else {
        values_[path] = data;
    }
}

void SimulatedPeak::perform(ModeCommand command) {
    switch (command) {
    case ModeCommand::startHeating: {
        if (isHeating(state_)) return;
        const int slot = stored(fields::selectedProfile).value_or(0);
        base_ = stored(fields::profileTemperature(slot)).value_or(0);
        offset_ = 0;
        enter(PeakState::preheating, 14);
        break;
    }
    case ModeCommand::abortHeating:
        if (isHeating(state_) && !ignoresStop_) enter(PeakState::fading, 4);
        break;
    case ModeCommand::idle:
        if (!isHeating(state_)) enter(PeakState::idle, 0);
        break;
    case ModeCommand::sleep:
        if (!isHeating(state_)) enter(PeakState::sleep, 0);
        break;
    case ModeCommand::off:
        enter(PeakState::off, 0);
        break;
    }
}

void SimulatedPeak::enter(PeakState next, float seconds) {
    state_ = next;
    elapsed_ = 0;
    total_ = seconds;
    addedTime_ = 0;
    if (!isHeating(next)) {
        base_ = 0;
        offset_ = 0;
    }
}

void SimulatedPeak::advance() {
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - lastStep_).count() * speed_;
    lastStep_ = now;
    auto remaining = static_cast<float>(std::min(seconds, 600.0));
    while (remaining > 0) {
        const float step = std::min(remaining, 0.25f);
        move(step);
        remaining -= step;
    }
}

void SimulatedPeak::move(float seconds) {
    const float goal = isHeating(state_) ? target() : roomCelsius;
    const float rate = isHeating(state_) ? 0.35f : 0.03f;
    celsius_ += (goal - celsius_) * std::min(1.0f, rate * seconds);
    if (total_ <= 0) return;
    elapsed_ += seconds;
    if (elapsed_ < total_) return;
    switch (state_) {
    case PeakState::preheating: {
        const int slot = stored(fields::selectedProfile).value_or(0);
        values_[fields::totalDabs.path] = fields::totalDabs.encode(stored(fields::totalDabs).value_or(0) + 1);
        if (stored(fields::chargeState) == static_cast<uint8_t>(ChargeState::notCharging)) {
            const float level = std::max(0.0f, stored(fields::battery).value_or(0) - 4);
            values_[fields::battery.path] = fields::battery.encode(level);
        }
        enter(PeakState::active, stored(fields::profileTime(slot)).value_or(30));
        break;
    }
    case PeakState::active:
        enter(PeakState::fading, 4);
        break;
    default:
        enter(PeakState::idle, 0);
        break;
    }
}

}  // namespace puffy
