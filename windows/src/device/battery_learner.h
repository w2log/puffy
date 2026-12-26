#pragma once

#include "device/peak_pro.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

// Learns how much charge a session takes on each Peak. The Peak's own estimate seems to assume a new
// battery. Dates are Unix seconds.
namespace puffy::battery {

struct Sample {
    enum class Kind { watched, missed };

    std::string id;
    std::string from = "pc";
    Kind kind = Kind::watched;
    double date = 0;
    // Missed only: when the stretch began, so idle drain over it can be taken off.
    std::optional<double> startDate;
    float startPercent = 0;
    float endPercent = 0;
    std::optional<int> startDabs;
    std::optional<int> endDabs;
    // Watched sessions only.
    std::optional<float> celsius;
    std::optional<float> seconds;

    bool operator==(const Sample&) const = default;

    float used() const { return startPercent - endPercent; }
    int sessions() const;
};

// Battery lost while the Peak sat unused and unplugged. Connected minus disconnected is roughly what
// the radio and Puffy's polling cost.
struct IdleSample {
    std::string id;
    std::string from = "pc";
    bool connected = true;
    double startDate = 0;
    double date = 0;
    float startPercent = 0;
    float endPercent = 0;

    bool operator==(const IdleSample&) const = default;

    float used() const { return startPercent - endPercent; }
    double hours() const { return (date - startDate) / 3600; }
};

struct LastSeen {
    double date = 0;
    float percent = 0;
    int dabs = 0;
    bool pluggedIn = false;

    bool operator==(const LastSeen&) const = default;
};

struct PeakRecord {
    std::optional<double> resetAt;
    std::vector<Sample> samples;
    std::vector<IdleSample> idle;
    std::optional<LastSeen> lastSeen;

    bool operator==(const PeakRecord&) const = default;

    // Skips samples already here, including the same use measured twice. Returns how many were added.
    int merge(const PeakRecord& other);
    void add(Sample sample);
    void add(IdleSample sample);
    void startOver(double now);
};

struct Book {
    std::map<std::string, PeakRecord> peaks;

    bool operator==(const Book&) const = default;
};

inline constexpr int sessionsNeeded = 5;
inline constexpr size_t samplesUsed = 30;
inline constexpr size_t samplesKept = 100;
inline constexpr double idleHoursNeeded = 2;

struct Estimate {
    int sessionsSeen = 0;
    std::optional<float> perSession;
    std::optional<int> sessionsLeft;
    // 0 to 1, a rough guess from the Peak's own estimate.
    std::optional<float> health;
    // % an hour while unused and unplugged.
    std::optional<float> idleConnected;
    std::optional<float> idleAway;
    double idleConnectedHours = 0;
    double idleAwayHours = 0;
    std::optional<float> connectionCost() const;
};

// `deviceSessionsLeft` is the Peak's own figure, for the health guess.
Estimate estimate(const PeakRecord& record, std::optional<float> battery, std::optional<int> deviceSessionsLeft);

// Not thread safe.
class Learner {
public:
    explicit Learner(Book book = {});

    // True when the book changed and should be saved.
    bool follow(const PeakSnapshot& snapshot, double now);

    const Book& book() const { return book_; }
    Book& book() { return book_; }
    Estimate estimate(const PeakSnapshot& snapshot) const;

private:
    struct Session {
        float startPercent = 0;
        std::optional<int> startDabs;
        std::optional<float> celsius;
        float seconds = 0;
        bool spoiled = false;
        std::optional<double> endedAt;
    };

    struct IdleRun {
        double startDate = 0;
        float startPercent = 0;
        int dabs = 0;
        double lastDate = 0;
        float lastPercent = 0;
    };

    bool finish(PeakRecord& record, const PeakSnapshot& snapshot, double now);
    bool checkMissed(PeakRecord& record, const PeakSnapshot& snapshot, double now);
    bool endIdle(PeakRecord& record);
    bool followIdle(PeakRecord& record, float percent, int dabs, bool pluggedIn, double now);

    Book book_;
    std::string serial_;
    bool connected_ = false;
    bool checkedMissed_ = false;
    std::optional<Session> session_;
    std::optional<IdleRun> idle_;
    double seenSavedAt_ = 0;
};

bool isPluggedIn(const PeakSnapshot& snapshot);

}  // namespace puffy::battery
