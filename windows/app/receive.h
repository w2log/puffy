#pragma once

#include "transfer/saved_profiles.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

class ProfileShelf {
public:
    explicit ProfileShelf(std::filesystem::path file) : library_(std::move(file)) {}

    std::vector<puffy::SavedProfile> profiles() {
        std::lock_guard lock(mutex_);
        return library_.profiles();
    }
    void add(const std::vector<puffy::SavedProfile>& received) {
        std::lock_guard lock(mutex_);
        library_.add(received);
    }
    void remove(const std::string& id) {
        std::lock_guard lock(mutex_);
        library_.remove(id);
    }

private:
    std::mutex mutex_;
    puffy::saved::Library library_;
};

class ProfileReceiver {
public:
    enum class Step { idle, searching, connecting, comparing, done, failed };

    struct View {
        Step step = Step::idle;
        std::wstring code;
        std::wstring message;
        int received = 0;
        std::vector<std::pair<std::string, std::string>> skipped;
    };

    // `changed` is called on any thread after every step.
    ProfileReceiver(ProfileShelf& shelf, std::function<void()> changed);
    ~ProfileReceiver();

    void start();
    void cancel();
    void dismiss();
    View view();

private:
    void run();
    void set(Step step, std::wstring message = L"");

    ProfileShelf& shelf_;
    std::function<void()> changed_;
    std::thread thread_;
    std::atomic<bool> cancelled_{false};

    std::mutex mutex_;
    std::condition_variable arrived_;
    std::deque<puffy::Bytes> pieces_;
    bool dropped_ = false;
    View view_;
};

class ProfileSender {
public:
    enum class Step { idle, searching, connecting, comparing, sending, done, failed };

    struct View {
        Step step = Step::idle;
        std::wstring code;
        std::wstring message;
        int sent = 0;
        int kept = 0;
    };

    // `changed` is called on any thread after every step.
    explicit ProfileSender(std::function<void()> changed);
    ~ProfileSender();

    void start(std::vector<puffy::SavedProfile> profiles);
    void confirm();
    void cancel();
    void dismiss();
    View view();

private:
    void run(puffy::Bytes payload);
    void set(Step step, std::wstring message = L"");

    std::function<void()> changed_;
    std::thread thread_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> confirmed_{false};

    std::mutex mutex_;
    std::condition_variable arrived_;
    std::deque<puffy::Bytes> pieces_;
    bool dropped_ = false;
    View view_;
};
