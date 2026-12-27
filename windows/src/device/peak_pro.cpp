#include "device/peak_pro.h"

#include "protocol/peak_fields.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cmath>

namespace puffy {

using namespace std::chrono_literals;
using Connection = PeakSnapshot::Connection;

namespace {

const char* describe(PeakError::Kind kind) {
    switch (kind) {
    case PeakError::Kind::readOnly: return "The connection is read-only.";
    case PeakError::Kind::notConnected: return "The Peak Pro isn't connected.";
    case PeakError::Kind::notAPeakPro: return "This device isn't a Peak Pro.";
    case PeakError::Kind::notReady: return "The Peak Pro isn't ready to heat.";
    case PeakError::Kind::notHeating: return "The Peak Pro isn't heating.";
    case PeakError::Kind::stillHeating: return "Wait until the Peak Pro has stopped heating.";
    case PeakError::Kind::noChamber: return "There's no chamber in the Peak Pro.";
    case PeakError::Kind::batteryLow: return "The battery is too low to heat.";
    case PeakError::Kind::tooHot: return "The bowl is too hot.";
    case PeakError::Kind::temperatureOutOfRange: return "The temperature has to be between 400 °F and 590 °F.";
    case PeakError::Kind::timeOutOfRange: return "The time has to be between 15 and 120 seconds.";
    case PeakError::Kind::nameTooLong: return "The name is too long.";
    case PeakError::Kind::invalidSlot: return "There's no such profile.";
    case PeakError::Kind::stopped: return "Stopped.";
    case PeakError::Kind::stopNotConfirmed: return "The Peak Pro didn't confirm the stop. Check it.";
    case PeakError::Kind::notSaved: return "The Peak Pro didn't save the change.";
    case PeakError::Kind::invalidChargeLimit: return "The charge limit has to be between 50% and 100%.";
    case PeakError::Kind::boostLimit: return "The Peak Pro can't add more heat to this session.";
    case PeakError::Kind::boostOutOfRange: return "With its boost, this profile would get too hot.";
    case PeakError::Kind::lightsNotSupported: return "This Peak Pro stores its lights in a way Puffy can't change.";
    case PeakError::Kind::notDuringCleaning: return "Cleaning has a fixed temperature.";
    case PeakError::Kind::backupFailed: return "Puffy couldn't save a backup of profile 4, so it didn't start cleaning.";
    case PeakError::Kind::cleaningOutOfRange: return "Cleaning has to be between 300 °F and 350 °F.";
    case PeakError::Kind::invalidVapor: return "Vapor control has to be smooth, bold, intense or extreme.";
    }
    return "Peak Pro error.";
}

std::chrono::steady_clock::rep ticks(std::chrono::steady_clock::time_point time) { return time.time_since_epoch().count(); }

std::chrono::steady_clock::duration since(std::chrono::steady_clock::rep tick) {
    return std::chrono::steady_clock::now() - std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(tick));
}

bool isClose(float a, float b) { return std::abs(a - b) < limits::tolerance; }

}  // namespace

PeakError::PeakError(Kind kind) : std::runtime_error(describe(kind)), kind(kind) {}

const HeatProfile* PeakSnapshot::profile(int slot) const {
    for (const auto& profile : profiles) {
        if (profile.slot == slot) return &profile;
    }
    return nullptr;
}

PeakPro::PeakPro(Link& link, bool readOnly, std::chrono::milliseconds timeout)
    : client_(link, timeout, readOnly), readOnly_(readOnly) {}

PeakPro::~PeakPro() {
    stopPolling();
    client_.disconnect();
}

void PeakPro::setObserver(Observer observer) {
    std::lock_guard lock(snapshotMutex_);
    observer_ = std::move(observer);
}

PeakSnapshot PeakPro::snapshot() const {
    std::lock_guard lock(snapshotMutex_);
    return snapshot_;
}

void PeakPro::setPolling(Polling polling) {
    polling.heating = std::clamp(polling.heating, Polling::heatingLeast, Polling::heatingMost);
    polling.normal = std::clamp(polling.normal, Polling::least, Polling::most);
    polling.idle = std::clamp(polling.idle, Polling::least, Polling::most);
    {
        std::lock_guard lock(pollMutex_);
        if (polling == pollingPace_) return;
        pollingPace_ = polling;
    }
    pollNow();
}

void PeakPro::noteUse() {
    lastUse_ = ticks(Clock::now());
    {
        std::lock_guard lock(pollMutex_);
        if (!isIdlePace_) return;
    }
    pollNow();
}

