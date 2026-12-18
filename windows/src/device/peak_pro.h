#pragma once

#include "device/lights.h"
#include "protocol/models.h"
#include "transport/lorax_client.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <thread>

/// Controls one Peak Pro. All safety rules are enforced here. Port of PuffyKit's PeakPro.swift,
/// without heat curves and light editing for now.
namespace puffy {

class PeakError : public std::runtime_error {
public:
    enum class Kind {
        readOnly,
        notConnected,
        notAPeakPro,
        notReady,
        notHeating,
        stillHeating,
        noChamber,
        batteryLow,
        tooHot,
        temperatureOutOfRange,
        timeOutOfRange,
        nameTooLong,
        invalidSlot,
        stopped,
        stopNotConfirmed,
        /// The write was accepted but reads back differently.
        notSaved,
        invalidChargeLimit,
        boostLimit,
        boostOutOfRange,
        lightsNotSupported,
        notDuringCleaning,
        backupFailed,
        cleaningOutOfRange,
    };

    explicit PeakError(Kind kind);
    Kind kind;
};

namespace limits {
inline constexpr float minimumBattery = 12;
inline constexpr int slots = 4;
inline constexpr size_t profileNameBytes = 31;
inline constexpr size_t deviceNameBytes = 29;
/// For °F conversion and 32-bit float rounding.
inline constexpr float tolerance = 0.1f;

constexpr bool allowsCelsius(float value) {
    return value >= minCelsius - tolerance && value <= maxCelsius + tolerance;
}
constexpr bool allowsSeconds(float value) {
    return value >= minSeconds - tolerance && value <= maxSeconds + tolerance;
}
constexpr bool isSlot(int slot) { return slot >= 0 && slot < slots; }

// Cleaning warms the empty chamber so residue softens. Same limits as Puffy for iOS.
inline constexpr float cleaningMinFahrenheit = 300;
inline constexpr float cleaningMaxFahrenheit = 350;
inline constexpr float cleaningDefaultFahrenheit = 325;
inline constexpr float cleaningSeconds = 30;
/// Cleaning borrows the fourth profile, the same one the web app uses, and puts it back after.
inline constexpr int borrowedSlot = 3;
constexpr bool allowsCleaningFahrenheit(float value) {
    return value >= cleaningMinFahrenheit - 0.5f && value <= cleaningMaxFahrenheit + 0.5f;
}
}  // namespace limits

struct Boost {
    /// A difference, not a temperature. Stored in °F, unlike everything else on the device.
    float fahrenheit = 0;
    float seconds = 0;

    bool operator==(const Boost&) const = default;
    float celsius() const { return fahrenheit * 5 / 9; }
    bool isValid() const { return fahrenheit >= 0 && fahrenheit <= 36 && seconds >= 0 && seconds <= 60; }
};

struct HeatProfile {
    int slot = 0;
    std::string name;
    float celsius = 0;
    float seconds = 0;
    /// Nil when the firmware doesn't have it.
    std::optional<Boost> boost;
    /// The light as stored. Doesn't follow edits.
    std::optional<StoredLight> storedLight;
    /// Nil for anything zones can't represent.
    std::optional<ProfileLight> light;
    /// Set instead of `light` for themes.
    std::optional<LightPattern> pattern;
    /// The main color of either, for showing.
    std::optional<LightColor> color;

    bool operator==(const HeatProfile&) const = default;
};

struct PeakInfo {
    std::string name;
    std::string serialNumber;
    std::optional<uint32_t> firmware;
    std::string firmwareBuild;
    Chamber chamber = Chamber::unknown;
    std::optional<int> totalDabs;
    LightLayout lightLayout = LightLayout::original;

    bool operator==(const PeakInfo&) const = default;
};

/// Nil means the firmware didn't report it.
struct PeakSettings {
    std::optional<bool> stealth;
    /// 0 to 1.
    std::optional<float> brightness;
    std::optional<bool> lanternOn;
    std::optional<LightColor> lanternColor;
    /// Nil when ready mode is off.
    std::optional<int> readySlot;

    bool operator==(const PeakSettings&) const = default;
};

struct PeakSnapshot {
    enum class Connection { disconnected, connecting, connected };
    enum class Fault { none, tooHot, lostReadings, cleaningNotFollowed };

    Connection connection = Connection::disconnected;
    PeakState state = PeakState::unknown;
    std::optional<float> celsius;
    std::optional<float> targetCelsius;
    std::optional<float> elapsed;
    std::optional<float> total;
    std::optional<float> battery;
    ChargeState charge = ChargeState::unknown;
    /// In percent, nil when there's no limit below 100%.
    std::optional<float> chargeLimit;
    /// Seconds, only while charging.
    std::optional<float> timeToFull;
    /// The device's own estimate.
    std::optional<int> sessionsLeft;
    std::optional<int> selectedSlot;
    std::vector<HeatProfile> profiles;
    PeakInfo info;
    PeakSettings settings;
    Fault fault = Fault::none;
    /// The last stop was never confirmed, so the bowl may still be heating.
    bool stopUnconfirmed = false;
    /// The running session is a cleaning, at this temperature.
    std::optional<float> cleaningCelsius;
    /// A profile is lent to cleaning and not yet put back.
    bool hasBorrowedProfile = false;
    /// Counts cleanings that ran their full time, so a window can say so once.
    int cleaningsFinished = 0;

