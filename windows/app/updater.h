#pragma once

#include "config/config.h"
#include "update/release.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

// Looks for a newer Puffy Companion on GitHub and downloads its setup. Never installs by itself: the
// window decides when, because that closes Puffy.
class Updater {
public:
    enum class Step { idle, checking, current, available, downloading, ready, failed };

    struct View {
        Step step = Step::idle;
        std::string version;
        std::wstring message;
    };

    // `changed` is called on the updater's thread. Downloads go in `folder`.
    void start(std::filesystem::path folder, std::function<void()> changed);
    // Doesn't wait for a request that's under way.
    void stop();

    void configure(puffy::config::Updates mode, std::chrono::hours every);
    // This version already failed to install once, so it's only downloaded when someone asks.
    void skip(const std::string& version);
    void check();
    void download();
    View view() const;

    // The setup, once it's downloaded and still matches GitHub's SHA-256.
    std::filesystem::path verifiedSetup();

private:
    struct Shared;
    static void run(std::shared_ptr<Shared> shared);
    std::shared_ptr<Shared> shared_;
};