void PeakPro::pollNow() {
    {
        std::lock_guard lock(pollMutex_);
        pollNow_ = true;
    }
    pollWake_.notify_all();
}

void PeakPro::connect() {
    if (snapshot().connection != Connection::disconnected) return;
    stopPolling();
    update([](PeakSnapshot& s) { s.connection = Connection::connecting; });
    try {
        client_.connect();
        // Firmware without this field is a Peak Pro.
        const auto api = client_.readIfAvailable(fields::apiVersion).value_or(0);
        if (api >> 16 != 0) throw PeakError(PeakError::Kind::notAPeakPro);
        loadDetails();
        readSettings();
        readBattery();
        try {
            restoreProfile();
        } catch (const std::exception&) {
        }
    } catch (...) {
        client_.disconnect();
        update([](PeakSnapshot& s) { s.connection = Connection::disconnected; });
        throw;
    }
    lastReading_ = ticks(Clock::now());
    failedPolls_ = 0;
    update([](PeakSnapshot& s) { s.connection = Connection::connected; });
    noteUse();
    startPolling();
}

void PeakPro::disconnect() {
    stopPolling();
    client_.disconnect();
    update([](PeakSnapshot& s) { s.connection = Connection::disconnected; });
}

void PeakPro::loadDetails() {
    PeakInfo info;
    info.name = client_.readIfAvailable(fields::name).value_or("");
    info.serialNumber = client_.readIfAvailable(fields::serialNumber).value_or("");
    info.firmware = client_.readIfAvailable(fields::firmware);
    info.firmwareBuild = client_.readIfAvailable(fields::firmwareBuild).value_or("");
    if (const auto code = client_.readIfAvailable(fields::chamber)) info.chamber = chamber(*code);
    if (const auto dabs = client_.readIfAvailable(fields::totalDabs)) info.totalDabs = static_cast<int>(std::lround(*dabs));

    lightLayout_ = puffy::lightLayout(client_.readIfAvailable(fields::modelCode));
    info.lightLayout = lightLayout_;
    std::vector<HeatProfile> profiles;
    for (int slot = 0; slot < limits::slots; ++slot) profiles.push_back(readProfile(slot));
    const auto selected = client_.readIfAvailable(fields::selectedProfile);
    update([&](PeakSnapshot& s) {
        s.info = info;
        s.profiles = profiles;
        s.selectedSlot = selected && limits::isSlot(*selected) ? std::optional<int>(*selected) : std::nullopt;
    });
}

void PeakPro::readSettings() {
    const int changes = settingsChanges_;
    PeakSettings settings;
    if (const auto value = client_.readIfAvailable(fields::stealth)) settings.stealth = *value != 0;
    if (const auto value = client_.readIfAvailable(fields::brightness); value && !value->empty()) {
        settings.brightness = value->front() / 255.0f;
    }
    if (const auto value = client_.readIfAvailable(fields::lanternRemaining)) settings.lanternOn = *value > 0;
    settings.lanternColor = client_.readIfAvailable(fields::lanternColor);
    if (const auto value = client_.readIfAvailable(fields::readyProfile)) {
        const int slot = static_cast<int>(std::lround(*value));
        if (limits::isSlot(slot)) settings.readySlot = slot;
    }
    if (changes != settingsChanges_) return;
    update([&](PeakSnapshot& s) { s.settings = settings; });
}

void PeakPro::start(int slot) {
    if (!limits::isSlot(slot)) throw PeakError(PeakError::Kind::invalidSlot);
    if (snapshot().connection != Connection::connected) throw PeakError(PeakError::Kind::notConnected);
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    bool expected = false;
    if (!isStarting_.compare_exchange_strong(expected, true)) throw PeakError(PeakError::Kind::notReady);
    struct Done {
        std::atomic<bool>& flag;
        ~Done() { flag = false; }
    } done{isStarting_};
    const int stops = stopCount_;
    restoreProfile();
    checkReady();
    begin(slot, stops);
}

void PeakPro::checkReady() {
    if (!canStartHeating(readState())) throw PeakError(PeakError::Kind::notReady);
    if (client_.read(fields::chamber) == static_cast<uint8_t>(Chamber::none)) throw PeakError(PeakError::Kind::noChamber);
    if (client_.read(fields::battery) < limits::minimumBattery) throw PeakError(PeakError::Kind::batteryLow);
    if (client_.read(fields::temperature) >= limits::cutoffCelsius) throw PeakError(PeakError::Kind::tooHot);
}

