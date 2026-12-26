#include "device/battery_learner.h"

#include <algorithm>
#include <cmath>

namespace puffy::battery {

namespace {

// Under load the reading sags, then comes back up a little.
constexpr double settleSeconds = 60;
constexpr double sameSessionSeconds = 45;
constexpr float mostPerSession = 50;
// More dabs than this between connections is too long a stretch to trust.
constexpr int mostMissed = 100;
// The Peak reports fractions of a %, but shorter stretches are still mostly noise.
constexpr double idleShortest = 1800;
constexpr double idlePart = 4 * 3600;
// Away longer than this, the Peak may have switched itself off.
constexpr double idleLongest = 14 * 24 * 3600;
constexpr size_t idleUsed = 30;

bool overlaps(const IdleSample& a, const IdleSample& b) { return a.startDate < b.date && b.startDate < a.date; }

bool hasRange(const Sample& s) { return s.startDabs && s.endDabs && *s.endDabs > *s.startDabs; }

// One device's own samples never share dabs, so overlapping dab counts mean the same use. Without
// counts, sessions close together only match when two devices measured them.
bool isSameUse(const Sample& a, const Sample& b) {
    if (hasRange(a) && hasRange(b)) return *a.startDabs < *b.endDabs && *b.startDabs < *a.endDabs;
    return a.from != b.from && a.kind == Sample::Kind::watched && b.kind == Sample::Kind::watched &&
           std::abs(a.date - b.date) < sameSessionSeconds;
}

}  // namespace

int Sample::sessions() const {
    if (kind == Kind::missed && startDabs && endDabs) return std::max(0, *endDabs - *startDabs);
    return 1;
}

void PeakRecord::add(Sample sample) {
    const auto at = std::upper_bound(samples.begin(), samples.end(), sample.date,
                                     [](double date, const Sample& s) { return date < s.date; });
    samples.insert(at, std::move(sample));
    if (samples.size() > samplesKept) samples.erase(samples.begin(), samples.end() - samplesKept);
}

void PeakRecord::add(IdleSample sample) {
    const auto at = std::upper_bound(idle.begin(), idle.end(), sample.date,
                                     [](double date, const IdleSample& s) { return date < s.date; });
    idle.insert(at, std::move(sample));
    if (idle.size() > samplesKept) idle.erase(idle.begin(), idle.end() - samplesKept);
}

void PeakRecord::startOver(double now) {
    resetAt = now;
    samples.clear();
    idle.clear();
}

int PeakRecord::merge(const PeakRecord& other) {
    if (other.resetAt && (!resetAt || *other.resetAt > *resetAt)) resetAt = other.resetAt;
    if (resetAt) {
        std::erase_if(samples, [this](const Sample& s) { return s.date < *resetAt; });
        std::erase_if(idle, [this](const IdleSample& s) { return s.startDate < *resetAt; });
    }
    int added = 0;
    for (const auto& incoming : other.samples) {
        if (resetAt && incoming.date < *resetAt) continue;
        if (std::any_of(samples.begin(), samples.end(), [&](const Sample& s) { return s.id == incoming.id; })) continue;
        const auto same =
            std::find_if(samples.begin(), samples.end(), [&](const Sample& s) { return isSameUse(s, incoming); });
        if (same == samples.end()) {
            add(incoming);
            ++added;
        } else if (incoming.sessions() < same->sessions()) {
            samples.erase(same);
            add(incoming);
            ++added;
        }
    }
    for (const auto& incoming : other.idle) {
        if (resetAt && incoming.startDate < *resetAt) continue;
        if (std::any_of(idle.begin(), idle.end(), [&](const IdleSample& s) { return s.id == incoming.id; })) continue;
        // While one device was away the other may have been connected, so it wasn't really idle.
        const auto clash = [&](const IdleSample& s) { return s.from != incoming.from && overlaps(s, incoming); };
        const bool keepIncoming = std::none_of(idle.begin(), idle.end(), [&](const IdleSample& s) {
            return clash(s) && !(incoming.connected && !s.connected);
        });
        if (!keepIncoming) continue;
        std::erase_if(idle, [&](const IdleSample& s) { return clash(s); });
        add(incoming);
        ++added;
    }
    return added;
}

std::optional<float> Estimate::connectionCost() const {
    if (!idleConnected || !idleAway) return std::nullopt;
    return std::max(0.0f, *idleConnected - *idleAway);
}

Estimate estimate(const PeakRecord& record, std::optional<float> battery, std::optional<int> deviceSessionsLeft) {
    std::vector<const Sample*> recent;
    for (const auto& s : record.samples) {
        if (!record.resetAt || s.date >= *record.resetAt) recent.push_back(&s);
    }
    if (recent.size() > samplesUsed) recent.erase(recent.begin(), recent.end() - samplesUsed);

    Estimate result;
    for (bool connected : {true, false}) {
        double used = 0;
        double hours = 0;
        size_t count = 0;
        for (auto it = record.idle.rbegin(); it != record.idle.rend() && count < idleUsed; ++it) {
            if (it->connected != connected || (record.resetAt && it->startDate < *record.resetAt)) continue;
            used += it->used();
            hours += it->hours();
            ++count;
        }
        const auto rate = hours >= idleHoursNeeded ? std::optional(std::max(0.0f, static_cast<float>(used / hours)))
                                                   : std::nullopt;
        (connected ? result.idleConnectedHours : result.idleAwayHours) = hours;
        (connected ? result.idleConnected : result.idleAway) = rate;
    }
    // The Peak also drained while it sat unused, which isn't the sessions' doing.
    const auto usedBy = [&](const Sample* s) {
        if (s->kind != Sample::Kind::missed || !s->startDate || !result.idleAway) return s->used();
        const double idle = *result.idleAway * (s->date - *s->startDate) / 3600;
        return std::max(0.0f, s->used() - static_cast<float>(idle));
    };

    for (const auto* s : recent) result.sessionsSeen += s->sessions();
    if (result.sessionsSeen < sessionsNeeded) return result;

    std::vector<std::pair<const Sample*, double>> weighted;
    double weight = 1;
    for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
        if ((*it)->sessions() > 0) weighted.push_back({*it, weight});
        weight *= 0.9;
    }
    // Leave out the highest and lowest tenth, so one odd reading doesn't move it.
    const size_t trim = weighted.size() / 10;
    if (trim > 0) {
        std::sort(weighted.begin(), weighted.end(), [&](const auto& a, const auto& b) {
            return usedBy(a.first) / a.first->sessions() < usedBy(b.first) / b.first->sessions();
        });
        weighted.erase(weighted.end() - trim, weighted.end());
        weighted.erase(weighted.begin(), weighted.begin() + trim);
    }
    double used = 0;
    double sessions = 0;
    for (const auto& [s, w] : weighted) {
        used += w * usedBy(s);
        sessions += w * s->sessions();
    }
    if (sessions <= 0) return result;
    // A floor, so readings that didn't move can't promise endless sessions.
    const float perSession = std::max(0.25f, static_cast<float>(used / sessions));
    result.perSession = perSession;
    if (battery) {
        const float left = std::max(0.0f, *battery - limits::minimumBattery);
        result.sessionsLeft = std::min(999, static_cast<int>(left / perSession));
        if (deviceSessionsLeft && *deviceSessionsLeft > 0 && left >= 5) {
            const float assumed = left / static_cast<float>(*deviceSessionsLeft);
            result.health = std::clamp(assumed / perSession, 0.0f, 1.0f);
        }
    }
    return result;
}

