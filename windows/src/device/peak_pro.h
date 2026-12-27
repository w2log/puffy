#pragma once

#include <cmath>

#include "device/lights.h"
#include "protocol/models.h"
#include "transport/lorax_client.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <thread>

// Controls one Peak Pro. All safety rules are enforced here.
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
        notSaved,
        invalidChargeLimit,
        boostLimit,
        boostOutOfRange,
        lightsNotSupported,
        notDuringCleaning,
        backupFailed,
        cleaningOutOfRange,
        invalidVapor,
    };

    explicit PeakError(Kind kind);
    Kind kind;
};

namespace limits {
inline constexpr float minimumBattery = 12;
inline constexpr int slots = 4;
inline constexpr size_t profileNameBytes = 31;
inline constexpr size_t deviceNameBytes = 29;
inline constexpr float tolerance = 0.1f;

constexpr bool allowsCelsius(float value) {
    return value >= minCelsius - tolerance && value <= maxCelsius + tolerance;
}
constexpr bool allowsSeconds(float value) {
    return value >= minSeconds - tolerance && value <= maxSeconds + tolerance;
}
constexpr bool isSlot(int slot) { return slot >= 0 && slot < slots; }

inline constexpr float cleaningMinFahrenheit = 300;
inline constexpr float cleaningMaxFahrenheit = 350;
inline constexpr float cleaningDefaultFahrenheit = 325;
inline constexpr float cleaningSeconds = 30;
// Cleaning borrows the fourth profile and puts it back after.
inline constexpr int borrowedSlot = 3;
constexpr bool allowsCleaningFahrenheit(float value) {
    return value >= cleaningMinFahrenheit - 0.5f && value <= cleaningMaxFahrenheit + 0.5f;
}
}  // namespace limits

struct Boost {
    // A difference, stored in °F unlike everything else on the device.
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
    std::optional<Boost> boost;
    // 0, 0.5, 1 or 1.5. The last one is for the 3DXL chamber.
    std::optional<float> vapor;
    // As stored. Doesn't follow edits.
    std::optional<StoredLight> storedLight;
    // Empty for anything zones can't represent.
    std::optional<ProfileLight> light;
    std::optional<LightPattern> pattern;
    std::optional<LightColor> color;

    bool operator==(const HeatProfile&) const = default;
};

inline bool isVaporLevel(float value) {
    for (float level : {0.f, 0.5f, 1.f, 1.5f}) {
        if (std::abs(value - level) < 0.01f) return true;
    }
    return false;
}

// A heat profile kept off the device, in the form the iPhone app stores.
struct SavedProfile {
    std::string id;
    std::string name;
    float celsius = 0;
    float seconds = 0;
    std::optional<float> vapor;
    std::optional<Boost> boost;
    std::optional<StoredLight> light;

    bool operator==(const SavedProfile&) const = default;

    std::optional<PeakError::Kind> problem() const;

    static SavedProfile copying(const HeatProfile& profile);
};

std::string newProfileId();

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

struct PeakSettings {
    std::optional<bool> stealth;
    std::optional<float> brightness;
    std::optional<bool> lanternOn;
    std::optional<LightColor> lanternColor;
    std::optional<int> readySlot;

    bool operator==(const PeakSettings&) const = default;
};

// How often to read the Peak. `PeakPro` keeps every pace within its limits.
struct Polling {
    using milliseconds = std::chrono::milliseconds;
    using seconds = std::chrono::seconds;

    // Heating is watched for the cutoff, so it's never read slowly.
    // Puffy notices a session started on the Peak itself at its next read, and only then watches the
    // cutoff. So `most` must stay well inside the time it takes to heat up.
    static constexpr milliseconds least{500};
    static constexpr milliseconds most{5000};
    static constexpr milliseconds heatingLeast{200};
    static constexpr milliseconds heatingMost{500};

    milliseconds heating{300};
    milliseconds normal{1000};
    // Once nobody has used the Peak or Puffy for `idleAfter`.
    milliseconds idle{1000};
    seconds idleAfter{60};
    seconds battery{3};
    seconds settings{30};