// Won't start if a stop arrived since `stops` was read.
void PeakPro::begin(int slot, int stops) {
    const float celsius = client_.read(fields::profileTemperature(slot));
    if (!limits::allowsCelsius(celsius)) throw PeakError(PeakError::Kind::temperatureOutOfRange);
    const float seconds = client_.read(fields::profileTime(slot));
    if (!limits::allowsSeconds(seconds)) throw PeakError(PeakError::Kind::timeOutOfRange);

    // Before the command, so a slow pace can't leave the first seconds of heating unwatched.
    noteUse();
    lastStart_ = ticks(Clock::now());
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
        // The command may have landed even if the reply didn't.
        try {
            stop();
        } catch (...) {
        }
        throw;
    }
    // A stop pressed during that write has to win.
    if (stops != stopCount_) {
        stop();
        throw PeakError(PeakError::Kind::stopped);
    }
    pollNow();
}

void PeakPro::stop() {
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    ++stopCount_;
    int quietReadings = 0;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (quietReadings == 0) {
            try {
                client_.write(fields::mode, ModeCommand::abortHeating, /*urgent=*/true);
            } catch (const LoraxError&) {
            }
            try {
                client_.write(fields::mode, ModeCommand::idle, /*urgent=*/true);
            } catch (const LoraxError&) {
            }
        }
        try {
            const auto state = readState(/*urgent=*/true);
            quietReadings = isHeating(state) || state == PeakState::unknown ? 0 : quietReadings + 1;
        } catch (const LoraxError& error) {
            if (error.kind == LoraxError::Kind::notConnected) break;
            quietReadings = 0;
        }
        if (quietReadings >= 2) {
            update([](PeakSnapshot& s) { s.stopUnconfirmed = false; });
            return;
        }
        std::this_thread::sleep_for(250ms);
    }
    update([](PeakSnapshot& s) { s.stopUnconfirmed = true; });
    throw PeakError(PeakError::Kind::stopNotConfirmed);
}

void PeakPro::addHeat(float increment) {
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    if (snapshot().cleaningCelsius) throw PeakError(PeakError::Kind::notDuringCleaning);
    if (!isHeating(readState())) throw PeakError(PeakError::Kind::notHeating);
    const float target = client_.read(fields::target);
    if (increment <= 0 || !limits::allowsCelsius(target + increment)) {
        throw PeakError(PeakError::Kind::temperatureOutOfRange);
    }
    // The device keeps a single offset, so include the earlier steps.
    const float reported = client_.readIfAvailable(fields::temperatureBoost).value_or(0);
    const auto current = snapshot();
    const auto* profile = current.selectedSlot ? current.profile(*current.selectedSlot) : nullptr;
    const float start = profile ? profile->celsius : target;
    const float offset = std::max({0.0f, reported, target - start}) + increment;
    if (!limits::allowsCelsius(start + offset)) throw PeakError(PeakError::Kind::temperatureOutOfRange);
    client_.write(fields::temperatureBoost, offset);
    // The firmware caps the offset silently, so check the actual target.
    std::this_thread::sleep_for(300ms);
    const float after = client_.read(fields::target);
    update([&](PeakSnapshot& s) { s.targetCelsius = after; });
    if (after < target + 0.3f) throw PeakError(PeakError::Kind::boostLimit);
}

void PeakPro::addTime(float increment) {
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    if (readState() != PeakState::active) throw PeakError(PeakError::Kind::notHeating);
    const float total = client_.read(fields::total);
    if (increment <= 0 || !limits::allowsSeconds(total + increment)) throw PeakError(PeakError::Kind::timeOutOfRange);
    const float before = client_.readIfAvailable(fields::timeBoost).value_or(0);
    if (before > 0 && replacesAddedTime_) return client_.write(fields::timeBoost, before + increment);
    // If a new value replaces the old one, a smaller step briefly shortens the session.
    // Close to the end that would finish it, so write the sum there.
    if (before > increment && total - before + increment < client_.read(fields::elapsed) + 2) {
        if (!limits::allowsSeconds(total + before + increment)) throw PeakError(PeakError::Kind::timeOutOfRange);
        return client_.write(fields::timeBoost, before + increment);
    }
    client_.write(fields::timeBoost, increment);
    // Writing the same number twice may do nothing, in which case we add up ourselves.
    if (before <= 0) return;
    std::this_thread::sleep_for(300ms);
    if (client_.read(fields::total) >= total + 1) return;
    if (!limits::allowsSeconds(total + before + increment)) throw PeakError(PeakError::Kind::timeOutOfRange);
    replacesAddedTime_ = true;
    client_.write(fields::timeBoost, before + increment);
}

