// Cleaning: a 30 s run at 300–350 °F in the empty chamber. Port of the cleaning half of
// PuffyKit's PeakPro+Curves.swift.

#include "device/peak_pro.h"
#include "protocol/peak_fields.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace puffy {

using namespace std::chrono_literals;
using Connection = PeakSnapshot::Connection;

namespace {

/// In °C. How far the heater may be from the cleaning temperature before it counts as a miss.
constexpr float allowedDrift = 3;
/// About two seconds of readings while active.
constexpr int allowedMisses = 6;

std::string toHex(const Bytes& data) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (const auto byte : data) {
        out += digits[byte >> 4];
        out += digits[byte & 15];
    }
    return out;
}

std::optional<Bytes> fromHex(const std::string& text) {
    if (text.size() % 2 != 0) return std::nullopt;
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    Bytes out;
    for (size_t i = 0; i < text.size(); i += 2) {
        const int high = digit(text[i]);
        const int low = digit(text[i + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        out.push_back(static_cast<uint8_t>(high << 4 | low));
    }
    return out;
}

/// Serial numbers become file names, so keep only what's safe in one.
std::string safeName(const std::string& serial) {
    std::string out;
    for (const char c : serial) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' ? c : '_';
    return out.empty() ? "unknown" : out;
}

}  // namespace

void PeakPro::setBackupFolder(std::filesystem::path folder) {
    std::lock_guard lock(cleaningMutex_);
    backupFolder_ = std::move(folder);
}

// MARK: Backups

std::optional<PeakPro::Backup> PeakPro::loadBackup() {
    const auto key = safeName(snapshot().info.serialNumber);
    std::lock_guard lock(cleaningMutex_);
    if (backupFolder_.empty()) {
        const auto found = memoryBackups_.find(key);
        if (found == memoryBackups_.end()) return std::nullopt;
        return found->second;
    }
    std::ifstream file(backupFolder_ / (key + ".backup"));
    if (!file) return std::nullopt;
    Backup backup;
    std::map<std::string, std::string> values;
    std::string line;
    while (std::getline(file, line)) {
        if (const auto equals = line.find('='); equals != std::string::npos) values[line.substr(0, equals)] = line.substr(equals + 1);
    }
    const auto temperature = fromHex(values["temperature"]);
    const auto writtenTemperature = fromHex(values["writtenTemperature"]);
    const auto time = fromHex(values["time"]);
    const auto writtenTime = fromHex(values["writtenTime"]);
    if (!temperature || !writtenTemperature || !time || !writtenTime || values["slot"].empty()) return std::nullopt;
    backup.slot = std::atoi(values["slot"].c_str());
    if (!limits::isSlot(backup.slot)) return std::nullopt;
    backup.temperature = *temperature;
    backup.writtenTemperature = *writtenTemperature;
    backup.time = *time;
    backup.writtenTime = *writtenTime;
    if (!values["selected"].empty()) backup.selectedSlot = std::atoi(values["selected"].c_str());
    return backup;
}

void PeakPro::saveBackup(const Backup& backup) {
    const auto key = safeName(snapshot().info.serialNumber);
    std::lock_guard lock(cleaningMutex_);
    if (backupFolder_.empty()) {
        memoryBackups_[key] = backup;
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(backupFolder_, error);
    const auto path = backupFolder_ / (key + ".backup");
    const auto temporary = backupFolder_ / (key + ".backup.new");
    {
        std::ofstream file(temporary, std::ios::trunc);
        file << "slot=" << backup.slot << "\n";
        file << "temperature=" << toHex(backup.temperature) << "\n";
        file << "writtenTemperature=" << toHex(backup.writtenTemperature) << "\n";
        file << "time=" << toHex(backup.time) << "\n";
        file << "writtenTime=" << toHex(backup.writtenTime) << "\n";
        file << "selected=" << (backup.selectedSlot ? std::to_string(*backup.selectedSlot) : "") << "\n";
        file.flush();
        if (!file) throw PeakError(PeakError::Kind::backupFailed);
    }
    std::filesystem::rename(temporary, path, error);
    if (error) throw PeakError(PeakError::Kind::backupFailed);
}

void PeakPro::removeBackup() {
    const auto key = safeName(snapshot().info.serialNumber);
    std::lock_guard lock(cleaningMutex_);
    if (backupFolder_.empty()) {
        memoryBackups_.erase(key);
        return;
    }
    std::error_code ignored;
    std::filesystem::remove(backupFolder_ / (key + ".backup"), ignored);
}

// MARK: Starting

void PeakPro::startCleaning(float fahrenheit) {
    if (snapshot().connection != Connection::connected) throw PeakError(PeakError::Kind::notConnected);
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    {
        std::lock_guard lock(cleaningMutex_);
        if (cleaning_) throw PeakError(PeakError::Kind::notReady);
    }
    bool expected = false;
    if (!isStarting_.compare_exchange_strong(expected, true)) throw PeakError(PeakError::Kind::notReady);
    struct Done {
        std::atomic<bool>& flag;
        ~Done() { flag = false; }
    } done{isStarting_};
    const int stops = stopCount_;

    const float clamped = std::clamp(std::round(fahrenheit), limits::cleaningMinFahrenheit, limits::cleaningMaxFahrenheit);
    const float celsius = temperature::celsius(clamped);
    const float seconds = limits::cleaningSeconds;

    restoreProfile();
    checkReady();
    const int slot = limits::borrowedSlot;
    const auto temperatureField = fields::profileTemperature(slot);
    const auto timeField = fields::profileTime(slot);
    Backup backup;
    backup.slot = slot;
    backup.temperature = client_.read(bytesField(temperatureField.path));
    backup.time = client_.read(bytesField(timeField.path));
    backup.writtenTemperature = temperatureField.encode(celsius);
    backup.writtenTime = timeField.encode(seconds);
    backup.selectedSlot = snapshot().selectedSlot;
    // The backup is on disk before anything on the device changes.
    saveBackup(backup);
    update([](PeakSnapshot& s) { s.hasBorrowedProfile = true; });

    try {
        client_.write(temperatureField, celsius);
        client_.write(timeField, seconds);
        if (std::abs(client_.read(temperatureField) - celsius) >= limits::tolerance ||
            std::abs(client_.read(timeField) - seconds) >= limits::tolerance) {
            throw PeakError(PeakError::Kind::notSaved);
        }
        if (stops != stopCount_) throw PeakError(PeakError::Kind::stopped);
        {
            std::lock_guard lock(cleaningMutex_);
            cleaning_ = CleaningRun{celsius, stops, Clock::now()};
        }
        update([&](PeakSnapshot& s) { s.cleaningCelsius = celsius; });

        // The same checks as `begin`, but for the cleaning range.
        const float stored = client_.read(temperatureField);
        if (!limits::allowsCleaningFahrenheit(temperature::fahrenheit(stored))) {
            throw PeakError(PeakError::Kind::cleaningOutOfRange);
        }
        client_.write(fields::selectedProfile, static_cast<int8_t>(slot));
        if (stops != stopCount_) throw PeakError(PeakError::Kind::stopped);
        update([&](PeakSnapshot& s) {
            s.selectedSlot = slot;
            s.fault = PeakSnapshot::Fault::none;
            s.stopUnconfirmed = false;
        });
        try {
            client_.write(fields::mode, ModeCommand::startHeating);
        } catch (...) {
            try {
                stop();
            } catch (...) {
            }
            throw;
        }
        if (stops != stopCount_) {
            stop();
            throw PeakError(PeakError::Kind::stopped);
        }
        std::lock_guard lock(cleaningMutex_);
        if (cleaning_) cleaning_->startedAt = Clock::now();
    } catch (...) {
        try {
            endCleaning();
        } catch (...) {
        }
        throw;
    }
}

// MARK: While it runs

/// Called from every poll.
void PeakPro::watchCleaning(PeakState state, float heaterTarget, std::optional<float> elapsed) {
    std::optional<CleaningRun> run;
    {
        std::lock_guard lock(cleaningMutex_);
        run = cleaning_;
    }
    if (!run) {
        // A profile left borrowed, by a crash or a lost connection: put it back once it's safe.
        if (snapshot().hasBorrowedProfile && !isHeating(state) && !isStarting_ && Clock::now() - lastRestore_ > 30s) {
            try {
                restoreProfile();
            } catch (...) {
            }
        }
        return;
    }

    if (isHeating(state)) {
        {
            std::lock_guard lock(cleaningMutex_);
            if (!cleaning_) return;
            cleaning_->hasHeated = true;
            cleaning_->quietReadings = 0;
            if (elapsed && state == PeakState::active) cleaning_->longestElapsed = std::max(cleaning_->longestElapsed, *elapsed);
        }
        if (run->stops != stopCount_ || state != PeakState::active) return;
        // The device should have ended it by now.
        if (elapsed && *elapsed > limits::cleaningSeconds + 3) {
            try {
                stop();
            } catch (...) {
            }
            return;
        }
        if (!run->checkedTarget) {
            // Some firmware raises such a low profile. The running session still takes a lower target.
            const auto base = client_.readIfAvailable(fields::sessionTarget);
            if (base && *base >= 120 && *base <= 400 && std::abs(*base - run->celsius) > allowedDrift) {
                try {
                    client_.write(fields::sessionTarget, run->celsius);
                } catch (const LoraxError&) {
                }
            }
            std::lock_guard lock(cleaningMutex_);
            if (cleaning_) cleaning_->checkedTarget = true;
        }
        // The heater has to stay near the cleaning temperature. If it won't, stop rather than
        // let it run hotter than asked.
        bool follows = std::abs(run->celsius - heaterTarget) <= allowedDrift;
        if (!follows) {
            const float offset = client_.readIfAvailable(fields::temperatureBoost).value_or(0);
            follows = std::abs(run->celsius + offset - heaterTarget) <= allowedDrift && offset <= allowedDrift;
        }
        int misses = 0;
        {
            std::lock_guard lock(cleaningMutex_);
            if (!cleaning_) return;
            cleaning_->misses = follows ? 0 : cleaning_->misses + 1;
            misses = cleaning_->misses;
        }
        if (misses >= allowedMisses) stopForFault(PeakSnapshot::Fault::cleaningNotFollowed);
        return;
    }

    // Not heating: wait for two quiet readings, or a little longer if it never started.
    bool hasEnded = false;
    {
        std::lock_guard lock(cleaningMutex_);
        if (!cleaning_) return;
        const int quiet = ++cleaning_->quietReadings;
        hasEnded = cleaning_->hasHeated ? quiet >= 2 : Clock::now() - cleaning_->startedAt > 8s;
        hasEnded = hasEnded || cleaning_->stops != stopCount_;
    }
    if (hasEnded && !isStarting_) endCleaning();
}

void PeakPro::endCleaning() {
    std::optional<CleaningRun> run;
    {
        std::lock_guard lock(cleaningMutex_);
        run = cleaning_;
        cleaning_.reset();
    }
    const bool finished = run && run->longestElapsed >= limits::cleaningSeconds - 3 &&
                          snapshot().fault == PeakSnapshot::Fault::none;
    update([&](PeakSnapshot& s) {
        s.cleaningCelsius.reset();
        if (finished) ++s.cleaningsFinished;
    });
    // If this fails the backup stays, and the next poll or connection tries again.
    try {
        restoreProfile();
    } catch (...) {
    }
}

// MARK: Restoring

void PeakPro::restoreProfile() {
    std::lock_guard lock(restoreMutex_);
    if (readOnly_) return;
    const auto backup = loadBackup();
    if (!backup) {
        update([](PeakSnapshot& s) { s.hasBorrowedProfile = false; });
        return;
    }
    update([](PeakSnapshot& s) { s.hasBorrowedProfile = true; });
    requireNotHeating();
    // Set after the check, so an attempt while heating doesn't delay the next one.
    lastRestore_ = Clock::now();
    restoreValue(backup->temperature, backup->writtenTemperature, fields::profileTemperature(backup->slot));
    restoreValue(backup->time, backup->writtenTime, fields::profileTime(backup->slot));
    if (backup->selectedSlot && *backup->selectedSlot != backup->slot && limits::isSlot(*backup->selectedSlot) &&
        client_.read(fields::selectedProfile) == static_cast<int8_t>(backup->slot)) {
        client_.write(fields::selectedProfile, static_cast<int8_t>(*backup->selectedSlot));
        update([&](PeakSnapshot& s) { s.selectedSlot = backup->selectedSlot; });
    }
    const auto profile = readProfile(backup->slot);
    removeBackup();
    update([&](PeakSnapshot& s) {
        s.hasBorrowedProfile = false;
        for (auto& p : s.profiles) {
            if (p.slot == profile.slot) p = profile;
        }
    });
}

/// Skips values that changed since, in Puffco's app say. The newer one wins.
void PeakPro::restoreValue(const Bytes& original, const Bytes& written, const Field<float>& field) {
    const auto writtenValue = field.decode(written);
    if (!writtenValue || std::abs(client_.read(field) - *writtenValue) >= limits::tolerance) return;
    if (original == written) return;
    const auto raw = bytesField(field.path);
    client_.write(raw, original);
    if (client_.read(raw) != original) throw PeakError(PeakError::Kind::notSaved);
}

}  // namespace puffy