    bool operator==(const PeakSnapshot&) const = default;

    const HeatProfile* profile(int slot) const;
};

class PeakPro {
public:
    using Observer = std::function<void(const PeakSnapshot&)>;

    /// `readOnly` blocks every write, including our own safety stops.
    explicit PeakPro(
        Link& link, bool readOnly = false, std::chrono::milliseconds timeout = std::chrono::seconds(2));
    ~PeakPro();

    PeakPro(const PeakPro&) = delete;
    PeakPro& operator=(const PeakPro&) = delete;

    /// Called on any thread after every change. Don't call back into PeakPro from it.
    void setObserver(Observer observer);
    PeakSnapshot snapshot() const;

    // All of these block until the device has answered.

    void connect();
    /// A running session continues until the device's own timer ends.
    void disconnect();

    void start(int slot);
    /// Warms the empty chamber for 30 s at 300–350 °F. Borrows profile 4 and restores it after,
    /// even after a crash: the backup is kept in `setBackupFolder`.
    void startCleaning(float fahrenheit);
    /// Without a folder, backups only last as long as this object.
    void setBackupFolder(std::filesystem::path folder);
    /// Returns once the device reports twice in a row that it isn't heating.
    void stop();
    void addHeat(float celsius);
    /// Only while active. During preheat the timer means something else.
    void addTime(float seconds);

    void select(int slot);
    /// Only writes what changed. Profiles are in flash.
    void saveProfile(int slot, const std::string& name, float celsius, float seconds);
    /// In whichever format the device already uses for that profile.
    void setProfileLight(int slot, const ProfileLight& light);
    LightLayout lightLayout() const { return lightLayout_; }

    void setChargeLimit(float percent);
    void setStealth(bool on);
    /// The device accepts 0.15 to 1.
    void setBrightness(float level);
    /// Stays on for up to two hours. Keeps the current color unless given one.
    void lanternOn(std::optional<LightColor> color = std::nullopt);
    void lanternOff();
    /// Nil turns ready mode off.
    void setReadyProfile(std::optional<int> slot);
    void rename(const std::string& name);
    void sleep();

private:
    void loadDetails();
    void readSettings();
    void readBattery();
    HeatProfile readProfile(int slot);
    std::optional<StoredLight> readLight(int slot);
    void writeLightValue(int slot, const Bytes& value, LightFormat format);
    HeatProfile reload(int slot);
    PeakState readState(bool urgent = false);
    void requireNotHeating();
    void checkReady();
    void begin(int slot, int stops);

    void startPolling();
    void stopPolling();
    /// The delay until the next poll, or nil once disconnected.
    std::optional<std::chrono::milliseconds> poll();
    void stopForFault(PeakSnapshot::Fault fault);

    // Cleaning, in cleaning.cpp
    struct Backup {
        int slot = limits::borrowedSlot;
        Bytes temperature;
        Bytes writtenTemperature;
        Bytes time;
        Bytes writtenTime;
        std::optional<int> selectedSlot;
    };
    struct CleaningRun {
        float celsius = 0;
        int stops = 0;
        std::chrono::steady_clock::time_point startedAt;
        bool hasHeated = false;
        int quietReadings = 0;
        bool checkedTarget = false;
        int misses = 0;
        float longestElapsed = 0;
    };
    std::optional<Backup> loadBackup();
    void saveBackup(const Backup& backup);
    void removeBackup();
    void restoreProfile();
    void restoreValue(const Bytes& original, const Bytes& written, const Field<float>& field);
    void watchCleaning(PeakState state, float heaterTarget, std::optional<float> elapsed);
    void endCleaning();

    template <class Change>
    void update(Change&& change);

    LoraxClient client_;
    const bool readOnly_;
    std::atomic<LightLayout> lightLayout_{LightLayout::original};

    mutable std::mutex snapshotMutex_;
    PeakSnapshot snapshot_;
    Observer observer_;

    std::mutex pollMutex_;
    std::condition_variable pollWake_;
    bool pollStop_ = false;
    std::thread polling_;

    using Clock = std::chrono::steady_clock;
    std::atomic<Clock::rep> lastReading_{0};
    std::atomic<Clock::rep> lastSlowPoll_{0};
    std::atomic<int> failedPolls_{0};
    std::atomic<bool> isStarting_{false};
    /// Lets a start in progress notice that it was cancelled.
    std::atomic<int> stopCount_{0};
    /// Lets a background refresh notice that its values are outdated.
    std::atomic<int> settingsChanges_{0};
    /// Some firmware replaces added time instead of adding to it.
    std::atomic<bool> replacesAddedTime_{false};

    std::mutex cleaningMutex_;
    std::optional<CleaningRun> cleaning_;
    std::filesystem::path backupFolder_;
    std::map<std::string, Backup> memoryBackups_;
    Clock::time_point lastRestore_{};
    std::recursive_mutex restoreMutex_;
};

template <class Change>
void PeakPro::update(Change&& change) {
    PeakSnapshot next;
    Observer observer;
    {
        std::lock_guard lock(snapshotMutex_);
        next = snapshot_;
        change(next);
        if (next == snapshot_) return;
        snapshot_ = next;
        observer = observer_;
    }
    if (observer) observer(next);
}

}  // namespace puffy