void PeakPro::select(int slot) {
    if (!limits::isSlot(slot)) throw PeakError(PeakError::Kind::invalidSlot);
    requireNotHeating();
    client_.write(fields::selectedProfile, static_cast<int8_t>(slot));
    update([&](PeakSnapshot& s) { s.selectedSlot = slot; });
}

void PeakPro::saveProfile(int slot, const std::string& name, float celsius, float seconds) {
    saveProfile(slot, name, celsius, seconds, std::nullopt, std::nullopt);
}

void PeakPro::saveProfile(int slot, const std::string& name, float celsius, float seconds, std::optional<Boost> boost,
                          std::optional<float> vapor) {
    if (!limits::isSlot(slot)) throw PeakError(PeakError::Kind::invalidSlot);
    if (!limits::allowsCelsius(celsius)) throw PeakError(PeakError::Kind::temperatureOutOfRange);
    if (!limits::allowsSeconds(seconds)) throw PeakError(PeakError::Kind::timeOutOfRange);
    if (name.size() > limits::profileNameBytes) throw PeakError(PeakError::Kind::nameTooLong);
    if (boost && !boost->isValid()) throw PeakError(PeakError::Kind::boostOutOfRange);
    if (vapor && !isVaporLevel(*vapor)) throw PeakError(PeakError::Kind::invalidVapor);
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    requireNotHeating();
    if (snapshot().cleaningCelsius) throw PeakError(PeakError::Kind::notDuringCleaning);
    restoreProfile();

    const auto stored = readProfile(slot);
    const auto wantedBoost = stored.boost && boost ? boost : stored.boost;
    const auto wantedVapor = stored.vapor && vapor ? vapor : stored.vapor;
    // A boosted session has to stay within the limits too. A boost set elsewhere may be higher,
    // and shouldn't block changing the name.
    if ((wantedBoost != stored.boost || celsius != stored.celsius) && wantedBoost &&
        celsius + wantedBoost->celsius() > limits::maxCelsius + limits::tolerance) {
        throw PeakError(PeakError::Kind::boostOutOfRange);
    }
    if (stored.celsius != celsius) client_.write(fields::profileTemperature(slot), celsius);
    if (stored.seconds != seconds) client_.write(fields::profileTime(slot), seconds);
    if (stored.name != name) client_.write(fields::profileName(slot), name);
    if (wantedVapor && wantedVapor != stored.vapor) client_.write(fields::profileVapor(slot), *wantedVapor);
    if (wantedBoost && wantedBoost != stored.boost) {
        client_.write(fields::profileBoostHeat(slot), wantedBoost->fahrenheit);
        client_.write(fields::profileBoostTime(slot), wantedBoost->seconds);
    }

    const auto saved = reload(slot);
    const bool matches =
        isClose(saved.celsius, celsius) && isClose(saved.seconds, seconds) && saved.name == name &&
        (!wantedVapor || (saved.vapor && isClose(*saved.vapor, *wantedVapor))) &&
        (!wantedBoost || (saved.boost && isClose(saved.boost->fahrenheit, wantedBoost->fahrenheit) &&
                          isClose(saved.boost->seconds, wantedBoost->seconds)));
    if (!matches) throw PeakError(PeakError::Kind::notSaved);
}

SavedProfile PeakPro::savedProfile(int slot) {
    if (!limits::isSlot(slot)) throw PeakError(PeakError::Kind::invalidSlot);
    requireNotHeating();
    restoreProfile();
    return SavedProfile::copying(readProfile(slot));
}

HeatProfile PeakPro::reload(int slot) {
    // The device keeps a copy of the selected profile and only refreshes it when selected.
    if (client_.readIfAvailable(fields::selectedProfile) == static_cast<int8_t>(slot)) {
        client_.write(fields::selectedProfile, static_cast<int8_t>(slot));
    }
    auto saved = readProfile(slot);
    update([&](PeakSnapshot& s) {
        for (auto& profile : s.profiles) {
            if (profile.slot == slot) profile = saved;
        }
    });
    return saved;
}