bool isPluggedIn(const PeakSnapshot& s) {
    switch (s.charge) {
    case ChargeState::charging:
    case ChargeState::toppingUp:
    case ChargeState::full:
    case ChargeState::pausedForTemperature: return true;
    default: break;
    }
    return s.chargeSource == ChargeSource::usb || s.chargeSource == ChargeSource::wireless ||
           s.chargeSource == ChargeSource::powerDock;
}

Learner::Learner(Book book) : book_(std::move(book)) {}

Estimate Learner::estimate(const PeakSnapshot& snapshot) const {
    const auto found = book_.peaks.find(snapshot.info.serialNumber);
    if (snapshot.info.serialNumber.empty() || found == book_.peaks.end()) return {};
    return battery::estimate(found->second, snapshot.battery, snapshot.sessionsLeft);
}

bool Learner::follow(const PeakSnapshot& snapshot, double now) {
    const auto& serial = snapshot.info.serialNumber;
    if (snapshot.connection != PeakSnapshot::Connection::connected || serial.empty()) {
        if (!connected_) return false;
        // Can't be measured once the link is down. The next connection counts it as missed.
        connected_ = false;
        checkedMissed_ = false;
        session_.reset();
        auto& record = book_.peaks[serial_];
        const bool changed = endIdle(record) || record.lastSeen.has_value();
        if (changed) seenSavedAt_ = now;
        return changed;
    }
    if (!connected_ || serial != serial_) {
        if (connected_ && idle_) endIdle(book_.peaks[serial_]);
        idle_.reset();
        serial_ = serial;
        connected_ = true;
        checkedMissed_ = false;
        session_.reset();
        if (isHeating(snapshot.state)) session_ = Session{.spoiled = true};
    }
    if (!snapshot.battery || snapshot.state == PeakState::unknown) return false;

    auto& record = book_.peaks[serial_];
    const float percent = *snapshot.battery;
    const bool pluggedIn = isPluggedIn(snapshot);
    bool changed = false;

    if (isHeating(snapshot.state)) {
        changed = endIdle(record);
        // Heating again before the last one settled. The battery isn't read while heating, so this is its end.
        if (session_ && session_->endedAt) changed = finish(record, snapshot, now) || changed;
        if (!session_) session_ = Session{.startPercent = percent, .startDabs = snapshot.info.totalDabs};
        if (pluggedIn || snapshot.cleaningCelsius) session_->spoiled = true;
        if (snapshot.targetCelsius) session_->celsius = snapshot.targetCelsius;
        if (snapshot.state == PeakState::active && snapshot.elapsed) {
            session_->seconds = std::max(session_->seconds, *snapshot.elapsed);
        }
        return changed;
    }

    if (session_) {
        if (!session_->endedAt) session_->endedAt = now;
        if (pluggedIn) session_->spoiled = true;
        if (now - *session_->endedAt < settleSeconds) return false;
        changed = finish(record, snapshot, now);
    }

    const auto dabs = snapshot.info.totalDabs;
    if (!dabs) return changed;
    if (!checkedMissed_) {
        changed = checkMissed(record, snapshot, now) || changed;
        checkedMissed_ = true;
    }
    const LastSeen seen{now, percent, *dabs, pluggedIn};
    // The date moves every reading. Saving it every ten minutes is enough.
    if (!record.lastSeen || record.lastSeen->percent != seen.percent || record.lastSeen->dabs != seen.dabs ||
        record.lastSeen->pluggedIn != seen.pluggedIn || now - seenSavedAt_ >= 600) {
        changed = true;
    }
    record.lastSeen = seen;
    changed = followIdle(record, percent, *dabs, pluggedIn || snapshot.settings.lanternOn == true, now) || changed;
    if (changed) seenSavedAt_ = now;
    return changed;
}

