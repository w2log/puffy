#include "receive.h"

#include "text.h"
#include "transfer/phone_link.h"
#include "transfer/transfer.h"

#include <windows.h>

#include <winrt/base.h>

using namespace puffy;
using namespace std::chrono_literals;

namespace {

std::string computerName() {
    wchar_t name[256];
    DWORD size = 256;
    if (!GetComputerNameExW(ComputerNamePhysicalDnsHostname, name, &size)) return "PC";
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, name, static_cast<int>(size), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, name, static_cast<int>(size), out.data(), bytes, nullptr, nullptr);
    return out;
}

// The iPhone gives up after 2 minutes too.
constexpr auto searchLimit = 90s;
constexpr auto exchangeLimit = 3min;

}  // namespace

ProfileReceiver::ProfileReceiver(ProfileShelf& shelf, std::function<void()> changed)
    : shelf_(shelf), changed_(std::move(changed)) {}

ProfileReceiver::~ProfileReceiver() {
    cancelled_ = true;
    arrived_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ProfileReceiver::start() {
    {
        std::lock_guard lock(mutex_);
        if (view_.step != Step::idle && view_.step != Step::done && view_.step != Step::failed) return;
    }
    if (thread_.joinable()) thread_.join();
    cancelled_ = false;
    {
        std::lock_guard lock(mutex_);
        pieces_.clear();
        dropped_ = false;
        view_ = {};
    }
    set(Step::searching, L"In Puffy on your phone, open Profiles and tap Send to PC.");
    thread_ = std::thread([this] { run(); });
}

void ProfileReceiver::cancel() {
    cancelled_ = true;
    arrived_.notify_all();
}

void ProfileReceiver::dismiss() {
    {
        std::lock_guard lock(mutex_);
        if (view_.step != Step::done && view_.step != Step::failed) return;
        view_ = {};
    }
    if (changed_) changed_();
}

ProfileReceiver::View ProfileReceiver::view() {
    std::lock_guard lock(mutex_);
    return view_;
}

void ProfileReceiver::set(Step step, std::wstring message) {
    {
        std::lock_guard lock(mutex_);
        view_.step = step;
        view_.message = std::move(message);
        if (step != Step::comparing) view_.code.clear();
    }
    if (changed_) changed_();
}

void ProfileReceiver::run() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    transfer::PhoneLink link;
    transfer::Receiver receiver;
    bool connected = false;
    try {
        const auto address = transfer::findPhone(searchLimit, cancelled_);
        if (cancelled_) return set(Step::idle);
        if (!address) {
            return set(Step::failed, L"No phone found. Open Send to PC in Puffy on your phone, keep it open, and try again.");
        }
        set(Step::connecting, L"Connecting to the phone…");
        link.open(
            *address,
            [this](const Bytes& piece) {
                {
                    std::lock_guard lock(mutex_);
                    pieces_.push_back(piece);
                }
                arrived_.notify_all();
            },
            [this] {
                {
                    std::lock_guard lock(mutex_);
                    dropped_ = true;
                }
                arrived_.notify_all();
            });
        connected = true;
        link.send(receiver.start(computerName()));

        transfer::Assembler assembler;
        const auto deadline = std::chrono::steady_clock::now() + exchangeLimit;
        while (true) {
            std::deque<Bytes> pieces;
            bool dropped = false;
            {
                std::unique_lock lock(mutex_);
                arrived_.wait_for(lock, 200ms, [this] { return cancelled_ || dropped_ || !pieces_.empty(); });
                pieces.swap(pieces_);
                dropped = dropped_;
            }
            if (cancelled_) {
                try {
                    link.send(receiver.cancel());
                } catch (const std::exception&) {
                }
                return set(Step::idle);
            }
            for (const auto& piece : pieces) {
                const auto message = assembler.add(piece);
                if (!message) continue;
                if (const auto answer = receiver.handle(*message)) link.send(*answer);
                if (receiver.state() == transfer::Receiver::State::failed) {
                    return set(Step::failed, widen(receiver.problem()));
                }
                if (receiver.state() == transfer::Receiver::State::waitingForSend) {
                    {
                        std::lock_guard lock(mutex_);
                        view_.step = Step::comparing;
                        view_.code = widen(receiver.code());
                        view_.message = L"Check that your phone shows the same code, then tap Send there.";
                    }
                    if (changed_) changed_();
                }
                if (receiver.state() == transfer::Receiver::State::received) {
                    auto payload = saved::parsePayload(receiver.payload());
                    shelf_.add(payload.profiles);
                    try {
                        link.send(receiver.done(static_cast<int>(payload.profiles.size())));
                    } catch (const std::exception&) {
                        // They're saved either way.
                    }
                    {
                        std::lock_guard lock(mutex_);
                        view_.received = static_cast<int>(payload.profiles.size());
                        view_.skipped = std::move(payload.skipped);
                    }
                    return set(Step::done);
                }
            }
            if (dropped) return set(Step::failed, L"The phone disconnected. Keep Send to PC open and try again.");
            if (std::chrono::steady_clock::now() > deadline) {
                try {
                    link.send(receiver.cancel());
                } catch (const std::exception&) {
                }
                return set(Step::failed, L"That took too long. Try again.");
            }
        }
    } catch (const std::exception& error) {
        if (connected && !cancelled_) {
            try {
                link.send(receiver.cancel());
            } catch (const std::exception&) {
            }
        }
        set(cancelled_ ? Step::idle : Step::failed, cancelled_ ? L"" : widen(error.what()));
    }
}