HeatProfile PeakPro::readProfile(int slot) {
    HeatProfile profile;
    profile.slot = slot;
    profile.storedLight = readLight(slot);
    if (profile.storedLight) {
        profile.light = profile.storedLight->light(lightLayout_);
        profile.pattern = profile.storedLight->pattern(lightLayout_);
    }
    if (profile.light) profile.color = profile.light->main();
    if (profile.pattern) profile.color = profile.pattern->main();
    const auto heat = client_.readIfAvailable(fields::profileBoostHeat(slot));
    const auto time = client_.readIfAvailable(fields::profileBoostTime(slot));
    if (heat && time) {
        // Out of range means this firmware uses the fields for something else.
        const Boost boost{*heat, *time};
        if (boost.isValid()) profile.boost = boost;
    }
    if (const auto vapor = client_.readIfAvailable(fields::profileVapor(slot)); vapor && isVaporLevel(*vapor)) {
        profile.vapor = *vapor;
    }
    profile.name = client_.readIfAvailable(fields::profileName(slot)).value_or("");
    profile.celsius = client_.read(fields::profileTemperature(slot));
    profile.seconds = client_.read(fields::profileTime(slot));
    return profile;
}

namespace {
// Puffco's app uses list 0 as scratch, 1-4 for profiles and 5-6 for the lantern.
uint8_t profileList(int slot) { return static_cast<uint8_t>(slot + 1); }
}  // namespace

std::optional<StoredLight> PeakPro::readLight(int slot) {
    auto value = client_.readAllIfAvailable(fields::profileLight(slot), 4096);
    if (!value) return std::nullopt;
    const auto lists = LightPattern::listsInPointer(*value);
    if (lightFormat(*value) != LightFormat::shortForm || !lists) return StoredLight{*value};
    return StoredLight{
        *value,
        client_.readAllIfAvailable(fields::colorList(lists->first)),
        client_.readAllIfAvailable(fields::offsetList(lists->second)),
    };
}

void PeakPro::setProfileLight(int slot, const ProfileLight& light) {
    if (!limits::isSlot(slot)) throw PeakError(PeakError::Kind::invalidSlot);
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    if (light.layout != lightLayout_) throw PeakError(PeakError::Kind::lightsNotSupported);
    requireNotHeating();
    const auto stored = client_.readAllIfAvailable(fields::profileLight(slot));
    const auto format = stored ? lightFormat(*stored) : std::nullopt;
    if (!format) throw PeakError(PeakError::Kind::lightsNotSupported);

    Bytes value;
    if (*format == LightFormat::lamp) {
        value = light.lamp();
    } else if (light.isOneColor()) {
        value = light.singleColor();
    } else {
        const auto list = profileList(slot);
        client_.writeAll(fields::colorList(list), light.colorList());
        client_.writeAll(fields::offsetList(list), light.offsetList());
        value = light.pointer(list);
    }
    writeLightValue(slot, value, *format);
    const auto saved = reload(slot);
    if (!light.looksLike(saved.light)) throw PeakError(PeakError::Kind::notSaved);
}

std::optional<PeakError::Kind> SavedProfile::problem() const {
    if (!limits::allowsCelsius(celsius)) return PeakError::Kind::temperatureOutOfRange;
    if (!limits::allowsSeconds(seconds)) return PeakError::Kind::timeOutOfRange;
    if (name.size() > limits::profileNameBytes) return PeakError::Kind::nameTooLong;
    if (boost && (!boost->isValid() || celsius + boost->celsius() > limits::maxCelsius + limits::tolerance)) {
        return PeakError::Kind::boostOutOfRange;
    }
    return std::nullopt;
}

SavedProfile SavedProfile::copying(const HeatProfile& profile) {
    SavedProfile saved;
    saved.id = newProfileId();
    saved.name = profile.name;
    saved.celsius = profile.celsius;
    saved.seconds = profile.seconds;
    saved.vapor = profile.vapor;
    saved.boost = profile.boost;
    saved.light = profile.storedLight;
    return saved;
}

std::string newProfileId() {
    uint8_t bytes[16] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        throw std::runtime_error("No random numbers.");
    }
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0F) | 0x40);
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3F) | 0x80);
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out += '-';
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 0x0F];
    }
    return out;
}