bool Learner::followIdle(PeakRecord& record, float percent, int dabs, bool busy, double now) {
    bool changed = false;
    if (busy || (idle_ && (idle_->dabs != dabs || percent > idle_->startPercent))) changed = endIdle(record);
    if (busy) return changed;
    if (!idle_) {
        idle_ = IdleRun{now, percent, dabs, now, percent};
        return changed;
    }
    idle_->lastDate = now;
    idle_->lastPercent = percent;
    if (now - idle_->startDate >= idlePart) {
        changed = endIdle(record) || changed;
        idle_ = IdleRun{now, percent, dabs, now, percent};
    }
    return changed;
}

bool Learner::endIdle(PeakRecord& record) {
    if (!idle_) return false;
    const auto run = *idle_;
    idle_.reset();
    if (run.lastDate - run.startDate < idleShortest || run.lastPercent > run.startPercent) return false;
    IdleSample sample;
    sample.id = newProfileId();
    sample.connected = true;
    sample.startDate = run.startDate;
    sample.date = run.lastDate;
    sample.startPercent = run.startPercent;
    sample.endPercent = run.lastPercent;
    record.add(std::move(sample));
    return true;
}

bool Learner::finish(PeakRecord& record, const PeakSnapshot& snapshot, double now) {
    const auto session = *session_;
    session_.reset();
    if (session.spoiled || session.seconds <= 0) return false;
    const float end = *snapshot.battery;
    const float used = session.startPercent - end;
    if (used < 0 || used > mostPerSession) return false;
    Sample sample;
    sample.id = newProfileId();
    sample.kind = Sample::Kind::watched;
    sample.date = now;
    sample.startPercent = session.startPercent;
    sample.endPercent = end;
    sample.startDabs = session.startDabs;
    sample.endDabs = snapshot.info.totalDabs;
    sample.celsius = session.celsius;
    sample.seconds = std::round(session.seconds);
    record.add(std::move(sample));
    return true;
}

bool Learner::checkMissed(PeakRecord& record, const PeakSnapshot& snapshot, double now) {
    if (!record.lastSeen) return false;
    const auto last = *record.lastSeen;
    if (record.resetAt && last.date < *record.resetAt) return false;
    if (last.pluggedIn || isPluggedIn(snapshot)) return false;
    const int sessions = *snapshot.info.totalDabs - last.dabs;
    const float used = last.percent - *snapshot.battery;
    if (sessions == 0) {
        const double away = now - last.date;
        if (used < 0 || away < idleShortest || away > idleLongest) return false;
        IdleSample sample;
        sample.id = newProfileId();
        sample.connected = false;
        sample.startDate = last.date;
        sample.date = now;
        sample.startPercent = last.percent;
        sample.endPercent = *snapshot.battery;
        record.add(std::move(sample));
        return true;
    }
    if (sessions <= 0 || sessions > mostMissed || used < 0 || used / sessions > mostPerSession) return false;
    Sample sample;
    sample.id = newProfileId();
    sample.kind = Sample::Kind::missed;
    sample.date = now;
    sample.startDate = last.date;
    sample.startPercent = last.percent;
    sample.endPercent = *snapshot.battery;
    sample.startDabs = last.dabs;
    sample.endDabs = *snapshot.info.totalDabs;
    record.add(std::move(sample));
    return true;
}

}  // namespace puffy::battery