ProfileSender::ProfileSender(std::function<void()> changed) : changed_(std::move(changed)) {}

ProfileSender::~ProfileSender() {
    cancelled_ = true;
    arrived_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ProfileSender::start(std::vector<SavedProfile> profiles) {
    {
        std::lock_guard lock(mutex_);
        if (view_.step != Step::idle && view_.step != Step::done && view_.step != Step::failed) return;
    }
    if (thread_.joinable()) thread_.join();
    cancelled_ = false;
    confirmed_ = false;
    {
        std::lock_guard lock(mutex_);
        pieces_.clear();
        dropped_ = false;
        view_ = {};
        view_.sent = static_cast<int>(profiles.size());
    }
    set(Step::searching, L"In Puffy on your phone, open Profiles and tap Get from PC.");
    thread_ = std::thread([this, payload = saved::formatPayload(profiles)] { run(payload); });
}

void ProfileSender::confirm() {
    {
        std::lock_guard lock(mutex_);
        if (view_.step != Step::comparing) return;
    }
    confirmed_ = true;
    arrived_.notify_all();
}

void ProfileSender::cancel() {
    cancelled_ = true;
    arrived_.notify_all();
}

void ProfileSender::dismiss() {
    {
        std::lock_guard lock(mutex_);
        if (view_.step != Step::done && view_.step != Step::failed) return;
        view_ = {};
    }
    if (changed_) changed_();
}

ProfileSender::View ProfileSender::view() {
    std::lock_guard lock(mutex_);
    return view_;
}

void ProfileSender::set(Step step, std::wstring message) {
    {
        std::lock_guard lock(mutex_);
        view_.step = step;
        view_.message = std::move(message);
        if (step != Step::comparing) view_.code.clear();
    }
    if (changed_) changed_();
}

void ProfileSender::run(Bytes payload) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    transfer::PhoneLink link;
    transfer::PcSender sender(std::move(payload));
    bool connected = false;
    const auto tellPhone = [&] {
        try {
            link.send(sender.cancel());
        } catch (const std::exception&) {
        }
    };
    try {
        const auto address = transfer::findPhone(searchLimit, cancelled_, transfer::Direction::toPhone);
        if (cancelled_) return set(Step::idle);
        if (!address) {
            return set(Step::failed, L"No phone found. Open Get from PC in Puffy on your phone, keep it open, and try again.");
        }
        set(Step::connecting, L"Connecting to the phone…");
        link.open(
            *address,
            [this](const Bytes& piece) {
                {
                    std::lock_guard lock(mutex_);
                    pieces_.push_back(piece);
                }
                arrived_.notify_all();
            },
            [this] {
                {
                    std::lock_guard lock(mutex_);
                    dropped_ = true;
                }
                arrived_.notify_all();
            },
            transfer::Direction::toPhone);
        connected = true;
        link.send(sender.start(computerName()));

        transfer::Assembler assembler;
        const auto deadline = std::chrono::steady_clock::now() + exchangeLimit;
        while (true) {
            std::deque<Bytes> pieces;
            bool dropped = false;
            {
                std::unique_lock lock(mutex_);
                arrived_.wait_for(lock, 200ms, [this] { return cancelled_ || confirmed_ || dropped_ || !pieces_.empty(); });
                pieces.swap(pieces_);
                dropped = dropped_;
            }
            if (cancelled_) {
                tellPhone();
                return set(Step::idle);
            }
            for (const auto& piece : pieces) {
                const auto message = assembler.add(piece);
                if (!message) continue;
                if (const auto answer = sender.handle(*message)) link.send(*answer);
                if (sender.state() == transfer::PcSender::State::failed) {
                    return set(Step::failed, widen(sender.problem()));
                }
                if (sender.state() == transfer::PcSender::State::waitingForSend) {
                    {
                        std::lock_guard lock(mutex_);
                        view_.step = Step::comparing;
                        view_.code = widen(sender.code());
                        view_.message = L"Check that your phone shows the same code, then click Send.";
                    }
                    if (changed_) changed_();
                }
                if (sender.state() == transfer::PcSender::State::finished) {
                    {
                        std::lock_guard lock(mutex_);
                        view_.kept = sender.kept();
                    }
                    link.close();
                    return set(Step::done);
                }
            }
            // Nothing goes until the person has compared the codes.
            if (confirmed_ && sender.state() == transfer::PcSender::State::waitingForSend) {
                confirmed_ = false;
                set(Step::sending, L"Sending…");
                link.send(sender.send());
            }
            if (dropped) return set(Step::failed, L"The phone disconnected. Keep Get from PC open and try again.");
            if (std::chrono::steady_clock::now() > deadline) {
                tellPhone();
                return set(Step::failed, L"That took too long. Try again.");
            }
        }
    } catch (const std::exception& error) {
        if (connected && !cancelled_) tellPhone();
        set(cancelled_ ? Step::idle : Step::failed, cancelled_ ? L"" : widen(error.what()));
    }
}