void PeakPro::replaceProfile(int slot, const SavedProfile& saved) {
    if (!limits::isSlot(slot)) throw PeakError(PeakError::Kind::invalidSlot);
    if (const auto problem = saved.problem()) throw PeakError(*problem);
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    requireNotHeating();
    if (snapshot().cleaningCelsius) throw PeakError(PeakError::Kind::notDuringCleaning);
    restoreProfile();

    const auto stored = readProfile(slot);
    const auto vapor = stored.vapor && saved.vapor ? saved.vapor : stored.vapor;
    const auto boost = stored.boost && saved.boost ? saved.boost : stored.boost;
    if (boost && saved.celsius + boost->celsius() > limits::maxCelsius + limits::tolerance) {
        throw PeakError(PeakError::Kind::boostOutOfRange);
    }

    // First, because it's the only part the device may refuse.
    if (saved.light) writeStoredLight(slot, *saved.light);
    if (stored.celsius != saved.celsius) client_.write(fields::profileTemperature(slot), saved.celsius);
    if (stored.seconds != saved.seconds) client_.write(fields::profileTime(slot), saved.seconds);
    if (stored.name != saved.name) client_.write(fields::profileName(slot), saved.name);
    if (vapor && vapor != stored.vapor) client_.write(fields::profileVapor(slot), *vapor);
    if (boost && boost != stored.boost) {
        client_.write(fields::profileBoostHeat(slot), boost->fahrenheit);
        client_.write(fields::profileBoostTime(slot), boost->seconds);
    }

    const auto now = reload(slot);
    const bool matches = isClose(now.celsius, saved.celsius) && isClose(now.seconds, saved.seconds) &&
                         now.name == saved.name && (!vapor || (now.vapor && isClose(*now.vapor, *vapor))) &&
                         (!boost || (now.boost && isClose(now.boost->fahrenheit, boost->fahrenheit) &&
                                     isClose(now.boost->seconds, boost->seconds)));
    if (!matches || (saved.light && !hasLight(now, *saved.light, slot))) throw PeakError(PeakError::Kind::notSaved);
}

void PeakPro::writeStoredLight(int slot, const StoredLight& light) {
    const auto stored = client_.readAllIfAvailable(fields::profileLight(slot));
    const auto format = stored ? lightFormat(*stored) : std::nullopt;
    if (!format) throw PeakError(PeakError::Kind::lightsNotSupported);
    if (light.format() != format) {
        if (const auto pattern = light.pattern(lightLayout_)) return writeStoredLight(slot, pattern->stored(*format));
        const auto zones = light.light(lightLayout_);
        if (!zones) throw PeakError(PeakError::Kind::lightsNotSupported);
        Bytes value;
        if (*format == LightFormat::lamp) {
            value = zones->lamp();
        } else if (zones->isOneColor()) {
            value = zones->singleColor();
        } else {
            const auto list = profileList(slot);
            client_.writeAll(fields::colorList(list), zones->colorList());
            client_.writeAll(fields::offsetList(list), zones->offsetList());
            value = zones->pointer(list);
        }
        return writeLightValue(slot, value, *format);
    }
    const auto list = profileList(slot);
    if (light.colors && light.offsets) {
        client_.writeAll(fields::colorList(list), *light.colors);
        client_.writeAll(fields::offsetList(list), *light.offsets);
    }
    writeLightValue(slot, light.valueInList(list), *format);
}

bool PeakPro::hasLight(const HeatProfile& profile, const StoredLight& light, int slot) const {
    if (!profile.storedLight || light.format() != profile.storedLight->format()) return true;
    // The device may leave old bytes after a shorter value.
    const auto expected = light.valueInList(profileList(slot));
    const auto& value = profile.storedLight->value;
    return value.size() >= expected.size() && std::equal(expected.begin(), expected.end(), value.begin()) &&
           profile.storedLight->colors == light.colors && profile.storedLight->offsets == light.offsets;
}

void PeakPro::writeLightValue(int slot, const Bytes& value, LightFormat format) {
    client_.writeAll(fields::profileLight(slot), value);
    if (format != LightFormat::shortForm) return;
    // Some firmware has separate colors for preheat and session. 255 or all zeros means unused.
    for (const auto& field : fields::profileStageLights(slot)) {
        const auto stage = client_.readAllIfAvailable(field);
        if (!stage || lightFormat(*stage) != LightFormat::shortForm || (*stage)[3] == 255) continue;
        if (std::all_of(stage->begin(), stage->end(), [](uint8_t byte) { return byte == 0; })) continue;
        client_.writeAll(field, value);
    }
}

void PeakPro::requireIdle() {
    if (readOnly_) throw PeakError(PeakError::Kind::readOnly);
    if (snapshot().connection != Connection::connected) throw PeakError(PeakError::Kind::notConnected);
    requireNotHeating();
}

void PeakPro::setChargeLimit(float percent) {
    if (percent < 50 || percent > 100) throw PeakError(PeakError::Kind::invalidChargeLimit);
    requireIdle();
    client_.write(fields::chargeLimit, percent);
    readBattery();
    if (std::abs(snapshot().chargeLimit.value_or(100) - percent) >= 1) throw PeakError(PeakError::Kind::notSaved);
}