    bool operator==(const Polling&) const = default;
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
    ChargeSource chargeSource = ChargeSource::unknown;
    std::optional<float> chargeLimit;
    bool canLimitCharge = false;
    std::optional<float> timeToFull;
    std::optional<int> sessionsLeft;
    std::optional<int> selectedSlot;
    std::vector<HeatProfile> profiles;
    PeakInfo info;
    PeakSettings settings;
    Fault fault = Fault::none;
    // The last stop was never confirmed, so the bowl may still be heating.
    bool stopUnconfirmed = false;
    std::optional<float> cleaningCelsius;
    bool hasBorrowedProfile = false;
    int cleaningsFinished = 0;

    bool operator==(const PeakSnapshot&) const = default;

    const HeatProfile* profile(int slot) const;
};

class PeakPro {
public:
    using Observer = std::function<void(const PeakSnapshot&)>;

    // `readOnly` blocks every write, including our own safety stops.
    explicit PeakPro(
        Link& link, bool readOnly = false, std::chrono::milliseconds timeout = std::chrono::seconds(2));
    ~PeakPro();

    PeakPro(const PeakPro&) = delete;
    PeakPro& operator=(const PeakPro&) = delete;

    // Called on any thread after every change. Don't call back into PeakPro from it.
    void setObserver(Observer observer);
    PeakSnapshot snapshot() const;
    void setPolling(Polling polling);
    // Someone is using Puffy, so read at the normal pace again. Commands do this by themselves.
    void noteUse();

    // Everything below blocks until the device has answered.

    void connect();
    // A running session continues until the device's own timer ends.
    void disconnect();

    void start(int slot);
    // 30 s at 300-350 °F, for an empty chamber. Borrows profile 4 and restores it after, even after a
    // crash if there's a backup folder.
    void startCleaning(float fahrenheit);
    void setBackupFolder(std::filesystem::path folder);
    // Returns once the device reports twice in a row that it isn't heating.
    void stop();
    void addHeat(float celsius);
    // Only while active. During preheat the timer means something else.
    void addTime(float seconds);

    void select(int slot);
    // Only writes what changed: profiles are in flash.
    void saveProfile(int slot, const std::string& name, float celsius, float seconds);
    void saveProfile(int slot, const std::string& name, float celsius, float seconds, std::optional<Boost> boost,
                     std::optional<float> vapor);
    SavedProfile savedProfile(int slot);
    void setProfileLight(int slot, const ProfileLight& light);
    void replaceProfile(int slot, const SavedProfile& saved);
    LightLayout lightLayout() const { return lightLayout_; }

    // Refused while heating, like profile edits.

    void setChargeLimit(float percent);
    void setStealth(bool on);
    void setBrightness(float level);
    void lanternOn(std::optional<LightColor> color = std::nullopt);
    void lanternOff();
    void setReadyProfile(std::optional<int> slot);
    void rename(const std::string& name);
    void sleep();

private:
    void loadDetails();
    void readSettings();
    void readBattery();
    void readBatteryQuickly();
    HeatProfile readProfile(int slot);
    std::optional<StoredLight> readLight(int slot);
    void writeLightValue(int slot, const Bytes& value, LightFormat format);
    void writeStoredLight(int slot, const StoredLight& light);
    bool hasLight(const HeatProfile& profile, const StoredLight& light, int slot) const;
    HeatProfile reload(int slot);
    PeakState readState(bool urgent = false);
    void requireNotHeating();
    void requireIdle();
    void checkReady();
    void begin(int slot, int stops);

    void startPolling();
    void stopPolling();
    // The delay until the next poll, or empty once disconnected.
    std::optional<std::chrono::milliseconds> poll();
    std::chrono::milliseconds pace();
    void pollNow();
    void stopForFault(PeakSnapshot::Fault fault);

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
    bool pollNow_ = false;
    bool isIdlePace_ = false;
    Polling pollingPace_;
    std::thread polling_;

    using Clock = std::chrono::steady_clock;
    std::atomic<Clock::rep> lastReading_{0};
    std::atomic<Clock::rep> lastSlowPoll_{0};
    std::atomic<Clock::rep> lastBatteryPoll_{0};
    std::atomic<Clock::rep> lastUse_{0};
    std::atomic<Clock::rep> lastStart_{0};
    std::atomic<int> failedPolls_{0};
    std::atomic<bool> isStarting_{false};
    // Lets a start in progress notice that it was cancelled.
    std::atomic<int> stopCount_{0};
    // Lets a background refresh notice that its values are outdated.
    std::atomic<int> settingsChanges_{0};
    // Some firmware replaces added time instead of adding to it.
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