void PeakPro::setStealth(bool on) {
    requireIdle();
    client_.write(fields::stealth, static_cast<uint8_t>(on ? 1 : 0));
    ++settingsChanges_;
    update([&](PeakSnapshot& s) { s.settings.stealth = on; });
}

void PeakPro::setBrightness(float level) {
    const auto value = static_cast<uint8_t>(std::lround(std::clamp(level, 0.15f, 1.0f) * 255));
    requireIdle();
    client_.write(fields::brightness, Bytes(4, value));
    ++settingsChanges_;
    update([&](PeakSnapshot& s) { s.settings.brightness = value / 255.0f; });
}

void PeakPro::lanternOn(std::optional<LightColor> color) {
    requireIdle();
    if (color) client_.write(fields::lanternColor, *color);
    client_.write(fields::lantern, uint8_t{1});
    client_.write(fields::lanternTime, 7200.0f);
    ++settingsChanges_;
    update([&](PeakSnapshot& s) {
        s.settings.lanternOn = true;
        if (color) s.settings.lanternColor = color;
    });
}

void PeakPro::lanternOff() {
    requireIdle();
    client_.write(fields::lantern, uint8_t{0});
    ++settingsChanges_;
    update([](PeakSnapshot& s) { s.settings.lanternOn = false; });
}

void PeakPro::setReadyProfile(std::optional<int> slot) {
    if (slot && !limits::isSlot(*slot)) throw PeakError(PeakError::Kind::invalidSlot);
    requireIdle();
    client_.write(fields::readyProfile, static_cast<float>(slot.value_or(-1)));
    ++settingsChanges_;
    update([&](PeakSnapshot& s) { s.settings.readySlot = slot; });
}

void PeakPro::rename(const std::string& name) {
    if (name.size() > limits::deviceNameBytes) throw PeakError(PeakError::Kind::nameTooLong);
    requireIdle();
    client_.write(fields::name, name);
    update([&](PeakSnapshot& s) { s.info.name = name; });
}

void PeakPro::sleep() {
    requireNotHeating();
    client_.write(fields::mode, ModeCommand::sleep);
}

void PeakPro::startPolling() {
    stopPolling();
    {
        std::lock_guard lock(pollMutex_);
        pollStop_ = false;
    }
    polling_ = std::thread([this] {
        while (true) {
            const auto pause = poll();
            std::unique_lock lock(pollMutex_);
            if (!pause) return;
            pollWake_.wait_for(lock, *pause, [this] { return pollStop_ || pollNow_; });
            if (pollStop_) return;
            pollNow_ = false;
        }
    });
}

void PeakPro::stopPolling() {
    {
        std::lock_guard lock(pollMutex_);
        pollStop_ = true;
    }
    pollWake_.notify_all();
    if (!polling_.joinable()) return;
    // Called from the observer on the polling thread itself.
    if (polling_.get_id() == std::this_thread::get_id()) {
        polling_.detach();
    } else {
        polling_.join();
    }
}

std::optional<std::chrono::milliseconds> PeakPro::poll() {
    try {
        const auto before = snapshot().state;
        const float celsius = client_.read(fields::temperature);
        const auto state = readState();
        if (state != before || isHeating(state)) lastUse_ = ticks(Clock::now());
        // Lost readings count from here, not from a read at a slower pace.
        if (isHeating(state) && !isHeating(before)) lastReading_ = ticks(Clock::now());
        const float target = client_.read(fields::target);
        lastReading_ = ticks(Clock::now());
        failedPolls_ = 0;
        update([&](PeakSnapshot& s) {
            s.celsius = celsius;
            s.targetCelsius = target;
        });
        if (isHeating(state) && celsius >= limits::cutoffCelsius) {
            stopForFault(PeakSnapshot::Fault::tooHot);
        } else if (isHeating(state)) {
            const float elapsed = client_.read(fields::elapsed);
            const float total = client_.read(fields::total);
            update([&](PeakSnapshot& s) {
                s.elapsed = elapsed;
                s.total = total;
            });
            watchCleaning(state, target, elapsed);
        } else {
            watchCleaning(state, target, std::nullopt);
            update([&](PeakSnapshot& s) {
                s.elapsed.reset();
                s.total.reset();
                if (state != PeakState::unknown) s.stopUnconfirmed = false;
            });
            Polling polling;
            {
                std::lock_guard lock(pollMutex_);
                polling = pollingPace_;
            }
            if (lastSlowPoll_ == 0 || since(lastSlowPoll_) > polling.settings) {
                readBattery();
                readSettings();
            } else if (since(lastBatteryPoll_) > polling.battery) {
                readBatteryQuickly();
            }
        }
    } catch (const std::exception& error) {
        const auto* lorax = dynamic_cast<const LoraxError*>(&error);
        if (lorax && lorax->kind == LoraxError::Kind::notConnected) {
            update([](PeakSnapshot& s) { s.connection = Connection::disconnected; });
            return std::nullopt;
        }
        // Anything else counts as a missed reading, so a heating bowl still gets stopped.
        const int failed = ++failedPolls_;
        if (isHeating(snapshot().state) && failed >= 2 && since(lastReading_) > 4s) {
            stopForFault(PeakSnapshot::Fault::lostReadings);
        }
    }
    return pace();
}

std::chrono::milliseconds PeakPro::pace() {
    const auto s = snapshot();
    std::lock_guard lock(pollMutex_);
    isIdlePace_ = false;
    // Cleaning counts readings, so it never goes slower than usual.
    if (isHeating(s.state)) return s.cleaningCelsius ? std::min(pollingPace_.heating, Polling{}.heating) : pollingPace_.heating;
    // The state can take a moment to change after a start, and cleaning is watched all the way.
    if (s.cleaningCelsius || since(lastStart_) < 10s) return std::min(pollingPace_.normal, Polling{}.normal);
    if (since(lastUse_) < pollingPace_.idleAfter) return pollingPace_.normal;
    isIdlePace_ = true;
    return pollingPace_.idle;
}

void PeakPro::stopForFault(PeakSnapshot::Fault fault) {
    if (readOnly_) return;
    update([&](PeakSnapshot& s) { s.fault = fault; });
    try {
        stop();
    } catch (...) {
    }
}

void PeakPro::readBatteryQuickly() {
    lastBatteryPoll_ = ticks(Clock::now());
    const auto battery = client_.readIfAvailable(fields::battery);
    const auto chargeCode = client_.readIfAvailable(fields::chargeState);
    const auto charge = chargeCode ? chargeState(*chargeCode) : ChargeState::unknown;
    const auto sourceCode = client_.readIfAvailable(fields::chargeSource);
    const auto source = sourceCode ? chargeSource(*sourceCode) : ChargeSource::unknown;
    const auto before = snapshot();
    if (charge != before.charge || source != before.chargeSource) {
        readBattery();
        return;
    }
    update([&](PeakSnapshot& s) { s.battery = battery; });
}

void PeakPro::readBattery() {
    lastBatteryPoll_ = ticks(Clock::now());
    const auto battery = client_.readIfAvailable(fields::battery);
    const auto chargeCode = client_.readIfAvailable(fields::chargeState);
    const auto charge = chargeCode ? chargeState(*chargeCode) : ChargeState::unknown;
    const auto sourceCode = client_.readIfAvailable(fields::chargeSource);
    const auto source = sourceCode ? chargeSource(*sourceCode) : ChargeSource::unknown;
    auto limit = client_.readIfAvailable(fields::chargeLimit);
    if (limit && (*limit < 20 || *limit > 100)) limit.reset();
    const bool isCharging = charge == ChargeState::charging || charge == ChargeState::toppingUp;
    std::optional<float> timeToFull;
    if (isCharging) {
        timeToFull = client_.readIfAvailable(fields::timeToFull);
        if (timeToFull && (*timeToFull < 30 || *timeToFull > 43'200)) timeToFull.reset();
    }
    std::optional<int> sessions;
    if (const auto value = client_.readIfAvailable(fields::sessionsLeft); value && *value >= 0 && *value <= 500) {
        sessions = static_cast<int>(std::lround(*value));
    }
    const auto dabs = client_.readIfAvailable(fields::totalDabs);
    lastSlowPoll_ = ticks(Clock::now());
    update([&](PeakSnapshot& s) {
        if (dabs) s.info.totalDabs = static_cast<int>(std::lround(*dabs));
        s.battery = battery;
        s.charge = charge;
        s.chargeSource = source;
        s.chargeLimit = limit && *limit < 99.5f ? limit : std::nullopt;
        s.canLimitCharge = limit.has_value();
        s.timeToFull = timeToFull;
        s.sessionsLeft = sessions;
    });
}

PeakState PeakPro::readState(bool urgent) {
    const auto state = peakState(client_.read(fields::state, urgent));
    update([&](PeakSnapshot& s) {
        if (s.state != state) {
            s.elapsed.reset();
            s.total.reset();
        }
        s.state = state;
    });
    return state;
}

void PeakPro::requireNotHeating() {
    if (isHeating(readState())) throw PeakError(PeakError::Kind::stillHeating);
}

}  // namespace puffy
