// The UI thread never talks to the device. Commands go to a worker thread, except Stop, which
// runs at once on its own thread and jumps the request queue.

#include "config/config.h"
#include "deck/layout.h"
#include "device/battery_learner.h"
#include "device/peak_pro.h"
#include "plugin_link.h"
#include "receive.h"
#include "system.h"
#include "text.h"
#include "transfer/battery_file.h"
#include "transport/ble_link.h"
#include "transport/simulated_peak.h"
#include "updater.h"
#include "version.h"

#include <windows.h>
// GDI+ wants min and max, which NOMINMAX hides.
#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <objidl.h>
#include <gdiplus.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <windowsx.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <shellapi.h>
#include <rpc.h>
#include <tlhelp32.h>

#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>

using namespace puffy;
using namespace std::chrono_literals;
using Connection = PeakSnapshot::Connection;

namespace {

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

constexpr UINT WM_APP_REFRESH = WM_APP + 1;
constexpr UINT WM_APP_TRAY = WM_APP + 2;
constexpr UINT WM_APP_CLEANED = WM_APP + 3;
constexpr UINT WM_APP_SAVED = WM_APP + 4;
constexpr UINT_PTR watchTimer = 1;
constexpr int windowWidth = 400;
constexpr int windowHeight = 700;

constexpr COLORREF background = RGB(0, 0, 0);
constexpr COLORREF card = RGB(28, 28, 30);
constexpr COLORREF cardPressed = RGB(44, 44, 46);
constexpr COLORREF primaryText = RGB(255, 255, 255);
constexpr COLORREF secondaryText = RGB(152, 152, 157);
constexpr COLORREF disabledText = RGB(72, 72, 74);
constexpr COLORREF heat = RGB(255, 122, 26);
constexpr COLORREF stopRed = RGB(255, 69, 58);
constexpr COLORREF good = RGB(48, 209, 88);

std::wstring format(const wchar_t* pattern, auto... values) {
    wchar_t text[256];
    swprintf_s(text, pattern, values...);
    return text;
}

std::wstring fahrenheit(float celsius) { return format(L"%.0f °F", temperature::fahrenheit(celsius)); }

std::wstring stateText(const PeakSnapshot& s) {
    switch (s.state) {
    case PeakState::preheating: return L"Preheating";
    case PeakState::active: return L"Ready, take your dab";
    case PeakState::fading: return L"Cooling down";
    case PeakState::sleep: return L"Asleep";
    case PeakState::idle: return L"Idle";
    case PeakState::choosingTemperature: return L"Choosing a profile";
    case PeakState::off: return L"Off";
    default: return widen(name(s.state));
    }
}

std::filesystem::path settingsPath() { return std::filesystem::path(ipc::dataFolder()) / L"companion.ini"; }

struct Saved {
    std::optional<uint64_t> address;
    bool demo = false;
    bool deckSetupDone = false;
    bool trayHintShown = false;
    float cleaningFahrenheit = limits::cleaningDefaultFahrenheit;
    // The last update Puffy tried to install, and the last one it told about.
    std::string updateTried;
    std::string updateSeen;
};

Saved loadSettings() {
    Saved saved;
    std::ifstream file(settingsPath());
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind("address=", 0) == 0) saved.address = parseAddress(line.substr(8));
        if (line == "demo=1") saved.demo = true;
        if (line == "deckSetup=1") saved.deckSetupDone = true;
        if (line == "trayHint=1") saved.trayHintShown = true;
        if (line.rfind("updateTried=", 0) == 0) saved.updateTried = line.substr(12);
        if (line.rfind("updateSeen=", 0) == 0) saved.updateSeen = line.substr(11);
        if (line.rfind("cleaning=", 0) == 0) {
            const float value = std::strtof(line.c_str() + 9, nullptr);
            if (limits::allowsCleaningFahrenheit(value)) saved.cleaningFahrenheit = value;
        }
    }
    return saved;
}

void storeSettings(const Saved& saved) {
    std::error_code ignored;
    std::filesystem::create_directories(settingsPath().parent_path(), ignored);
    std::ofstream file(settingsPath(), std::ios::trunc);
    if (saved.address) file << "address=" << formatAddress(*saved.address) << "\n";
    if (saved.demo) file << "demo=1\n";
    if (saved.deckSetupDone) file << "deckSetup=1\n";
    if (saved.trayHintShown) file << "trayHint=1\n";
    if (!saved.updateTried.empty()) file << "updateTried=" << saved.updateTried << "\n";
    if (!saved.updateSeen.empty()) file << "updateSeen=" << saved.updateSeen << "\n";
    file << "cleaning=" << static_cast<int>(saved.cleaningFahrenheit) << "\n";
}

template <class Change>
void changeSettings(Change&& change) {
    auto saved = loadSettings();
    change(saved);
    storeSettings(saved);
}

std::optional<LightColor> chooseColor(HWND owner, std::optional<LightColor> current) {
    const auto start = current.value_or(LightColor{255, 255, 255});
    static COLORREF custom[16] = {};
    CHOOSECOLORW choose{sizeof(choose)};
    choose.hwndOwner = owner;
    choose.rgbResult = RGB(start.red, start.green, start.blue);
    choose.lpCustColors = custom;
    choose.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!ChooseColorW(&choose)) return std::nullopt;
    return LightColor{GetRValue(choose.rgbResult), GetGValue(choose.rgbResult), GetBValue(choose.rgbResult),
                      LightColor::Animation::steady};
}

// The link has to outlive the PeakPro that uses it.
struct Session {
    std::unique_ptr<Link> link;
    std::unique_ptr<PeakPro> peak;

    ~Session() { peak.reset(); }
};

PluginLink pluginLink;
Updater updater;

// When someone last used Puffy or the Peak, from GetTickCount64. An update waits for a quiet moment.
std::atomic<ULONGLONG> lastActivity{0};
void noteActivity() { lastActivity = GetTickCount64(); }

class App {
public:
    HWND window = nullptr;

    void begin(bool demo) {
        {
            std::lock_guard lock(batteryMutex_);
            battery_ = battery::Learner(battery::load(batteryFile()));
        }
        worker_ = std::thread([this] { work(); });
        const auto saved = loadSettings();
        if (demo || saved.demo) {
            useDemo(/*remember=*/saved.demo);
        } else if (saved.address) {
            useDevice(*saved.address, "");
        }
    }

    void configure(const config::Config& wanted) {
        {
            std::lock_guard lock(mutex_);
            config_ = wanted;
        }
        if (const auto session = current()) session->peak->setPolling(wanted.polling);
    }

    void noteUse() {
        if (const auto session = current()) session->peak->noteUse();
    }

    void end() {
        {
            std::lock_guard lock(queueMutex_);
            quit_ = true;
        }
        queueChanged_.notify_all();
        if (worker_.joinable()) worker_.join();
        std::shared_ptr<Session> session;
        {
            std::lock_guard lock(mutex_);
            session = std::move(session_);
        }
        // A running session continues on the device until its own timer ends.
        if (session && session->peak) session->peak->disconnect();
    }

    void scan() {
        {
            std::lock_guard lock(mutex_);
            if (scanning_) return;
            scanning_ = true;
            found_.clear();
            status_ = L"Looking for Peak Pros. Wake yours and close other apps that use it.";
        }
        refresh();
        enqueue([this] {
            try {
                auto found = scanForPeaks(config().scan);
                std::lock_guard lock(mutex_);
                found_ = std::move(found);
                status_ = found_.empty() ? L"No Peak Pro found. Press its button and try again." : L"";
            } catch (const std::exception& error) {
                std::lock_guard lock(mutex_);
                status_ = widen(error.what());
            }
            {
                std::lock_guard lock(mutex_);
                scanning_ = false;
            }
            refresh();
        });
    }

    void useDevice(uint64_t address, const std::string& name) {
        changeSettings([address](Saved& s) {
            s.address = address;
            s.demo = false;
        });
        replaceSession([this, address] {
            auto session = std::make_shared<Session>();
            session->link = std::make_unique<BleLink>(address, [this](const char* step) {
                setStatus(L"Connecting: " + widen(step));
            });
            return session;
        }, name.empty() ? formatAddress(address) : name);
    }

    void useDemo(bool remember = true) {
        if (remember) {
            changeSettings([](Saved& s) {
                s.address.reset();
                s.demo = true;
            });
        }
        replaceSession([] {
            auto session = std::make_shared<Session>();
            session->link = std::make_unique<SimulatedPeak>();
            return session;
        }, "the demo Peak");
    }

    void forget() {
        changeSettings([](Saved& s) {
            s.address.reset();
            s.demo = false;
        });
        std::shared_ptr<Session> old;
        {
            std::lock_guard lock(mutex_);
            old = std::move(session_);
            wanted_ = false;
            paused_ = false;
            snapshot_ = {};
            found_.clear();
        }
        enqueue([old] {
            if (old && old->peak) old->peak->disconnect();
        });
        refresh();
    }

    // Stays disconnected, without forgetting the Peak, until `reconnect`.
    void disconnect() {
        const auto session = current();
        {
            std::lock_guard lock(mutex_);
            wanted_ = false;
            paused_ = true;
            status_.clear();
        }
        enqueue([session] {
            if (session && session->peak) session->peak->disconnect();
        });
        refresh();
    }

    void reconnect() {
        {
            std::lock_guard lock(mutex_);
            wanted_ = true;
            paused_ = false;
            status_ = L"Connecting…";
        }
        enqueue([this] { connectIfWanted(); });
        refresh();
    }

    void start(int slot) {
        run([slot](PeakPro& peak) { peak.start(slot); });
    }

    void startCleaning(float fahrenheit) {
        run([fahrenheit](PeakPro& peak) { peak.startCleaning(fahrenheit); });
    }

    void select(int slot) {
        run([slot](PeakPro& peak) { peak.select(slot); });
    }

    void addHeat() {
        run([](PeakPro& peak) { peak.addHeat(10.0f * 5 / 9); });
    }

    void pickColor(int slot) {
        const auto snapshot = view().snapshot;
        const auto* profile = snapshot.profile(slot);
        if (!profile) return;
        if (profile->pattern && MessageBoxW(window,
                (L"\u201c" + widen(profile->name) + L"\u201d uses a theme. A single color replaces it on the Peak Pro, "
                 L"and Puffy can't bring it back.").c_str(),
                L"Replace the theme?", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK) {
            return;
        }
        const auto color = chooseColor(window, profile->color);
        if (!color) return;
        // Keep the profile's effect, but a theme becomes a steady color.
        const auto animation = profile->light ? profile->light->animation : LightColor::Animation::steady;
        const auto layout = snapshot.info.lightLayout;
        run([slot, color = *color, animation, layout](PeakPro& peak) {
            peak.setProfileLight(slot, ProfileLight(layout, color, animation));
        });
    }

    void addTime() {
        run([](PeakPro& peak) { peak.addTime(10); });
    }

    void replaceProfile(int slot, SavedProfile saved) {
        run([slot, saved = std::move(saved)](PeakPro& peak) { peak.replaceProfile(slot, saved); });
    }

    void saveProfile(int slot, std::string name, float celsius, float seconds, std::optional<Boost> boost,
                     std::optional<float> vapor) {
        run(
            [=](PeakPro& peak) { peak.saveProfile(slot, name, celsius, seconds, boost, vapor); }, L"",
            [this] {
                if (window) PostMessageW(window, WM_APP_SAVED, 0, 0);
            });
    }

    void run(std::function<void(PeakPro&)> command, std::wstring success = L"", std::function<void()> done = nullptr) {
        enqueue([this, command, success, done] {
            const auto session = current();
            if (!session) return;
            noteActivity();
            setBusy(true);
            try {
                session->peak->noteUse();
                command(*session->peak);
                setStatus(success);
                if (done) done();
            } catch (const std::exception& error) {
                setStatus(widen(error.what()));
                pluginLink.sendError(error.what());
            }
            setBusy(false);
        });
    }

    // Not queued: a stop never waits behind other work.
    void stop() {
        const auto session = current();
        if (!session) return;
        std::thread([this, session] {
            try {
                session->peak->stop();
                setStatus(L"");
            } catch (const std::exception& error) {
                setStatus(widen(error.what()));
                pluginLink.sendError(error.what());
            }
        }).detach();
    }

    void clearStatus() { setStatus(L""); }

    void deleteBatteryData() {
        PeakSnapshot snapshot;
        {
            std::lock_guard lock(mutex_);
            if (snapshot_.info.serialNumber.empty()) return;
            batteryEstimate_ = {};
            snapshot_.sessionsLeft = deviceSessionsLeft_;
            snapshot = snapshot_;
        }
        {
            std::lock_guard lock(batteryMutex_);
            battery_.book().peaks[snapshot.info.serialNumber].startOver(unixNow());
            saveBattery();
        }
        pluginLink.sendState(snapshot, view().busy);
        refresh();
    }

    struct View {
        PeakSnapshot snapshot;
        std::wstring status;
        std::vector<DiscoveredPeak> found;
        bool scanning = false;
        bool hasDevice = false;
        bool busy = false;
        bool paused = false;
        battery::Estimate battery;
        std::optional<int> deviceSessionsLeft;
    };

    View view() {
        std::lock_guard lock(mutex_);
        return {snapshot_, status_, found_, scanning_, session_ != nullptr, busy_, paused_, batteryEstimate_,
                deviceSessionsLeft_};
    }

private:
    std::shared_ptr<Session> current() {
        std::lock_guard lock(mutex_);
        return session_ && session_->peak ? session_ : nullptr;
    }

    config::Config config() {
        std::lock_guard lock(mutex_);
        return config_;
    }

    void replaceSession(std::function<std::shared_ptr<Session>()> make, const std::string& label) {
        std::shared_ptr<Session> old;
        {
            std::lock_guard lock(mutex_);
            old = std::move(session_);
            found_.clear();
            snapshot_ = {};
            wanted_ = true;
            paused_ = false;
            status_ = L"Connecting to " + widen(label) + L"…";
        }
        enqueue([this, old, make] {
            if (old && old->peak) old->peak->disconnect();
            auto session = make();
            session->peak = std::make_unique<PeakPro>(*session->link);
            session->peak->setPolling(config().polling);
            // Cleaning backs up profile 4 here, so a crash can't lose it.
            session->peak->setBackupFolder(std::filesystem::path(ipc::dataFolder()) / L"backups");
            session->peak->setObserver([this](const PeakSnapshot& device) {
                PeakSnapshot snapshot = device;
                const auto estimate = followBattery(device);
                if (estimate.sessionsLeft) snapshot.sessionsLeft = estimate.sessionsLeft;
                bool busy = false;
                bool cleaned = false;
                {
                    std::lock_guard lock(mutex_);
                    cleaned = snapshot.cleaningsFinished > snapshot_.cleaningsFinished;
                    // An error from before the Peak came back no longer applies.
                    if (snapshot.connection == Connection::connected && snapshot_.connection != Connection::connected) {
                        status_.clear();
                    }
                    snapshot_ = snapshot;
                    batteryEstimate_ = estimate;
                    deviceSessionsLeft_ = device.sessionsLeft;
                    busy = busy_;
                }
                if (cleaned && window) PostMessageW(window, WM_APP_CLEANED, 0, 0);
                pluginLink.sendState(snapshot, busy);
                refresh();
            });
            {
                std::lock_guard lock(mutex_);
                session_ = session;
            }
            // In case the config file changed just before.
            session->peak->setPolling(config().polling);
            connectIfWanted();
        });
        refresh();
    }

    void connectIfWanted() {
        const auto session = current();
        if (!session) return;
        {
            std::lock_guard lock(mutex_);
            if (!wanted_) return;
        }
        if (session->peak->snapshot().connection != Connection::disconnected) return;
        try {
            session->peak->connect();
            setStatus(L"");
        } catch (const std::exception& error) {
            setStatus(widen(error.what()) + L" Trying again…");
        }
    }

    void enqueue(std::function<void()> job) {
        {
            std::lock_guard lock(queueMutex_);
            queue_.push_back(std::move(job));
        }
        queueChanged_.notify_all();
    }

    void work() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        while (true) {
            std::function<void()> job;
            const auto pause = config().reconnect;
            {
                std::unique_lock lock(queueMutex_);
                queueChanged_.wait_for(lock, pause, [this] { return quit_ || !queue_.empty(); });
                if (quit_) return;
                if (!queue_.empty()) {
                    job = std::move(queue_.front());
                    queue_.pop_front();
                }
            }
            if (job) {
                job();
            } else {
                connectIfWanted();
            }
        }
    }

    void setStatus(std::wstring status) {
        {
            std::lock_guard lock(mutex_);
            status_ = std::move(status);
        }
        refresh();
    }

    void setBusy(bool busy) {
        PeakSnapshot snapshot;
        {
            std::lock_guard lock(mutex_);
            busy_ = busy;
            snapshot = snapshot_;
        }
        pluginLink.sendState(snapshot, busy);
        refresh();
    }

    void refresh() {
        if (window) PostMessageW(window, WM_APP_REFRESH, 0, 0);
    }

    static double unixNow() {
        return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    static std::filesystem::path batteryFile() { return std::filesystem::path(ipc::dataFolder()) / L"battery.json"; }

    void saveBattery() {
        try {
            battery::save(batteryFile(), battery_.book());
        } catch (const std::exception&) {
            // Learning goes on in memory, and the next save tries again.
        }
    }

    battery::Estimate followBattery(const PeakSnapshot& snapshot) {
        std::lock_guard lock(batteryMutex_);
        if (battery_.follow(snapshot, unixNow())) saveBattery();
        return battery_.estimate(snapshot);
    }

    std::mutex batteryMutex_;
    battery::Learner battery_;
    battery::Estimate batteryEstimate_;
    std::optional<int> deviceSessionsLeft_;

    std::mutex mutex_;
    std::shared_ptr<Session> session_;
    PeakSnapshot snapshot_;
    std::wstring status_;
    config::Config config_;
    std::vector<DiscoveredPeak> found_;
    bool scanning_ = false;
    bool wanted_ = false;
    bool busy_ = false;
    bool paused_ = false;

    std::thread worker_;
    std::mutex queueMutex_;
    std::condition_variable queueChanged_;
    std::deque<std::function<void()>> queue_;
    bool quit_ = false;
};

App app;

struct Hit {
    RECT rect;
    std::function<void()> action;
};

class Painter {
public:
    Painter(HDC dc, UINT dpi) : dc_(dc), dpi_(dpi) {
        SetBkMode(dc_, TRANSPARENT);
    }

    ~Painter() {
        SelectObject(dc_, GetStockObject(SYSTEM_FONT));
        for (auto& [size, font] : fonts_) DeleteObject(font);
    }

    int px(int logical) const { return MulDiv(logical, static_cast<int>(dpi_), 96); }

    RECT rect(int x, int y, int width, int height) const { return {px(x), px(y), px(x + width), px(y + height)}; }

    int contentBottom() const { return MulDiv(bottom_, 96, static_cast<int>(dpi_)); }

    // `radius` is the corner's diameter, as in RoundRect. GDI+ because GDI can't smooth edges.
    void fill(const RECT& r, COLORREF color, int radius = 12) {
        bottom_ = std::max(bottom_, static_cast<int>(r.bottom));
        Gdiplus::GraphicsPath path;
        rounded(path, Gdiplus::RectF(static_cast<float>(r.left), static_cast<float>(r.top),
                                     static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top)),
                static_cast<float>(px(radius)));
        Gdiplus::SolidBrush brush(argb(color));
        graphics().FillPath(&brush, &path);
    }

    void outline(const RECT& r, COLORREF color, int radius = 12) {
        bottom_ = std::max(bottom_, static_cast<int>(r.bottom));
        const float width = static_cast<float>(px(2));
        Gdiplus::GraphicsPath path;
        rounded(path, Gdiplus::RectF(r.left + width / 2, r.top + width / 2, r.right - r.left - width, r.bottom - r.top - width),
                std::max(0.0f, px(radius) - width));
        Gdiplus::Pen pen(argb(color), width);
        graphics().DrawPath(&pen, &path);
    }

    void chargeIcon(int x, int y, ChargeSource source, COLORREF color) {
        auto& g = graphics();
        const float u = px(1) * 18.0f / 16.0f;
        const float ox = px(x) * 1.0f;
        const float oy = px(y) * 1.0f;
        const auto at = [&](float a, float b) { return Gdiplus::PointF(ox + a * u, oy + b * u); };
        Gdiplus::SolidBrush brush(argb(color));
        Gdiplus::Pen pen(argb(color), 1.5f * u);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        switch (source) {
        case ChargeSource::usb: {
            Gdiplus::SolidBrush cut(argb(background));
            Gdiplus::GraphicsPath tip;
            rounded(tip, Gdiplus::RectF(ox + 5.8f * u, oy + 0.5f * u, 4.4f * u, 4 * u), 2 * u);
            g.FillPath(&brush, &tip);
            Gdiplus::GraphicsPath body;
            rounded(body, Gdiplus::RectF(ox + 4.5f * u, oy + 4 * u, 7 * u, 7.5f * u), 3.2f * u);
            g.FillPath(&brush, &body);
            const Gdiplus::PointF bolt[] = {at(8.6f, 5), at(6.1f, 8.4f), at(7.8f, 8.4f), at(7.4f, 10.8f), at(9.9f, 7.4f), at(8.2f, 7.4f)};
            g.FillPolygon(&cut, bolt, 6);
            g.FillRectangle(&brush, ox + 6.8f * u, oy + 11 * u, 2.4f * u, 2 * u);
            g.DrawLine(&pen, at(8, 13), at(8, 15.5f));
            break;
        }
        case ChargeSource::wireless: {
            const Gdiplus::PointF bolt[] = {at(8.9f, 3), at(5.6f, 8.6f), at(7.7f, 8.6f), at(7.1f, 13), at(10.4f, 7.4f), at(8.3f, 7.4f)};
            g.FillPolygon(&brush, bolt, 6);
            g.DrawArc(&pen, ox + 3.6f * u, oy + 3.6f * u, 8.8f * u, 8.8f * u, 140, 80);
            g.DrawArc(&pen, ox + 3.6f * u, oy + 3.6f * u, 8.8f * u, 8.8f * u, -40, 80);
            g.DrawArc(&pen, ox + 1 * u, oy + 1 * u, 14 * u, 14 * u, 145, 70);
            g.DrawArc(&pen, ox + 1 * u, oy + 1 * u, 14 * u, 14 * u, -35, 70);
            break;
        }
        case ChargeSource::powerDock: {
            g.DrawEllipse(&pen, ox + 1 * u, oy + 1 * u, 14 * u, 14 * u);
            const Gdiplus::PointF bolt[] = {at(9, 3.5f), at(5, 8.8f), at(7.7f, 8.8f), at(7, 12.5f), at(11, 7.2f), at(8.3f, 7.2f)};
            g.FillPolygon(&brush, bolt, 6);
            break;
        }
        default: {
            const Gdiplus::PointF bolt[] = {at(9.5f, 0.5f), at(3, 9), at(7.5f, 9), at(6.5f, 15.5f), at(13, 7), at(8.5f, 7)};
            g.FillPolygon(&brush, bolt, 6);
            break;
        }
        }
    }

    void backArrow(const RECT& r, COLORREF color) {
        const float cx = (r.left + r.right) / 2.0f;
        const float cy = (r.top + r.bottom) / 2.0f;
        const float size = px(8) * 1.0f;
        Gdiplus::Pen pen(argb(color), px(3) * 1.0f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        const float tipX = cx - size / 2;
        const Gdiplus::PointF chevron[] = {{tipX + size, cy - size}, {tipX, cy}, {tipX + size, cy + size}};
        graphics().DrawLines(&pen, chevron, 3);
    }

    void dot(int x, int y, int diameter, COLORREF color) {
        fill(rect(x, y, diameter, diameter), color, diameter);
    }

    void text(const std::wstring& value, RECT r, int size, COLORREF color, UINT align = DT_LEFT, bool bold = false) {
        if (!value.empty()) bottom_ = std::max(bottom_, static_cast<int>(r.bottom));
        SelectObject(dc_, font(size, bold));
        SetTextColor(dc_, color);
        DrawTextW(dc_, value.c_str(), -1, &r, align | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    int textWidth(const std::wstring& value, int size, bool bold = false) {
        SelectObject(dc_, font(size, bold));
        SIZE extent{};
        GetTextExtentPoint32W(dc_, value.c_str(), static_cast<int>(value.size()), &extent);
        return MulDiv(extent.cx, 96, static_cast<int>(dpi_));
    }

    void wrapped(const std::wstring& value, RECT r, int size, COLORREF color, UINT align = DT_CENTER) {
        SelectObject(dc_, font(size, false));
        SetTextColor(dc_, color);
        RECT measured = r;
        DrawTextW(dc_, value.c_str(), -1, &measured, align | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        bottom_ = std::max(bottom_, static_cast<int>(std::min(measured.bottom, r.bottom)));
        DrawTextW(dc_, value.c_str(), -1, &r, align | DT_WORDBREAK | DT_NOPREFIX);
    }

private:
    static Gdiplus::Color argb(COLORREF c) { return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

    static void rounded(Gdiplus::GraphicsPath& path, Gdiplus::RectF r, float diameter) {
        diameter = std::min({diameter, r.Width, r.Height});
        if (diameter <= 0.5f) {
            path.AddRectangle(r);
            return;
        }
        const float d = diameter;
        path.AddArc(r.X, r.Y, d, d, 180, 90);
        path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
        path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
        path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
        path.CloseFigure();
    }

    Gdiplus::Graphics& graphics() {
        if (!graphics_) {
            graphics_ = std::make_unique<Gdiplus::Graphics>(dc_);
            graphics_->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            // Pixel edges line up with GDI's, so shapes meet text and each other.
            graphics_->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        }
        return *graphics_;
    }

    std::unique_ptr<Gdiplus::Graphics> graphics_;
    int bottom_ = 0;
    HFONT font(int size, bool bold) {
        const int key = size * 2 + (bold ? 1 : 0);
        if (const auto found = fonts_.find(key); found != fonts_.end()) return found->second;
        HFONT made = CreateFontW(
            -px(size), 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Variable Display");
        fonts_[key] = made;
        return made;
    }

    HDC dc_;
    UINT dpi_;
    std::map<int, HFONT> fonts_;
};

enum class DeckStatus { noStreamDeck, notInstalled, outdated, installed };

std::filesystem::path pluginBundle() { return system::exePath().parent_path() / L"dev.puffy.peak.streamDeckPlugin"; }

std::string installedPluginVersion;

// A string from one of Stream Deck's JSON files. Empty when it isn't there or isn't a string.
std::string manifestText(const std::string& json, const wchar_t* object, const wchar_t* key) {
    using winrt::Windows::Data::Json::JsonObject;
    try {
        JsonObject manifest{nullptr};
        if (!JsonObject::TryParse(winrt::to_hstring(json), manifest)) return {};
        if (object) manifest = manifest.GetNamedObject(object);
        return winrt::to_string(manifest.GetNamedString(key));
    } catch (const winrt::hresult_error&) {
        return {};
    }
}

DeckStatus deckStatus() {
    static DeckStatus cached = DeckStatus::noStreamDeck;
    static ULONGLONG checked = 0;
    if (checked != 0 && GetTickCount64() - checked < 3000) return cached;
    checked = GetTickCount64();
    const auto plugin = system::streamDeckPluginFolder();
    std::error_code error;
    if (!std::filesystem::exists(plugin.parent_path(), error)) return cached = DeckStatus::noStreamDeck;
    std::ifstream file(plugin / L"manifest.json");
    if (!file) {
        installedPluginVersion.clear();
        return cached = DeckStatus::notInstalled;
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto version = manifestText(text, nullptr, L"Version");
    installedPluginVersion = version;
    return cached = version == PUFFY_PLUGIN_VERSION ? DeckStatus::installed : DeckStatus::outdated;
}

// Stream Deck shows its own install prompt for the file.
void installPlugin() {
    system::cancelPluginRemoval();
    const auto bundle = pluginBundle();
    if (!std::filesystem::exists(bundle)) {
        MessageBoxW(app.window, (L"The plugin file is missing:\n" + bundle.wstring()).c_str(), L"Puffy Companion", MB_ICONWARNING);
        return;
    }
    ShellExecuteW(app.window, L"open", bundle.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool cleaningDoneNote = false;

enum class Page { main, deck, setup, cleaning, profiles, editProfile, settings, puffy };
Page page = Page::main;
Page builderReturn = Page::main;

std::filesystem::path layoutsPath() { return std::filesystem::path(ipc::dataFolder()) / L"layouts.ini"; }

std::map<std::string, std::string> loadLayouts() {
    std::map<std::string, std::string> out;
    std::ifstream file(layoutsPath());
    std::string line;
    while (std::getline(file, line)) {
        if (const auto equals = line.find('='); equals != std::string::npos) out[line.substr(0, equals)] = line.substr(equals + 1);
    }
    return out;
}

void storeLayout(const deck::Layout& layout) {
    auto all = loadLayouts();
    all[layout.model] = deck::encode(layout);
    std::error_code ignored;
    std::filesystem::create_directories(layoutsPath().parent_path(), ignored);
    std::ofstream file(layoutsPath(), std::ios::trunc);
    for (const auto& [model, text] : all) file << model << '=' << text << '\n';
}

std::vector<std::string> modelsInUse() {
    std::map<std::string, int> counts;
    std::error_code error;
    const auto root = system::streamDeckPluginFolder().parent_path().parent_path() / L"ProfilesV3";
    for (const auto& entry : std::filesystem::directory_iterator(root, error)) {
        std::ifstream file(entry.path() / L"manifest.json");
        std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
        const auto model = manifestText(text, L"Device", L"Model");
        if (deck::device(model)) ++counts[model];
    }
    std::vector<std::string> models;
    for (const auto& [model, count] : counts) models.push_back(model);
    std::sort(models.begin(), models.end(), [&](const auto& a, const auto& b) { return counts[a] > counts[b]; });
    return models;
}

std::string streamDeckVersion() {
    const wchar_t* path = L"C:\\Program Files\\Elgato\\StreamDeck\\StreamDeck.exe";
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path, &ignored);
    std::vector<BYTE> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (size == 0 || !GetFileVersionInfoW(path, 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info) {
        return "6.5.0";
    }
    return std::to_string(HIWORD(info->dwProductVersionMS)) + "." + std::to_string(LOWORD(info->dwProductVersionMS)) + "." +
           std::to_string(HIWORD(info->dwProductVersionLS)) + "." + std::to_string(LOWORD(info->dwProductVersionLS));
}

std::string newUuid() {
    UUID uuid;
    UuidCreate(&uuid);
    RPC_CSTR text = nullptr;
    UuidToStringA(&uuid, &text);
    std::string out(reinterpret_cast<char*>(text));
    RpcStringFreeA(&text);
    return out;
}

struct Builder {
    std::vector<std::string> models;
    size_t chosen = 0;
    deck::Layout layout;
    std::wstring note;

    const deck::Device& device() const { return *deck::device(layout.model); }

    void open() {
        models = modelsInUse();
        for (const auto& d : deck::devices()) {
            if (std::find(models.begin(), models.end(), d.model) == models.end()) models.push_back(d.model);
        }
        std::vector<std::string> unique;
        std::vector<std::string> names;
        for (const auto& model : models) {
            const auto name = deck::device(model)->name;
            if (std::find(names.begin(), names.end(), name) != names.end()) continue;
            names.push_back(name);
            unique.push_back(model);
        }
        models = unique;
        chosen = 0;
        note.clear();
        load();
    }

    void load() {
        const auto& d = *deck::device(models[chosen]);
        const auto saved = loadLayouts();
        const auto found = saved.find(d.model);
        std::optional<deck::Layout> stored;
        if (found != saved.end()) stored = deck::decode(d, found->second);
        layout = stored.value_or(deck::suggested(d));
    }

    void nextDevice() {
        chosen = (chosen + 1) % models.size();
        note.clear();
        load();
    }

    void change(size_t index, bool dial) {
        auto& slot = dial ? layout.dials[index] : layout.keys[index];
        slot = dial ? deck::nextDial(slot) : deck::nextKey(slot);
        note.clear();
        storeLayout(layout);
    }

    void reset() {
        layout = deck::suggested(device());
        note.clear();
        storeLayout(layout);
    }

    void install() {
        deck::ProfileOptions options;
        options.pluginVersion = PUFFY_PLUGIN_VERSION;
        options.appVersion = streamDeckVersion();
        options.uuid = newUuid;
        const auto data = deck::streamDeckProfile(layout, options);
        const auto path = std::filesystem::path(ipc::dataFolder()) / L"Puffy.streamDeckProfile";
        std::error_code ignored;
        std::filesystem::create_directories(path.parent_path(), ignored);
        std::ofstream(path, std::ios::binary | std::ios::trunc) << data;
        ShellExecuteW(app.window, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        note = L"Stream Deck asks before adding it. Click Install there, then pick the Puffy profile.";
    }
};

Builder builder;

std::vector<LightColor> swatches(const HeatProfile& profile) {
    std::vector<LightColor> colors;
    if (profile.light) {
        if (profile.light->isOneColor()) return {profile.light->main()};
        for (const auto zone : zones(profile.light->layout)) colors.push_back((*profile.light)[zone]);
    } else if (profile.pattern) {
        const auto size = static_cast<double>(profile.pattern->colors.size());
        for (int i = 0; i < 7; ++i) colors.push_back(profile.pattern->colorAt(i * size / 7));
    } else if (profile.color) {
        colors.push_back(*profile.color);
    }
    return colors;
}

std::vector<Hit> hits;
std::optional<size_t> pressed;

void button(Painter& p, std::vector<Hit>& out, RECT r, const std::wstring& label, COLORREF fillColor,
            COLORREF textColor, bool enabled, std::function<void()> action) {
    const bool isPressed = pressed && *pressed == out.size() && enabled;
    p.fill(r, isPressed ? cardPressed : enabled ? fillColor : card);
    p.text(label, r, 15, enabled ? textColor : disabledText, DT_CENTER, true);
    out.push_back({r, enabled ? std::move(action) : nullptr});
}

void backButton(Painter& p, std::vector<Hit>& out, std::function<void()> action) {
    const RECT r = p.rect(16, 14, 44, 32);
    const bool isPressed = pressed && *pressed == out.size();
    p.fill(r, isPressed ? cardPressed : card);
    p.backArrow(r, primaryText);
    out.push_back({r, std::move(action)});
}

COLORREF mix(COLORREF a, COLORREF b, float amount) {
    const auto channel = [amount](int x, int y) { return static_cast<int>(std::lround(x + (y - x) * amount)); };
    return RGB(channel(GetRValue(a), GetRValue(b)), channel(GetGValue(a), GetGValue(b)), channel(GetBValue(a), GetBValue(b)));
}

int badgeWidth(Painter& p, const std::wstring& label, bool dot = false) {
    return 18 + (dot ? 12 : 0) + p.textWidth(label, 12, true);
}

int badge(Painter& p, int x, int y, const std::wstring& label, COLORREF color, COLORREF fillColor, bool dot = false) {
    const int padding = 9;
    const int dotSpace = dot ? 12 : 0;
    const int width = badgeWidth(p, label, dot);
    p.fill(p.rect(x, y, width, 22), fillColor, 22);
    if (dot) p.dot(x + padding, y + 8, 6, color);
    p.text(label, p.rect(x + padding + dotSpace, y, width - padding * 2 - dotSpace, 22), 12, color, DT_LEFT, true);
    return width;
}

std::wstring chamberName(Chamber chamber) {
    switch (chamber) {
    case Chamber::classic: return L"Classic";
    case Chamber::xl: return L"3DXL";
    case Chamber::threeD: return L"3D";
    case Chamber::none: return L"None";
    default: return L"Unknown";
    }
}

void rightLink(Painter& p, std::vector<Hit>& out, int y, const std::wstring& label, std::function<void()> action) {
    const RECT r = p.rect(16 + windowWidth - 32 - 120, y, 120, 28);
    const bool isPressed = pressed && *pressed == out.size();
    p.text(label, r, 15, isPressed ? secondaryText : heat, DT_RIGHT, true);
    out.push_back({r, std::move(action)});
}

void paintDeck(Painter& p, std::vector<Hit>& next);
void paintSetup(Painter& p, std::vector<Hit>& next);
void paintCleaning(Painter& p, std::vector<Hit>& next);
void paintProfiles(Painter& p, std::vector<Hit>& next);
void paintEditor(Painter& p, std::vector<Hit>& next);
void paintSettings(Painter& p, std::vector<Hit>& next);
void paintPuffy(Painter& p, std::vector<Hit>& next);
enum class NumberField : int;
void openEditor(int slot);
void openSavedEditor(const std::string& id);
void typedNumber(NumberField id, HWND box);
void openSettings();
void hideNameField();
int paintDeckGroup(Painter& p, std::vector<Hit>& next, int y);
void paintDisconnected(Painter& p, std::vector<Hit>& next, const App::View& v);

int contentHeight = 0;

void paint(HDC dc, UINT dpi, const RECT& client) {
    Painter p(dc, dpi);
    struct Record {
        Painter& painter;
        ~Record() { contentHeight = painter.contentBottom(); }
    } record{p};
    HBRUSH black = CreateSolidBrush(background);
    FillRect(dc, &client, black);
    DeleteObject(black);

    std::vector<Hit> next;
    if (page != Page::editProfile && page != Page::settings) hideNameField();
    if (page != Page::main) {
        if (page == Page::deck) paintDeck(p, next);
        if (page == Page::setup) paintSetup(p, next);
        if (page == Page::cleaning) paintCleaning(p, next);
        if (page == Page::profiles) paintProfiles(p, next);
        if (page == Page::editProfile) paintEditor(p, next);
        if (page == Page::settings) paintSettings(p, next);
        if (page == Page::puffy) paintPuffy(p, next);
        hits = std::move(next);
        return;
    }
    const auto v = app.view();
    const auto& s = v.snapshot;
    const bool connected = s.connection == Connection::connected;
    const bool heating = connected && isHeating(s.state);
    if (heating && !s.cleaningCelsius) cleaningDoneNote = false;
    const int width = windowWidth - 32;
    if (!connected) {
        paintDisconnected(p, next, v);
        hits = std::move(next);
        return;
    }

    const bool specialChamber = s.info.chamber == Chamber::xl || s.info.chamber == Chamber::threeD;
    const std::wstring chamberLabel = specialChamber ? chamberName(s.info.chamber) : L"";
    const int connectedWidth = badgeWidth(p, L"Connected", true);
    const int chamberWidth = specialChamber ? badgeWidth(p, chamberLabel) + 6 : 0;
    int badgeX = 16 + width - connectedWidth - chamberWidth;
    const std::wstring title = !s.info.name.empty() ? widen(s.info.name) : L"Puffy";
    p.text(title, p.rect(16, 14, badgeX - 16 - 10, 30), 22, primaryText, DT_LEFT, true);
    badgeX += badge(p, badgeX, 18, L"Connected", good, mix(card, good, 0.16f), true) + 6;
    if (specialChamber) badge(p, badgeX, 18, chamberLabel, primaryText, cardPressed);
    if (s.battery) {
        const bool charging = s.charge == ChargeState::charging || s.charge == ChargeState::toppingUp;
        const bool pluggedIn = s.chargeSource == ChargeSource::usb || s.chargeSource == ChargeSource::wireless ||
                               s.chargeSource == ChargeSource::powerDock;
        int textX = 16;
        if (charging || pluggedIn) {
            p.chargeIcon(16, 47, pluggedIn ? s.chargeSource : ChargeSource::unknown, charging ? good : secondaryText);
            textX = 40;
        }
        const std::wstring level = format(L"%.0f %%", *s.battery);
        p.text(level, p.rect(textX, 42, 120, 28), 15, *s.battery < limits::minimumBattery ? stopRed : secondaryText, DT_LEFT);
        std::wstring note;
        const auto minutes = [](float seconds) {
            const int m = static_cast<int>(std::ceil(seconds / 60));
            return m < 60 ? format(L"%d min", m) : format(L"%d h %d min", m / 60, m % 60);
        };
        if (charging) {
            if (s.chargeLimit) {
                note = format(L"Charging to %.0f %%", *s.chargeLimit);
                if (s.timeToFull) note += L" \u00b7 " + minutes(*s.timeToFull);
            } else {
                note = s.timeToFull ? minutes(*s.timeToFull) + L" to full" : L"Charging";
            }
        } else if (s.charge == ChargeState::full) {
            note = s.chargeLimit ? format(L"Stopped at %.0f %% limit", *s.chargeLimit) : L"Full";
        } else if (s.charge == ChargeState::pausedForTemperature) {
            note = L"Too warm to charge";
        } else if (*s.battery < limits::minimumBattery) {
            note = L"Too low to heat";
        } else if (s.sessionsLeft) {
            note = format(L"About %d %s left", *s.sessionsLeft, *s.sessionsLeft == 1 ? L"session" : L"sessions");
        }
        if (!note.empty()) {
            const int noteX = textX + p.textWidth(level, 15) + 6;
            p.text(L"\u2013 " + note, p.rect(noteX, 42, 16 + width - 130 - noteX, 28), 13, secondaryText, DT_LEFT);
        }
    }
    rightLink(p, next, 42, L"Settings \u203a", [] { openSettings(); });

    const RECT temperatureCard = p.rect(16, 80, width, 150);
    p.fill(temperatureCard, card, 16);
    if (connected && s.celsius) {
        const bool hasProgress = heating && s.total && s.elapsed && *s.total > 0;
        const int top = hasProgress ? 88 : 104;
        p.text(fahrenheit(*s.celsius), p.rect(16, top, width, 76), 56, heating ? heat : primaryText, DT_CENTER, true);
        std::wstring detail = heating && s.cleaningCelsius ? L"Cleaning" : stateText(s);
        if (heating && s.targetCelsius) detail += L" · target " + fahrenheit(*s.targetCelsius);
        p.text(detail, p.rect(16, top + 76, width, 24), 15, secondaryText, DT_CENTER);
        if (hasProgress) {
            const float left = std::max(0.0f, *s.total - *s.elapsed);
            const float progress = std::clamp(*s.elapsed / *s.total, 0.0f, 1.0f);
            p.fill(p.rect(40, 198, width - 48, 6), cardPressed, 6);
            p.fill(p.rect(40, 198, static_cast<int>((width - 48) * progress), 6), heat, 6);
            p.text(format(L"%.0f s", left), p.rect(40, 206, width - 48, 20), 12, secondaryText, DT_RIGHT);
        }
    } else {
        p.text(L"––", p.rect(16, 104, width, 76), 56, disabledText, DT_CENTER, true);
        p.text(L"Reading the Peak Pro…", p.rect(16, 180, width, 24), 15, secondaryText, DT_CENTER);
    }
    if (s.stopUnconfirmed) {
        p.text(L"The last stop wasn't confirmed. Check the Peak Pro.", p.rect(16, 232, width, 20), 13, stopRed, DT_CENTER);
    } else if (s.fault == PeakSnapshot::Fault::tooHot) {
        p.text(L"Stopped: the bowl got too hot.", p.rect(16, 232, width, 20), 13, stopRed, DT_CENTER);
    } else if (s.fault == PeakSnapshot::Fault::lostReadings) {
        p.text(L"Stopped: the Peak Pro stopped answering.", p.rect(16, 232, width, 20), 13, stopRed, DT_CENTER);
    } else if (cleaningDoneNote && !heating) {
        p.text(L"Cleaning is done. When it's just warm, wipe it with a dry swab.", p.rect(16, 232, width, 20), 13, good,
               DT_CENTER);
    } else if (s.fault == PeakSnapshot::Fault::cleaningNotFollowed) {
        p.text(L"Cleaning stopped: the Peak Pro heated more than it should.", p.rect(16, 232, width, 20), 13, stopRed,
               DT_CENTER);
    }

    const int third = (width - 16) / 3;
    if (heating) {
        button(p, next, p.rect(16, 256, third, 52), L"+10 °F", card, primaryText, !v.busy && !s.cleaningCelsius,
               [] { app.addHeat(); });
        button(p, next, p.rect(24 + third, 256, third, 52), L"+10 s", card, primaryText,
               !v.busy && s.state == PeakState::active, [] { app.addTime(); });
        button(p, next, p.rect(32 + 2 * third, 256, third, 52), L"Stop", stopRed, primaryText, true, [] { app.stop(); });
    } else {
        const auto* selected = s.selectedSlot ? s.profile(*s.selectedSlot) : nullptr;
        const std::wstring label = selected ? L"Start " + widen(selected->name) : L"Start";
        const bool canStart = connected && selected && canStartHeating(s.state) && !v.busy;
        const int slot = s.selectedSlot.value_or(0);
        button(p, next, p.rect(16, 256, width - 108, 52), label, heat, background, canStart, [slot] { app.start(slot); });
        button(p, next, p.rect(16 + width - 100, 256, 100, 52), L"Clean", card, primaryText, true,
               [] { page = Page::cleaning; });
    }

    p.text(L"PROFILES", p.rect(20, 322, 200, 20), 12, secondaryText, DT_LEFT, true);
    rightLink(p, next, 316, L"Saved \u203a", [] { page = Page::profiles; });
    const int half = (width - 8) / 2;
    for (int slot = 0; slot < limits::slots; ++slot) {
        const int x = 16 + (slot % 2) * (half + 8);
        const int y = 346 + (slot / 2) * 72;
        const RECT r = p.rect(x, y, half, 64);
        const auto* profile = connected ? s.profile(slot) : nullptr;
        const bool enabled = profile && !heating && !v.busy;
        const bool isPressed = pressed && *pressed == next.size() && enabled;
        p.fill(r, isPressed ? cardPressed : card);
        next.push_back({r, enabled ? std::function<void()>([slot] { app.select(slot); }) : nullptr});
        if (profile) {
            if (s.selectedSlot == slot) p.outline(r, heat);
            p.text(widen(profile->name), p.rect(x + 14, y + 8, half - 84, 24), 15, primaryText, DT_LEFT, true);
            p.text(fahrenheit(profile->celsius) + format(L" · %.0f s", profile->seconds), p.rect(x + 14, y + 34, half - 76, 20),
                   13, secondaryText);
            const auto colors = swatches(*profile);
            const int count = static_cast<int>(colors.size());
            if (count > 0) {
                const int stripWidth = 56;
                const int left = x + half - 14 - stripWidth;
                const RECT strip = p.rect(left - 4, y + 6, stripWidth + 8, 26);
                const bool canPaint = enabled && (profile->light.has_value() || profile->pattern.has_value());
                if (pressed && *pressed == next.size() && canPaint) p.fill(strip, cardPressed, 8);
                for (int i = 0; i < count; ++i) {
                    const int segment = stripWidth / count;
                    const auto& c = colors[static_cast<size_t>(i)];
                    const bool off = c.red == 0 && c.green == 0 && c.blue == 0;
                    p.fill(p.rect(left + i * segment, y + 12, segment - (count > 1 ? 2 : 0), 14),
                           off ? cardPressed : RGB(c.red, c.green, c.blue), 4);
                }
                next.push_back({strip, canPaint ? std::function<void()>([slot] { app.pickColor(slot); }) : nullptr});
            }
            const RECT edit = p.rect(x + half - 58, y + 34, 50, 24);
            const bool isEditPressed = pressed && *pressed == next.size() && enabled;
            if (isEditPressed) p.fill(edit, cardPressed, 8);
            p.text(L"Edit", edit, 13, enabled ? heat : disabledText, DT_CENTER, true);
            next.push_back({edit, enabled ? std::function<void()>([slot] { openEditor(slot); }) : nullptr});
        }
    }

    int y = 508;
    if (!v.found.empty()) {
        for (const auto& peak : v.found) {
            const auto label = widen(peak.name) + L"  ·  " + widen(formatAddress(peak.address));
            const auto address = peak.address;
            const auto peakName = peak.name;
            button(p, next, p.rect(16, y, width, 40), label, card, primaryText, true,
                   [address, peakName] { app.useDevice(address, peakName); });
            y += 46;
        }
    } else {
        const int columns = v.hasDevice ? 2 : 1;
        const int w = (width - 8 * (columns - 1)) / columns;
        button(p, next, p.rect(16, y, w, 40), L"Disconnect", card, primaryText, !heating, [] { app.disconnect(); });
        if (v.hasDevice) {
            button(p, next, p.rect(16 + w + 8, y, w, 40), L"Forget", card, secondaryText, !heating,
                   [] { app.forget(); });
        }
        y += 46;
    }

    if (!v.status.empty()) {
        RECT r = p.rect(16, y + 4, width, 56);
        p.wrapped(v.status, r, 13, secondaryText);
    }

    hits = std::move(next);
}

void paintDeck(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const int width = windowWidth - 32;
    const auto& d = builder.device();

    backButton(p, next, [] { page = builderReturn; });
    p.text(L"Stream Deck layout", p.rect(72, 14, width - 56, 32), 20, primaryText, DT_LEFT, true);

    p.text(L"DEVICE", p.rect(20, 62, 200, 20), 12, secondaryText, DT_LEFT, true);
    const std::wstring deviceLabel = widen(d.name) + (builder.models.size() > 1 ? L"   ›" : L"");
    button(p, next, p.rect(16, 84, width, 40), deviceLabel, card, primaryText, builder.models.size() > 1,
           [] { builder.nextDevice(); });

    p.text(L"KEYS  ·  click to change", p.rect(20, 138, width, 20), 12, secondaryText, DT_LEFT, true);
    const int gap = 8;
    const int cell = std::min(76, (width - gap * (d.columns - 1)) / d.columns);
    const int gridWidth = cell * d.columns + gap * (d.columns - 1);
    const int left = 16 + (width - gridWidth) / 2;
    int y = 162;
    for (int row = 0; row < d.rows; ++row) {
        for (int column = 0; column < d.columns; ++column) {
            const size_t index = static_cast<size_t>(row * d.columns + column);
            const auto slot = builder.layout.keys[index];
            const RECT r = p.rect(left + column * (cell + gap), y + row * (cell + gap), cell, cell);
            const bool isPressed = pressed && *pressed == next.size();
            p.fill(r, isPressed ? cardPressed : slot == deck::Slot::empty ? RGB(16, 16, 18) : card, 10);
            if (slot == deck::Slot::empty) {
                p.outline(r, RGB(44, 44, 46), 10);
            } else {
                std::wstring title = widen(deck::label(slot));
                COLORREF color = slot == deck::Slot::session ? heat : primaryText;
                const int profileSlot = static_cast<int>(slot) - static_cast<int>(deck::Slot::profile1);
                if (profileSlot >= 0 && profileSlot < limits::slots) {
                    if (const auto* profile = s.profile(profileSlot)) {
                        title = widen(profile->name);
                        const auto colors = swatches(*profile);
                        const int count = std::min<int>(static_cast<int>(colors.size()), 6);
                        const int stripWidth = cell - 20;
                        for (int i = 0; i < count; ++i) {
                            const auto& c = colors[static_cast<size_t>(i)];
                            p.fill(p.rect(left + column * (cell + gap) + 10 + i * stripWidth / count,
                                          y + row * (cell + gap) + 10, stripWidth / count - 2, 6),
                                   RGB(c.red, c.green, c.blue), 3);
                        }
                    }
                }
                p.wrapped(title, p.rect(left + column * (cell + gap) + 4, y + row * (cell + gap) + cell / 2 - 10, cell - 8, 40),
                          11, color);
            }
            next.push_back({r, [index] { builder.change(index, false); }});
        }
    }
    y += d.rows * (cell + gap) + 6;

    if (d.dials > 0) {
        p.text(L"DIALS", p.rect(20, y, width, 20), 12, secondaryText, DT_LEFT, true);
        y += 24;
        const int dialWidth = (width - gap * (d.dials - 1)) / d.dials;
        for (int i = 0; i < d.dials; ++i) {
            const auto slot = builder.layout.dials[static_cast<size_t>(i)];
            const int x = 16 + i * (dialWidth + gap);
            const RECT r = p.rect(x, y, dialWidth, 64);
            const bool isPressed = pressed && *pressed == next.size();
            p.fill(r, isPressed ? cardPressed : slot == deck::Slot::empty ? RGB(16, 16, 18) : card, 10);
            if (slot == deck::Slot::empty) p.outline(r, RGB(44, 44, 46), 10);
            const int knob = 22;
            p.dot(x + (dialWidth - knob) / 2, y + 8, knob, slot == deck::Slot::empty ? RGB(44, 44, 46) : RGB(72, 72, 74));
            p.text(widen(deck::label(slot)), p.rect(x, y + 36, dialWidth, 22), 12,
                   slot == deck::Slot::sessionDial ? heat : primaryText, DT_CENTER, true);
            next.push_back({r, [i] { builder.change(static_cast<size_t>(i), true); }});
        }
        y += 76;
    }

    p.wrapped(d.dials > 0 ? L"Start needs a hold, on keys and dials. Any press of Start / Stop, or a tap on the dial screen, "
                            L"stops right away. Turning the Session dial only picks a profile."
                          : L"Start needs a hold, so a bump can't heat the Peak. Any press while heating stops right away.",
              p.rect(16, y, width, 54), 12, secondaryText);
    y += 62;

    const int half = (width - 8) / 2;
    button(p, next, p.rect(16, y, half, 44), L"Suggested", card, primaryText, true, [] { builder.reset(); });
    const bool ready = deckStatus() == DeckStatus::installed;
    button(p, next, p.rect(24 + half, y, half, 44), L"Add to Stream Deck", heat, background, ready, [] { builder.install(); });
    y += 52;
    const std::wstring note = !ready ? L"Add the Puffy plugin to Stream Deck first, from Settings." : builder.note;
    if (!note.empty()) p.wrapped(note, p.rect(16, y, width, 40), 12, ready ? good : stopRed);
}

bool streamDeckRunning() {
    static bool cached = false;
    static ULONGLONG checked = 0;
    if (checked != 0 && GetTickCount64() - checked < 3000) return cached;
    checked = GetTickCount64();
    cached = false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return cached;
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"StreamDeck.exe") == 0) {
            cached = true;
            break;
        }
    }
    CloseHandle(snapshot);
    return cached;
}

std::wstring shortVersion(const std::string& version) {
    std::string shown = version;
    while (shown.size() > 2 && shown.ends_with(".0") && std::count(shown.begin(), shown.end(), '.') > 2) {
        shown.resize(shown.size() - 2);
    }
    return widen(shown);
}

struct InfoRow {
    std::wstring label;
    std::wstring value;
    std::optional<COLORREF> dot;
};

int infoCard(Painter& p, int y, const std::vector<InfoRow>& rows) {
    const int width = windowWidth - 32;
    const int rowHeight = 34;
    const int height = static_cast<int>(rows.size()) * rowHeight + 12;
    p.fill(p.rect(16, y, width, height), card);
    int rowY = y + 6;
    for (const auto& row : rows) {
        int labelLeft = 30;
        if (row.dot) {
            p.dot(30, rowY + rowHeight / 2 - 4, 8, *row.dot);
            labelLeft = 44;
        }
        p.text(row.label, p.rect(labelLeft, rowY, 150 - labelLeft, rowHeight), 13, secondaryText);
        const int right = 16 + width - 14;
        p.text(row.value, p.rect(160, rowY, right - 160, rowHeight), 13, primaryText, DT_RIGHT);
        rowY += rowHeight;
    }
    return y + height;
}

int paintDeviceGroup(Painter& p, int y, const PeakInfo& info) {
    p.text(L"DEVICE", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
    y += 24;
    std::vector<InfoRow> rows;
    rows.push_back({L"Chamber", chamberName(info.chamber), std::nullopt});
    if (info.totalDabs) rows.push_back({L"Lifetime dabs", format(L"%d", *info.totalDabs), std::nullopt});
    std::wstring firmware = widen(info.firmwareBuild);
    if (info.firmware) {
        const auto letters = widen(firmwareLetters(*info.firmware));
        firmware = firmware.empty() ? letters : letters + L"-" + firmware;
    }
    rows.push_back({L"Firmware", firmware.empty() ? L"Unknown" : firmware, std::nullopt});
    if (!info.serialNumber.empty()) rows.push_back({L"Serial", widen(info.serialNumber), std::nullopt});
    return infoCard(p, y, rows) + 16;
}

int paintDeckGroup(Painter& p, std::vector<Hit>& next, int y) {
    const int width = windowWidth - 32;
    const auto status = deckStatus();
    const bool linked = pluginLink.isConnected();
    const auto info = pluginLink.deckInfo();

    p.text(L"STREAM DECK", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
    y += 24;

    std::vector<InfoRow> rows;
    if (status == DeckStatus::noStreamDeck) {
        rows.push_back({L"Stream Deck app", L"Not installed", std::nullopt});
    } else {
        std::wstring running = streamDeckRunning() ? L"Running" : L"Not running";
        if (!info.streamDeckVersion.empty()) running += L" \u00b7 " + shortVersion(info.streamDeckVersion);
        rows.push_back({L"Stream Deck app", running, streamDeckRunning() ? good : secondaryText});
        std::wstring plugin = L"Not installed";
        if (status == DeckStatus::installed) plugin = shortVersion(installedPluginVersion) + L" \u00b7 up to date";
        if (status == DeckStatus::outdated) {
            plugin = (installedPluginVersion.empty() ? std::wstring(L"Old version") : shortVersion(installedPluginVersion)) +
                     L" \u00b7 update ready";
        }
        rows.push_back({L"Puffy plugin", plugin, std::nullopt});
        if (status != DeckStatus::notInstalled) {
            rows.push_back({L"Plugin link", linked ? L"Connected to Puffy" : L"Waiting for Stream Deck",
                            linked ? good : secondaryText});
        }
        if (linked && info.known) {
            if (info.devices.empty()) rows.push_back({L"Devices", L"None plugged in", std::nullopt});
            for (size_t i = 0; i < info.devices.size(); ++i) {
                rows.push_back({i == 0 ? L"Devices" : L"", widen(info.devices[i]), std::nullopt});
            }
        }
    }
    y = infoCard(p, y, rows) + 8;

    if (status == DeckStatus::noStreamDeck) {
        p.wrapped(L"Install Elgato's Stream Deck app, then come back here to add Puffy's keys and dials.",
                  p.rect(20, y, width - 8, 40), 12, secondaryText, DT_LEFT);
        return y + 44;
    }
    const int half = (width - 8) / 2;
    button(p, next, p.rect(16, y, half, 40), L"Layout editor", card, heat, true, [] {
        builder.open();
        builderReturn = Page::settings;
        page = Page::deck;
    });
    const wchar_t* install = status == DeckStatus::notInstalled ? L"Install plugin"
                             : status == DeckStatus::outdated   ? L"Update plugin"
                                                                : L"Reinstall plugin";
    button(p, next, p.rect(24 + half, y, half, 40), install, card, primaryText, true, [] { installPlugin(); });
    y += 48;
    std::wstring hint;
    if (status == DeckStatus::installed && !linked) {
        hint = streamDeckRunning() ? L"Stream Deck is running but hasn't started the plugin. Reinstall it, or restart Stream Deck."
                                   : L"Open Stream Deck, and the plugin connects by itself.";
    } else if (status != DeckStatus::installed) {
        hint = L"Stream Deck asks before it installs the plugin.";
    }
    if (!hint.empty()) {
        p.wrapped(hint, p.rect(20, y, width - 8, 40), 12, secondaryText, DT_LEFT);
        y += 40;
    }
    return y;
}

void paintDisconnected(Painter& p, std::vector<Hit>& next, const App::View& v) {
    const int width = windowWidth - 32;
    const bool connecting = v.snapshot.connection == Connection::connecting;
    p.text(L"Puffy", p.rect(16, 14, width - 120, 30), 22, primaryText, DT_LEFT, true);
    rightLink(p, next, 16, L"Settings \u203a", [] { openSettings(); });

    std::wstring heading = L"Connect your Peak Pro";
    std::wstring detail = L"Turn it on, close Puffco's app and Puffy on your phone, then find it here.";
    if (v.paused) {
        heading = L"Disconnected";
        detail = L"Puffy stays disconnected, so Puffco's app or your phone can use the Peak Pro. Connect again when you want.";
    } else if (v.hasDevice) {
        heading = connecting ? L"Connecting…" : L"Looking for your Peak Pro";
        detail = L"Make sure it's on and nearby. It talks to one app at a time, so close Puffco's app and Puffy on "
                 L"your phone.";
    }
    int y = 64;
    p.fill(p.rect(16, y, width, 124), card, 16);
    p.text(heading, p.rect(32, y + 20, width - 32, 30), 20, primaryText, DT_CENTER, true);
    p.wrapped(detail, p.rect(40, y + 58, width - 48, 48), 13, secondaryText);
    y += 124;
    if (!v.status.empty() && v.status.rfind(L"Connecting", 0) != 0) {
        RECT r = p.rect(24, y + 10, width - 16, 40);
        p.wrapped(v.status, r, 12, secondaryText);
        y += 50;
    }

    y += 16;
    if (!v.found.empty()) {
        p.text(L"NEARBY", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
        y += 24;
        for (const auto& peak : v.found) {
            const auto label = widen(peak.name) + L"  ·  " + widen(formatAddress(peak.address));
            const auto address = peak.address;
            const auto peakName = peak.name;
            button(p, next, p.rect(16, y, width, 44), label, card, primaryText, true,
                   [address, peakName] { app.useDevice(address, peakName); });
            y += 52;
        }
    }
    const std::wstring find = v.scanning ? L"Looking…" : v.hasDevice ? L"Find another Peak" : L"Find Peak";
    if (v.paused) {
        button(p, next, p.rect(16, y, width, 52), L"Connect", heat, background, true, [] { app.reconnect(); });
        y += 60;
        button(p, next, p.rect(16, y, width, 40), find, card, primaryText, !v.scanning, [] { app.scan(); });
        y += 48;
    } else {
        button(p, next, p.rect(16, y, width, 52), find, heat, background, !v.scanning, [] { app.scan(); });
        y += 60;
    }
    if (v.hasDevice) {
        button(p, next, p.rect(16, y, width, 40), L"Forget this Peak", card, secondaryText, true, [] { app.forget(); });
        y += 48;
    }
    button(p, next, p.rect(16, y, width, 40), L"Saved profiles", card, primaryText, true, [] { page = Page::profiles; });
}

int setupStep(Painter& p, std::vector<Hit>& next, int y, const std::wstring& title, const std::wstring& detail, bool done,
              const std::wstring& action, std::function<void()> onAction) {
    const int width = windowWidth - 32;
    const int height = detail.empty() ? 64 : 92;
    const int middle = y + height / 2;
    p.fill(p.rect(16, y, width, height), card, 14);
    const int textLeft = 32;
    const int buttonWidth = 112;
    const int textWidth = width - (textLeft - 16) - buttonWidth - 28;
    if (detail.empty()) {
        p.text(title, p.rect(textLeft, middle - 12, textWidth, 24), 15, primaryText, DT_LEFT, true);
    } else {
        p.text(title, p.rect(textLeft, middle - 32, textWidth, 24), 15, primaryText, DT_LEFT, true);
        p.wrapped(detail, p.rect(textLeft, middle - 6, textWidth, 38), 12, secondaryText, DT_LEFT);
    }
    button(p, next, p.rect(16 + width - 14 - buttonWidth, middle - 18, buttonWidth, 36), action, done ? cardPressed : heat,
           done ? primaryText : background, true, std::move(onAction));
    return y + height;
}

void finishSetup() {
    changeSettings([](Saved& s) { s.deckSetupDone = true; });
    page = Page::main;
}

void paintSetup(Painter& p, std::vector<Hit>& next) {
    const int width = windowWidth - 32;
    p.text(L"Set up Stream Deck", p.rect(16, 18, width, 36), 24, primaryText, DT_LEFT, true);

    const auto status = deckStatus();
    const bool pluginReady = status == DeckStatus::installed;
    int y = setupStep(p, next, 72, L"Install Puffy Plugin",
                      pluginReady ? L"Installed." : L"Opens Stream Deck to finish installation.", pluginReady,
                      pluginReady ? L"Reinstall" : status == DeckStatus::outdated ? L"Update" : L"Install",
                      [] { installPlugin(); });

    const bool startsWithWindows = system::startsWithWindows();
    y = setupStep(p, next, y + 10, L"Start with Windows", L"", startsWithWindows, startsWithWindows ? L"Turn off" : L"Turn on",
              [startsWithWindows] { system::setStartsWithWindows(!startsWithWindows, system::exePath()); });

    const int half = (width - 8) / 2;
    const int buttons = y + 28;
    button(p, next, p.rect(16, buttons, half, 44), L"Skip for now", card, secondaryText, true, [] { finishSetup(); });
    button(p, next, p.rect(24 + half, buttons, half, 44), L"Done", heat, background, true, [] { finishSetup(); });
    p.text(L"You can do all of this later in Settings.", p.rect(16, buttons + 54, width, 20), 12, secondaryText,
           DT_CENTER);
}

void paintCleaning(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const int width = windowWidth - 32;
    const bool connected = s.connection == Connection::connected;
    static float chosen = loadSettings().cleaningFahrenheit;

    backButton(p, next, [] { page = Page::main; });
    p.text(L"Cleaning", p.rect(72, 14, width - 56, 32), 20, primaryText, DT_LEFT, true);
    p.wrapped(L"Warms the empty chamber for 30 seconds, so residue softens and wipes off.", p.rect(16, 66, width, 40), 14,
              secondaryText);

    p.text(L"TEMPERATURE", p.rect(20, 118, 200, 20), 12, secondaryText, DT_LEFT, true);
    const float choices[] = {300, 325, 350};
    const int third = (width - 16) / 3;
    for (int i = 0; i < 3; ++i) {
        const float value = choices[i];
        const bool isChosen = std::abs(chosen - value) < 0.5f;
        button(p, next, p.rect(16 + i * (third + 8), 142, third, 44), format(L"%.0f °F", value), isChosen ? primaryText : card,
               isChosen ? background : primaryText, true, [value] {
                   chosen = value;
                   changeSettings([value](Saved& saved) { saved.cleaningFahrenheit = value; });
               });
    }

    const bool canStart = connected && canStartHeating(s.state) && !v.busy;
    button(p, next, p.rect(16, 210, width, 52), L"Start cleaning", primaryText, background, canStart, [] {
        const int answer = MessageBoxW(app.window,
                                       L"Never heat it with alcohol or another cleaner inside. The vapor can catch fire.",
                                       L"Is the chamber empty and dry?", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
        if (answer != IDOK) return;
        app.startCleaning(chosen);
        page = Page::main;
    });
    std::wstring note;
    if (!connected) note = L"Connect the Peak Pro first.";
    else if (isHeating(s.state)) note = L"Wait until the Peak Pro has stopped heating.";
    else note = L"Cleaning borrows profile 4 for 30 seconds and puts it back right after.";
    p.wrapped(note, p.rect(16, 274, width, 40), 12, secondaryText);

    p.text(L"AFTERWARDS", p.rect(20, 330, 200, 20), 12, secondaryText, DT_LEFT, true);
    p.wrapped(L"Let the chamber cool until it's just warm, then wipe it out with a dry cotton swab. For a deep clean, "
              L"clean the glass, the carb cap and the cooled chamber, and let everything dry completely before you heat it "
              L"again.",
              p.rect(16, 354, width, 100), 13, secondaryText);
}

ProfileShelf& shelf() {
    static ProfileShelf shelf(std::filesystem::path(ipc::dataFolder()) / L"profiles.json");
    return shelf;
}

ProfileReceiver& receiver() {
    static ProfileReceiver receiver(shelf(), [] {
        if (app.window) PostMessageW(app.window, WM_APP_REFRESH, 0, 0);
    });
    return receiver;
}

ProfileSender& sender() {
    static ProfileSender sender([] {
        if (app.window) PostMessageW(app.window, WM_APP_REFRESH, 0, 0);
    });
    return sender;
}

std::optional<std::string> placing;
std::optional<std::set<std::string>> choosing;
std::vector<SavedProfile> lastSent;

HeatProfile forShowing(const SavedProfile& saved, LightLayout layout) {
    HeatProfile profile;
    profile.name = saved.name;
    profile.celsius = saved.celsius;
    profile.seconds = saved.seconds;
    profile.storedLight = saved.light;
    if (saved.light) {
        profile.light = saved.light->light(layout);
        profile.pattern = saved.light->pattern(layout);
    }
    if (profile.light) profile.color = profile.light->main();
    if (profile.pattern) profile.color = profile.pattern->main();
    return profile;
}

int paintReceiving(Painter& p, std::vector<Hit>& next, int y) {
    using Step = ProfileReceiver::Step;
    const int width = windowWidth - 32;
    const auto r = receiver().view();
    if (r.step == Step::idle) {
        const int half = (width - 8) / 2;
        button(p, next, p.rect(16, y, half, 48), L"Get from phone", heat, background, true, [] { receiver().start(); });
        button(p, next, p.rect(24 + half, y, half, 48), L"Send to phone", card, heat, !shelf().profiles().empty(), [] {
            std::set<std::string> all;
            for (const auto& saved : shelf().profiles()) all.insert(saved.id);
            placing.reset();
            choosing = all;
        });
        y += 54;
        p.wrapped(L"Moves profiles to and from Puffy on your phone over Bluetooth.",
                  p.rect(24, y, width - 16, 36), 12, secondaryText);
        return y + 40;
    }
    const int top = y;
    int height = 0;
    switch (r.step) {
    case Step::searching:
    case Step::connecting:
        height = 132;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(r.step == Step::searching ? L"Looking for your phone…" : L"Connecting…", p.rect(32, top + 16, width - 32, 26),
               16, primaryText, DT_CENTER, true);
        p.wrapped(r.message, p.rect(40, top + 46, width - 48, 36), 13, secondaryText);
        button(p, next, p.rect(16 + (width - 120) / 2, top + 86, 120, 34), L"Cancel", cardPressed, primaryText, true,
               [] { receiver().cancel(); });
        break;
    case Step::comparing:
        height = 172;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(L"Is this the code on your phone?", p.rect(32, top + 14, width - 32, 24), 15, primaryText, DT_CENTER, true);
        p.text(r.code, p.rect(16, top + 40, width, 60), 48, heat, DT_CENTER, true);
        p.wrapped(r.message, p.rect(40, top + 100, width - 48, 34), 12, secondaryText);
        button(p, next, p.rect(16 + (width - 120) / 2, top + 130, 120, 32), L"Cancel", cardPressed, primaryText, true,
               [] { receiver().cancel(); });
        break;
    case Step::done: {
        std::wstring detail;
        for (const auto& [name, reason] : r.skipped) {
            detail += L"Skipped \u201c" + widen(name) + L"\u201d: " + widen(reason) + L"\n";
        }
        height = 112 + 18 * static_cast<int>(r.skipped.size());
        p.fill(p.rect(16, top, width, height), card, 16);
        const std::wstring heading = r.received == 1 ? L"Got 1 profile" : format(L"Got %d profiles", r.received);
        p.text(heading, p.rect(32, top + 16, width - 32, 26), 16, good, DT_CENTER, true);
        if (!detail.empty()) p.wrapped(detail, p.rect(32, top + 46, width - 32, 18 * static_cast<int>(r.skipped.size()) + 4), 12, secondaryText);
        button(p, next, p.rect(16 + (width - 120) / 2, top + height - 50, 120, 34), L"OK", cardPressed, primaryText, true,
               [] { receiver().dismiss(); });
        break;
    }
    case Step::failed: {
        height = 128;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(L"Didn't get the profiles", p.rect(32, top + 16, width - 32, 26), 16, primaryText, DT_CENTER, true);
        p.wrapped(r.message, p.rect(40, top + 44, width - 48, 36), 12, secondaryText);
        const int half = 120;
        button(p, next, p.rect(16 + width / 2 - half - 4, top + 84, half, 34), L"Try again", heat, background, true,
               [] { receiver().start(); });
        button(p, next, p.rect(16 + width / 2 + 4, top + 84, half, 34), L"OK", cardPressed, primaryText, true,
               [] { receiver().dismiss(); });
        break;
    }
    case Step::idle:
        break;
    }
    return top + height + 16;
}

int paintSending(Painter& p, std::vector<Hit>& next, int y) {
    using Step = ProfileSender::Step;
    const int width = windowWidth - 32;
    const auto r = sender().view();
    const int top = y;
    int height = 0;
    const int half = 120;
    switch (r.step) {
    case Step::idle: {
        if (!choosing) return y;
        const int count = static_cast<int>(choosing->size());
        height = 110;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(L"Choose profiles to send", p.rect(32, top + 14, width - 32, 24), 16, primaryText, DT_CENTER, true);
        p.text(L"On your phone, open Profiles and tap Get from PC.", p.rect(32, top + 38, width - 32, 20), 12, secondaryText,
               DT_CENTER);
        button(p, next, p.rect(16 + width / 2 - half - 4, top + 66, half + 20, 34),
               count == 1 ? std::wstring(L"Send 1 profile") : format(L"Send %d profiles", count), heat, background, count > 0, [] {
                   std::vector<SavedProfile> chosen;
                   for (const auto& saved : shelf().profiles()) {
                       if (choosing && choosing->count(saved.id)) chosen.push_back(saved);
                   }
                   choosing.reset();
                   lastSent = chosen;
                   sender().start(chosen);
               });
        button(p, next, p.rect(16 + width / 2 + 24, top + 66, half - 20, 34), L"Cancel", cardPressed, primaryText, true,
               [] { choosing.reset(); });
        break;
    }
    case Step::searching:
    case Step::connecting:
    case Step::sending:
        height = 132;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(r.step == Step::searching ? L"Looking for your phone…" : r.step == Step::connecting ? L"Connecting…" : L"Waiting for your phone",
               p.rect(32, top + 16, width - 32, 26), 16, primaryText, DT_CENTER, true);
        p.wrapped(r.step == Step::sending ? L"Tap Keep on your phone to finish." : r.message, p.rect(40, top + 46, width - 48, 36), 13, secondaryText);
        button(p, next, p.rect(16 + (width - 120) / 2, top + 86, 120, 34), L"Cancel", cardPressed, primaryText, true,
               [] { sender().cancel(); });
        break;
    case Step::comparing:
        height = 176;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(L"Does your phone show this code?", p.rect(32, top + 14, width - 32, 24), 15, primaryText, DT_CENTER, true);
        p.text(r.code, p.rect(16, top + 40, width, 60), 48, heat, DT_CENTER, true);
        p.wrapped(L"Only send if the codes match.", p.rect(40, top + 102, width - 48, 20), 12, secondaryText);
        button(p, next, p.rect(16 + width / 2 - half - 4, top + 130, half, 34), L"Send", heat, background, true,
               [] { sender().confirm(); });
        button(p, next, p.rect(16 + width / 2 + 4, top + 130, half, 34), L"Cancel", cardPressed, primaryText, true,
               [] { sender().cancel(); });
        break;
    case Step::done: {
        height = r.kept < r.sent ? 130 : 112;
        p.fill(p.rect(16, top, width, height), card, 16);
        const std::wstring heading = r.kept == 1 ? L"Sent 1 profile" : format(L"Sent %d profiles", r.kept);
        p.text(heading, p.rect(32, top + 16, width - 32, 26), 16, good, DT_CENTER, true);
        if (r.kept < r.sent) {
            p.wrapped(format(L"Your phone skipped %d outside Puffy's limits.", r.sent - r.kept),
                      p.rect(32, top + 46, width - 32, 22), 12, secondaryText);
        } else {
            p.wrapped(L"They're under Saved in Puffy on your phone.", p.rect(32, top + 46, width - 32, 22), 12, secondaryText);
        }
        button(p, next, p.rect(16 + (width - 120) / 2, top + height - 50, 120, 34), L"OK", cardPressed, primaryText, true,
               [] { sender().dismiss(); });
        break;
    }
    case Step::failed:
        height = 128;
        p.fill(p.rect(16, top, width, height), card, 16);
        p.text(L"Didn't send the profiles", p.rect(32, top + 16, width - 32, 26), 16, primaryText, DT_CENTER, true);
        p.wrapped(r.message, p.rect(40, top + 44, width - 48, 36), 12, secondaryText);
        button(p, next, p.rect(16 + width / 2 - half - 4, top + 84, half, 34), L"Try again", heat, background, true,
               [] { sender().start(lastSent); });
        button(p, next, p.rect(16 + width / 2 + 4, top + 84, half, 34), L"OK", cardPressed, primaryText, true,
               [] { sender().dismiss(); });
        break;
    }
    return top + height + 16;
}

void paintProfiles(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const int width = windowWidth - 32;
    const bool connected = s.connection == Connection::connected;
    const bool canPlace = connected && !isHeating(s.state) && !v.busy;
    const auto layout = connected ? s.info.lightLayout : LightLayout::original;

    backButton(p, next, [] {
        receiver().cancel();
        receiver().dismiss();
        sender().cancel();
        sender().dismiss();
        placing.reset();
        choosing.reset();
        page = Page::main;
    });
    p.text(L"Saved profiles", p.rect(72, 14, width - 56, 32), 20, primaryText, DT_LEFT, true);

    const bool isSending = choosing || sender().view().step != ProfileSender::Step::idle;
    int y = isSending ? paintSending(p, next, 62) : paintReceiving(p, next, 62);

    const auto profiles = shelf().profiles();
    p.text(L"ON THIS PC", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
    y += 24;
    if (profiles.empty()) {
        p.wrapped(L"No saved profiles yet.", p.rect(24, y, width - 16, 24), 13, secondaryText, DT_LEFT);
        y += 32;
    }
    for (const auto& saved : profiles) {
        const bool isPlacing = placing == saved.id;
        const int height = isPlacing ? 116 : 64;
        p.fill(p.rect(16, y, width, height), card);
        const auto shown = forShowing(saved, layout);
        const auto colors = swatches(shown);
        int textLeft = 30;
        if (!colors.empty()) {
            const int count = std::min<int>(static_cast<int>(colors.size()), 7);
            const int segment = std::max(4, 28 / count);
            for (int i = 0; i < count; ++i) {
                const auto& c = colors[static_cast<size_t>(i)];
                const bool off = c.red == 0 && c.green == 0 && c.blue == 0;
                p.fill(p.rect(30 + i * segment, y + 25, segment - (count > 1 ? 1 : 0), 14), off ? cardPressed : RGB(c.red, c.green, c.blue), 4);
            }
            textLeft = 30 + segment * count + 12;
        }
        const int textWidth = width - (textLeft - 16) - 160;
        p.text(widen(saved.name.empty() ? std::string("Untitled") : saved.name), p.rect(textLeft, y + 10, textWidth, 24), 15,
               primaryText, DT_LEFT, true);
        p.text(fahrenheit(saved.celsius) + format(L" \u00b7 %.0f s", saved.seconds), p.rect(textLeft, y + 34, textWidth, 20), 13,
               secondaryText);
        const auto id = saved.id;
        if (!choosing) {
            p.text(L"Edit", p.rect(textLeft, y + 34, textWidth, 20), 13, heat, DT_RIGHT, true);
            next.push_back({p.rect(16, y, width - 160, 64), [id] { openSavedEditor(id); }});
        }
        if (choosing) {
            const bool chosen = choosing->count(id) > 0;
            button(p, next, p.rect(16 + width - 52, y + 15, 38, 34), chosen ? L"\u2713" : L"", chosen ? primaryText : cardPressed,
                   background, true, [id, chosen] {
                       if (!choosing) return;
                       if (chosen) choosing->erase(id);
                       else choosing->insert(id);
                   });
            y += height + 8;
            continue;
        }
        button(p, next, p.rect(16 + width - 150, y + 15, 106, 34), isPlacing ? L"Cancel" : L"Put on Peak", cardPressed,
               isPlacing ? primaryText : heat, isPlacing || canPlace, [id, isPlacing] {
                   if (isPlacing) placing.reset();
                   else placing = id;
               });
        const auto name = saved.name;
        button(p, next, p.rect(16 + width - 38, y + 15, 30, 34), L"\u00d7", cardPressed, secondaryText, true, [id, name] {
            const auto question = L"Delete \u201c" + (name.empty() ? std::wstring(L"Untitled") : widen(name)) + L"\u201d from this PC? This also deletes its lights or theme.";
            if (MessageBoxW(app.window, question.c_str(), L"Delete saved profile?", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK) {
                return;
            }
            if (placing == id) placing.reset();
            try {
                shelf().remove(id);
            } catch (const std::exception& error) {
                MessageBoxW(app.window, widen(error.what()).c_str(), L"Puffy", MB_OK | MB_ICONERROR);
            }
        });
        if (isPlacing) {
            p.text(L"Replace which profile on the Peak?", p.rect(30, y + 60, width - 28, 20), 12, secondaryText);
            const int quarter = (width - 28 - 18) / 4;
            for (int slot = 0; slot < limits::slots; ++slot) {
                const auto* current = s.profile(slot);
                const std::wstring label = current && !current->name.empty() ? widen(current->name) : format(L"%d", slot + 1);
                const auto chosen = saved;
                const auto replaced = current ? current->name : std::string();
                button(p, next, p.rect(30 + slot * (quarter + 6), y + 80, quarter, 28), label, cardPressed, primaryText, canPlace,
                       [slot, chosen, replaced] {
                           const auto question = L"\u201c" + widen(replaced.empty() ? std::string("Profile") : replaced) +
                                                 L"\u201d on the Peak Pro is replaced by \u201c" + widen(chosen.name) +
                                                 L"\u201d, lights included.";
                           if (MessageBoxW(app.window, question.c_str(), L"Put it on the Peak?",
                                           MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK) {
                               return;
                           }
                           placing.reset();
                           app.replaceProfile(slot, chosen);
                       });
            }
        }
        y += height + 8;
    }
    std::wstring note;
    if (!connected && !profiles.empty()) note = L"Connect the Peak Pro to put a profile on it.";
    else if (connected && isHeating(s.state)) note = L"Wait until the Peak Pro has stopped heating.";
    if (!v.status.empty()) note = v.status;
    if (!note.empty()) p.wrapped(note, p.rect(16, y + 4, width, 40), 12, secondaryText);
}

HWND nameField = nullptr;
HFONT nameFont = nullptr;
RECT nameFieldPlace{};

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

LRESULT CALLBACK nameFieldProc(HWND field, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (message == WM_KEYDOWN && wParam == VK_ESCAPE) {
        app.stop();
        return 0;
    }
    if (message == WM_KEYDOWN && wParam == VK_RETURN) {
        SetFocus(GetParent(field));
        return 0;
    }
    if (message == WM_CHAR && (wParam == VK_RETURN || wParam == VK_ESCAPE)) return 0;
    return DefSubclassProc(field, message, wParam, lParam);
}

void placeNumberFields();

void placeNameField() {
    placeNumberFields();
    if (!nameField) return;
    const UINT dpi = GetDpiForWindow(app.window);
    const auto scale = [dpi](LONG value) { return MulDiv(value, static_cast<int>(dpi), 96); };
    if (nameFont) DeleteObject(nameFont);
    nameFont = CreateFontW(-scale(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Variable Display");
    SendMessageW(nameField, WM_SETFONT, reinterpret_cast<WPARAM>(nameFont), TRUE);
    const auto& r = nameFieldPlace;
    SetWindowPos(nameField, nullptr, scale(r.left), scale(r.top), scale(r.right - r.left), scale(r.bottom - r.top),
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void showNameField(const std::wstring& text, int x, int y, int width, size_t limit) {
    hideNameField();
    nameField = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 10,
                                10, app.window, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!nameField) return;
    SetWindowSubclass(nameField, nameFieldProc, 1, 0);
    SendMessageW(nameField, EM_SETLIMITTEXT, limit, 0);
    nameFieldPlace = {x + 12, y + 9, x + width - 12, y + 31};
    placeNameField();
}

void hideNumberFields();

void hideNameField() {
    hideNumberFields();
    if (!nameField) return;
    DestroyWindow(nameField);
    nameField = nullptr;
}

std::string nameFieldText() {
    if (!nameField) return {};
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(nameField)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(nameField, text.data(), static_cast<int>(text.size()))));
    return narrow(text);
}

enum class NumberField : int { temperature, time, boostHeat, boostTime };

struct NumberBox {
    HWND window = nullptr;
    RECT place{};
};
std::map<NumberField, NumberBox> numberBoxes;
HFONT numberFont = nullptr;
UINT numberFontDpi = 0;

void placeNumberBox(NumberBox& box) {
    const UINT dpi = GetDpiForWindow(app.window);
    const auto scale = [dpi](LONG value) { return MulDiv(value, static_cast<int>(dpi), 96); };
    if (!numberFont || numberFontDpi != dpi) {
        if (numberFont) DeleteObject(numberFont);
        numberFont = CreateFontW(-scale(16), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Variable Display");
        numberFontDpi = dpi;
        for (auto& [id, other] : numberBoxes) {
            if (other.window) SendMessageW(other.window, WM_SETFONT, reinterpret_cast<WPARAM>(numberFont), TRUE);
        }
    }
    SendMessageW(box.window, WM_SETFONT, reinterpret_cast<WPARAM>(numberFont), TRUE);
    const auto& r = box.place;
    SetWindowPos(box.window, nullptr, scale(r.left), scale(r.top), scale(r.right - r.left), scale(r.bottom - r.top),
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void placeNumberFields() {
    for (auto& [id, box] : numberBoxes) {
        if (box.window) placeNumberBox(box);
    }
}

void hideNumberFields() {
    for (auto& [id, box] : numberBoxes) {
        if (box.window) DestroyWindow(box.window);
    }
    numberBoxes.clear();
}

std::optional<NumberField> numberFieldOf(HWND window) {
    for (const auto& [id, box] : numberBoxes) {
        if (box.window == window) return id;
    }
    return std::nullopt;
}

// Shows `value` unless it's being typed in.
void numberBox(NumberField id, const std::wstring& value, int x, int y, int width, int height, bool enabled) {
    auto& box = numberBoxes[id];
    const RECT place{x, y, x + width, y + height};
    if (!box.window) {
        box.window = CreateWindowExW(0, L"EDIT", value.c_str(),
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_CENTER | ES_AUTOHSCROLL, 0, 0, 10, 10,
                                     app.window, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!box.window) return;
        SetWindowSubclass(box.window, nameFieldProc, 1, 0);
        SendMessageW(box.window, EM_SETLIMITTEXT, 3, 0);
        box.place = place;
        placeNumberBox(box);
    } else if (!EqualRect(&place, &box.place)) {
        box.place = place;
        placeNumberBox(box);
    }
    if (GetFocus() != box.window) {
        wchar_t shown[8] = {};
        GetWindowTextW(box.window, shown, 8);
        if (value != shown) SetWindowTextW(box.window, value.c_str());
    }
    if ((IsWindowEnabled(box.window) != FALSE) != enabled) EnableWindow(box.window, enabled);
}

void splitButton(Painter& p, std::vector<Hit>& out, int x, int y, bool enabled, std::function<void()> minus,
                 std::function<void()> plus) {
    const int half = 44;
    const size_t first = out.size();
    p.fill(p.rect(x, y, half * 2, 32), cardPressed);
    if (enabled && pressed && (*pressed == first || *pressed == first + 1)) {
        p.fill(p.rect(*pressed == first ? x : x + half, y, half, 32), heat, 12);
    }
    p.fill(p.rect(x + half, y + 8, 1, 16), card, 0);
    const COLORREF color = enabled ? primaryText : disabledText;
    p.text(L"\u2212", p.rect(x, y, half, 32), 18, color, DT_CENTER, true);
    p.text(L"+", p.rect(x + half, y, half, 32), 18, color, DT_CENTER, true);
    out.push_back({p.rect(x, y, half, 32), enabled ? std::move(minus) : nullptr});
    out.push_back({p.rect(x + half, y, half, 32), enabled ? std::move(plus) : nullptr});
}

void numberRow(Painter& p, std::vector<Hit>& next, int y, const std::wstring& label, NumberField id, int value,
               const std::wstring& unit, bool enabled, std::function<void()> minus, std::function<void()> plus) {
    const int width = windowWidth - 32;
    p.fill(p.rect(16, y, width, 56), card);
    p.text(label, p.rect(30, y, 140, 56), 15, enabled ? primaryText : secondaryText);
    const int splitX = 16 + width - 12 - 88;
    const int unitX = splitX - 40;
    const int boxX = unitX - 4 - 64;
    p.fill(p.rect(boxX, y + 12, 64, 32), cardPressed, 10);
    numberBox(id, std::to_wstring(value), boxX + 6, y + 17, 52, 22, enabled);
    p.text(unit, p.rect(unitX, y, 36, 56), 15, secondaryText);
    splitButton(p, next, splitX, y + 12, enabled, std::move(minus), std::move(plus));
}

void stepperRow(Painter& p, std::vector<Hit>& next, int y, const std::wstring& label, const std::wstring& value, bool enabled,
                const std::vector<std::pair<std::wstring, std::function<void()>>>& steps) {
    const int width = windowWidth - 32;
    p.fill(p.rect(16, y, width, 56), card);
    p.text(label, p.rect(30, y + 6, 150, 18), 12, secondaryText);
    p.text(value, p.rect(30, y + 24, 150, 26), 17, enabled ? primaryText : secondaryText, DT_LEFT, true);
    if (steps.size() == 2) {
        splitButton(p, next, 16 + width - 12 - 88, y + 12, enabled, steps[0].second, steps[1].second);
        return;
    }
    const int size = 40;
    const int count = static_cast<int>(steps.size());
    int x = 16 + width - 10 - count * size - (count - 1) * 6;
    for (const auto& [text, action] : steps) {
        button(p, next, p.rect(x, y + 12, size, 32), text, cardPressed, primaryText, enabled, action);
        x += size + 6;
    }
}

void toggleRow(Painter& p, std::vector<Hit>& next, int y, const std::wstring& label, bool on, bool enabled,
               std::function<void()> action) {
    const int width = windowWidth - 32;
    p.fill(p.rect(16, y, width, 48), card);
    p.text(label, p.rect(30, y, 200, 48), 15, enabled ? primaryText : secondaryText);
    button(p, next, p.rect(16 + width - 10 - 72, y + 8, 72, 32), on ? L"On" : L"Off", on ? primaryText : cardPressed,
           on ? background : primaryText, enabled, std::move(action));
}

struct ProfileDraft {
    // On the Peak, or -1 for a profile saved on this PC.
    int slot = 0;
    std::optional<SavedProfile> saved;
    HeatProfile original;
    float celsius = 0;
    float seconds = 0;
    std::optional<Boost> boost;
    std::optional<float> vapor;
};
ProfileDraft draft;

constexpr Boost standardBoost{10, 15};

void openEditor(int slot) {
    const auto s = app.view().snapshot;
    const auto* profile = s.profile(slot);
    if (!profile) return;
    hideNameField();
    draft = {slot, std::nullopt, *profile, profile->celsius, profile->seconds, profile->boost, profile->vapor};
    app.clearStatus();
    page = Page::editProfile;
    showNameField(widen(profile->name), 16, 84, windowWidth - 32, limits::profileNameBytes);
    InvalidateRect(app.window, nullptr, FALSE);
}

std::wstring savedEditorNote;

void openSavedEditor(const std::string& id) {
    for (const auto& saved : shelf().profiles()) {
        if (saved.id != id) continue;
        hideNameField();
        HeatProfile original;
        original.slot = -1;
        original.name = saved.name;
        original.celsius = saved.celsius;
        original.seconds = saved.seconds;
        original.boost = saved.boost;
        original.vapor = saved.vapor;
        draft = {-1, saved, original, saved.celsius, saved.seconds, saved.boost, saved.vapor};
        savedEditorNote.clear();
        page = Page::editProfile;
        showNameField(widen(saved.name), 16, 84, windowWidth - 32, limits::profileNameBytes);
        InvalidateRect(app.window, nullptr, FALSE);
        return;
    }
}

SavedProfile editedSaved(SavedProfile saved) {
    saved.name = nameFieldText();
    saved.celsius = draft.celsius;
    saved.seconds = draft.seconds;
    saved.boost = draft.boost;
    saved.vapor = draft.vapor;
    return saved;
}

// Whole degrees as shown, so the stored value only changes once it's edited.
void stepTemperature(int step) {
    const float shown = std::round(temperature::fahrenheit(draft.celsius));
    draft.celsius = temperature::celsius(std::clamp(shown + static_cast<float>(step), 400.0f, 590.0f));
}

void stepTime(int step) {
    draft.seconds = std::clamp(std::round(draft.seconds) + static_cast<float>(step), limits::minSeconds, limits::maxSeconds);
}

void stepBoost(float degrees, float seconds) {
    if (!draft.boost) return;
    draft.boost->fahrenheit = std::clamp(std::round(draft.boost->fahrenheit) + degrees, 0.0f, 36.0f);
    draft.boost->seconds = std::clamp(std::round(draft.boost->seconds) + seconds, 0.0f, 60.0f);
}

void typedNumber(NumberField id, HWND box) {
    wchar_t text[8] = {};
    GetWindowTextW(box, text, 8);
    if (!text[0]) return;
    const float value = static_cast<float>(_wtoi(text));
    switch (id) {
    case NumberField::temperature:
        draft.celsius = temperature::celsius(std::clamp(value, 400.0f, 590.0f));
        break;
    case NumberField::time:
        draft.seconds = std::clamp(value, limits::minSeconds, limits::maxSeconds);
        break;
    case NumberField::boostHeat:
        if (draft.boost) draft.boost->fahrenheit = std::clamp(value, 0.0f, 36.0f);
        break;
    case NumberField::boostTime:
        if (draft.boost) draft.boost->seconds = std::clamp(value, 0.0f, 60.0f);
        break;
    }
}

const wchar_t* vaporName(float level) {
    if (level < 0.25f) return L"Smooth";
    if (level < 0.75f) return L"Bold";
    if (level < 1.25f) return L"Intense";
    return L"Extreme";
}

void paintEditor(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const int width = windowWidth - 32;
    const bool isSaved = draft.saved.has_value();
    const bool connected = s.connection == Connection::connected;
    const bool canEdit = isSaved || (connected && !isHeating(s.state) && !v.busy && s.profile(draft.slot));

    backButton(p, next, [isSaved] {
        page = isSaved ? Page::profiles : Page::main;
        app.clearStatus();
    });
    const auto& originalName = draft.original.name;
    p.text(L"Edit " + (originalName.empty() ? std::wstring(L"Untitled") : widen(originalName)), p.rect(72, 14, width - 56, 32),
           20, primaryText, DT_LEFT, true);

    p.text(L"NAME", p.rect(20, 62, 200, 20), 12, secondaryText, DT_LEFT, true);
    p.fill(p.rect(16, 84, width, 40), card);
    int y = 136;

    numberRow(p, next, y, L"Temperature", NumberField::temperature,
              static_cast<int>(std::round(temperature::fahrenheit(draft.celsius))), L"\u00b0F", canEdit,
              [] { stepTemperature(-5); }, [] { stepTemperature(5); });
    y += 64;
    numberRow(p, next, y, L"Time", NumberField::time, static_cast<int>(std::round(draft.seconds)), L"s", canEdit,
              [] { stepTime(-5); }, [] { stepTime(5); });
    y += 68;

    if (draft.vapor) {
        p.text(L"VAPOR CONTROL", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
        y += 24;
        // Extreme is meant for the 3DXL chamber.
        const bool limited = s.info.chamber != Chamber::xl && !(draft.original.vapor && *draft.original.vapor > 1.25f);
        std::vector<float> levels{0, 0.5f, 1};
        if (!limited) levels.push_back(1.5f);
        const int count = static_cast<int>(levels.size());
        const int w = (width - 6 * (count - 1)) / count;
        for (int i = 0; i < count; ++i) {
            const float level = levels[static_cast<size_t>(i)];
            const bool chosen = std::abs(*draft.vapor - level) < 0.01f;
            button(p, next, p.rect(16 + i * (w + 6), y, w, 40), vaporName(level), chosen ? primaryText : card,
                   chosen ? background : primaryText, canEdit, [level] { draft.vapor = level; });
        }
        y += 46;
        if (limited) {
            p.text(L"Extreme needs a 3DXL chamber.", p.rect(20, y, width, 18), 12, secondaryText);
            y += 22;
        }
        y += 8;
    }

    if (draft.boost) {
        p.text(L"BOOST", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
        if (*draft.boost != standardBoost) {
            button(p, next, p.rect(16 + width - 70, y - 4, 70, 26), L"Reset", background, heat, canEdit,
                   [] { draft.boost = standardBoost; });
        }
        y += 24;
        numberRow(p, next, y, L"Heat", NumberField::boostHeat, static_cast<int>(std::round(draft.boost->fahrenheit)),
                  L"+\u00b0F", canEdit, [] { stepBoost(-1, 0); }, [] { stepBoost(1, 0); });
        y += 64;
        numberRow(p, next, y, L"Time", NumberField::boostTime, static_cast<int>(std::round(draft.boost->seconds)), L"+s",
                  canEdit, [] { stepBoost(0, -1); }, [] { stepBoost(0, 1); });
        y += 60;
        p.text(L"Press the Peak Pro's button twice during a session to boost.", p.rect(20, y, width, 18), 12, secondaryText);
        y += 30;
    }

    if (const auto* profile = isSaved ? nullptr : s.profile(draft.slot)) {
        const auto colors = swatches(*profile);
        const bool canPaint = canEdit && (profile->light.has_value() || profile->pattern.has_value());
        const RECT row = p.rect(16, y, width, 48);
        const bool isPressed = pressed && *pressed == next.size() && canPaint;
        p.fill(row, isPressed ? cardPressed : card);
        p.text(L"Lights", p.rect(30, y, 120, 48), 15, canPaint ? primaryText : secondaryText);
        const int count = std::min<int>(static_cast<int>(colors.size()), 7);
        for (int i = 0; i < count; ++i) {
            const auto& c = colors[static_cast<size_t>(i)];
            const bool off = c.red == 0 && c.green == 0 && c.blue == 0;
            p.fill(p.rect(16 + width - 14 - (count - i) * 20, y + 16, 16, 16), off ? cardPressed : RGB(c.red, c.green, c.blue), 16);
        }
        const int slot = draft.slot;
        next.push_back({row, canPaint ? std::function<void()>([slot] { app.pickColor(slot); }) : nullptr});
        y += 60;
    }

    const std::string name = nameFieldText();
    const auto& o = draft.original;
    const bool changed = name != o.name || draft.celsius != o.celsius || draft.seconds != o.seconds ||
                         draft.boost != o.boost || draft.vapor != o.vapor;
    const int half = (width - 8) / 2;
    if (isSaved) {
        button(p, next, p.rect(16, y, half, 48), L"Save", heat, background, changed, [] {
            const auto edited = editedSaved(*draft.saved);
            if (const auto problem = edited.problem()) {
                savedEditorNote = widen(PeakError(*problem).what());
                return;
            }
            try {
                shelf().add({edited});
                page = Page::profiles;
                hideNameField();
            } catch (const std::exception& error) {
                savedEditorNote = widen(error.what());
            }
        });
        button(p, next, p.rect(24 + half, y, half, 48), L"Save as New", card, primaryText, true, [] {
            auto copy = editedSaved(*draft.saved);
            copy.id = newProfileId();
            if (const auto problem = copy.problem()) {
                savedEditorNote = widen(PeakError(*problem).what());
                return;
            }
            try {
                shelf().add({copy});
                page = Page::profiles;
                hideNameField();
            } catch (const std::exception& error) {
                savedEditorNote = widen(error.what());
            }
        });
    } else {
        button(p, next, p.rect(16, y, half, 48), L"Save to Device", heat, background, canEdit && changed, [] {
            app.saveProfile(draft.slot, nameFieldText(), draft.celsius, draft.seconds, draft.boost, draft.vapor);
        });
        button(p, next, p.rect(24 + half, y, half, 48), L"Save as New", card, primaryText, canEdit, [] {
            const int slot = draft.slot;
            const auto name = nameFieldText();
            const auto celsius = draft.celsius;
            const auto seconds = draft.seconds;
            const auto boost = draft.boost;
            const auto vapor = draft.vapor;
            app.run(
                [=](PeakPro& peak) {
                    auto copy = peak.savedProfile(slot);
                    copy.name = name;
                    copy.celsius = celsius;
                    copy.seconds = seconds;
                    copy.boost = boost;
                    copy.vapor = vapor;
                    if (const auto problem = copy.problem()) throw PeakError(*problem);
                    shelf().add({copy});
                },
                L"Saved as new on this PC. It's under Saved profiles.");
        });
    }
    y += 56;
    std::wstring note;
    if (isSaved) {
        note = savedEditorNote.empty() ? L"Save as New keeps this as another saved profile. Its lights come along." : savedEditorNote;
    } else {
        if (!connected) note = L"Connect the Peak Pro to change its profiles.";
        else if (isHeating(s.state)) note = L"Wait until the Peak Pro has stopped heating.";
        if (!v.status.empty()) note = v.status;
        if (note.empty()) note = L"Save as New keeps it on this PC under Saved profiles, lights included. The Peak stays as it is.";
    }
    p.wrapped(note, p.rect(16, y, width, 40), 12, secondaryText);
}

std::optional<LightColor> lanternPick;

void openSettings() {
    const auto s = app.view().snapshot;
    app.clearStatus();
    page = Page::settings;
    if (s.connection == Connection::connected) {
        showNameField(widen(s.info.name), 16, 84, windowWidth - 32 - 96, limits::deviceNameBytes);
    }
    InvalidateRect(app.window, nullptr, FALSE);
}

int paintBatteryLearning(Painter& p, std::vector<Hit>& next, int y, const App::View& v) {
    const auto& e = v.battery;
    std::vector<InfoRow> rows;
    rows.push_back({L"Per session",
                    e.perSession ? format(L"%.1f %% \u00b7 from %d sessions", *e.perSession, e.sessionsSeen)
                                 : format(L"Learning \u00b7 %d of %d sessions", e.sessionsSeen, battery::sessionsNeeded),
                    std::nullopt});
    if (v.deviceSessionsLeft) {
        rows.push_back({L"Peak's estimate",
                        format(L"%d %s left", *v.deviceSessionsLeft, *v.deviceSessionsLeft == 1 ? L"session" : L"sessions"),
                        std::nullopt});
    }
    if (e.health) rows.push_back({L"Condition", format(L"%.0f %%", *e.health * 100), std::nullopt});
    // The rate while connected. The one without a connection stands in until that's known.
    const auto idle = e.idleConnected ? e.idleConnected : e.idleAway;
    rows.push_back({L"Idle",
                    idle ? format(L"%.1f %% an hour", *idle)
                         : format(L"Learning \u00b7 %.1f of %.0f hours", e.idleConnectedHours, battery::idleHoursNeeded),
                    std::nullopt});
    y = infoCard(p, y, rows) + 8;

    if (e.sessionsSeen > 0 || e.idleConnectedHours > 0 || e.idleAwayHours > 0) {
        button(p, next, p.rect(16, y, windowWidth - 32, 40), L"Delete battery data", card, stopRed, true, [] {
            if (MessageBoxW(app.window,
                            L"Delete what Puffy learned about this Peak's battery? This can't be undone. "
                            L"Sessions left goes back to the Peak's own estimate until Puffy has learned again.",
                            L"Delete battery data?", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK) {
                app.deleteBatteryData();
            }
        });
        y += 48;
    }
    return y + 8;
}

void paintSettings(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const auto& settings = s.settings;
    const int width = windowWidth - 32;
    const bool connected = s.connection == Connection::connected;
    const bool canChange = connected && !isHeating(s.state) && !v.busy;

    backButton(p, next, [] {
        page = Page::main;
        app.clearStatus();
    });
    const std::wstring peakName = !connected ? L"" : s.info.name.empty() ? L"Peak Pro" : widen(s.info.name);
    p.text(connected ? peakName + L" Settings" : std::wstring(L"Settings"), p.rect(72, 14, width - 56 - 92, 32), 20,
           primaryText, DT_LEFT, true);
    const auto update = updater.view().step;
    const bool hasUpdate = update == Updater::Step::available || update == Updater::Step::ready;
    rightLink(p, next, 16, hasUpdate ? L"Update \u203a" : L"Puffy \u203a", [] { page = Page::puffy; });
    if (!connected) {
        hideNameField();
        p.wrapped(L"Connect the Peak Pro to change its settings.", p.rect(16, 62, width, 40), 13, secondaryText, DT_LEFT);
        paintDeckGroup(p, next, 108);
        return;
    }

    if (!nameField) showNameField(widen(s.info.name), 16, 84, width - 96, limits::deviceNameBytes);
    p.text(L"NAME", p.rect(20, 62, 200, 20), 12, secondaryText, DT_LEFT, true);
    p.fill(p.rect(16, 84, width - 96, 40), card);
    const std::string name = nameFieldText();
    button(p, next, p.rect(16 + width - 88, 84, 88, 40), L"Rename", card, heat, canChange && nameField && name != s.info.name,
           [] {
               const auto chosen = nameFieldText();
               app.run([chosen](PeakPro& peak) { peak.rename(chosen); });
           });
    int y = 140;

    if (settings.stealth || settings.lanternOn || settings.brightness) {
        p.text(L"LIGHTS", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
        y += 24;
    }
    if (settings.stealth) {
        const bool on = *settings.stealth;
        toggleRow(p, next, y, L"Stealth", on, canChange,
                  [on] { app.run([on](PeakPro& peak) { peak.setStealth(!on); }); });
        y += 56;
    }
    if (settings.lanternOn) {
        const bool on = *settings.lanternOn;
        toggleRow(p, next, y, L"Lantern", on, canChange, [on] {
            const auto color = lanternPick;
            app.run([on, color](PeakPro& peak) {
                if (on) {
                    peak.lanternOff();
                } else {
                    peak.lanternOn(color);
                }
            });
        });
        const auto shown = lanternPick ? lanternPick : settings.lanternColor;
        const auto c = shown.value_or(LightColor{255, 255, 255});
        const RECT swatch = p.rect(16 + width - 10 - 72 - 8 - 72, y + 8, 72, 32);
        const bool isPressed = pressed && *pressed == next.size() && canChange;
        p.fill(swatch, isPressed ? cardPressed : card, 8);
        p.fill(p.rect(16 + width - 10 - 72 - 8 - 72 + 6, y + 16, 16, 16), RGB(c.red, c.green, c.blue), 16);
        p.text(L"Color", p.rect(16 + width - 10 - 72 - 8 - 72 + 26, y + 8, 46, 32), 13, canChange ? primaryText : disabledText);
        next.push_back({swatch, canChange ? std::function<void()>([on, shown] {
                                    const auto color = chooseColor(app.window, shown);
                                    if (!color) return;
                                    lanternPick = color;
                                    if (on) app.run([color](PeakPro& peak) { peak.lanternOn(color); });
                                })
                                          : nullptr});
        y += 56;
    }
    if (settings.brightness) {
        const float percent = std::round(*settings.brightness * 100);
        const auto change = [percent](float step) {
            const float level = std::clamp(std::round(percent / 5) * 5 + step, 15.0f, 100.0f) / 100;
            app.run([level](PeakPro& peak) { peak.setBrightness(level); });
        };
        stepperRow(p, next, y, L"Brightness", format(L"%.0f %%", percent), canChange,
                   {{L"\u2212", [change] { change(-5); }}, {L"+", [change] { change(5); }}});
        y += 64;
    }

    if (s.canLimitCharge || s.battery) {
        p.text(L"BATTERY", p.rect(20, y + 4, 200, 20), 12, secondaryText, DT_LEFT, true);
        y += 28;
    }
    if (s.canLimitCharge) {
        const float limit = std::round(s.chargeLimit.value_or(100));
        const auto change = [limit](float step) {
            const float wanted = std::clamp(std::round(limit / 5) * 5 + step, 50.0f, 100.0f);
            app.run([wanted](PeakPro& peak) { peak.setChargeLimit(wanted); });
        };
        stepperRow(p, next, y, L"Charge limit", limit >= 100 ? std::wstring(L"None") : format(L"%.0f %%", limit), canChange,
                   {{L"\u2212", [change] { change(-5); }}, {L"+", [change] { change(5); }}});
        y += 64;
    }
    if (s.battery) y = paintBatteryLearning(p, next, y, v);

    std::wstring note;
    if (isHeating(s.state)) note = L"Wait until the Peak Pro has stopped heating.";
    if (!v.status.empty()) note = v.status;
    if (!note.empty()) {
        p.wrapped(note, p.rect(16, y + 4, width, 40), 12, secondaryText);
        y += 44;
    }
    y = paintDeviceGroup(p, y + 8, s.info);
    paintDeckGroup(p, next, y);
}

NOTIFYICONDATAW trayIcon{};
std::wstring trayTip;
// Clicking the last notification opens the update.
bool hintIsUpdate = false;
bool trayHeating = false;

HICON loadIcon(int id, int size) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(id), IMAGE_ICON, size, size, 0));
}

HICON trayImage(bool heating) {
    static const HICON idle = loadIcon(2, GetSystemMetrics(SM_CXSMICON));
    static const HICON hot = loadIcon(3, GetSystemMetrics(SM_CXSMICON));
    return heating ? hot : idle;
}

void addTrayIcon(HWND window) {
    trayIcon = {};
    trayIcon.cbSize = sizeof(trayIcon);
    trayIcon.hWnd = window;
    trayIcon.uID = 1;
    trayIcon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    trayIcon.uCallbackMessage = WM_APP_TRAY;
    trayIcon.hIcon = trayImage(false);
    wcscpy_s(trayIcon.szTip, L"Puffy Companion");
    Shell_NotifyIconW(NIM_ADD, &trayIcon);
    trayTip = L"Puffy Companion";
    trayHeating = false;
}

void updateTrayIcon() {
    if (!trayIcon.hWnd) return;
    const auto v = app.view();
    const auto& s = v.snapshot;
    std::wstring tip = L"Puffy";
    const bool heating = s.connection == Connection::connected && isHeating(s.state);
    if (s.connection == Connection::connected) {
        if (!s.info.name.empty()) tip = widen(s.info.name);
        if (s.celsius) tip += L" · " + fahrenheit(*s.celsius);
        tip += L" · " + (heating && s.cleaningCelsius ? std::wstring(L"Cleaning") : stateText(s));
        if (s.battery) tip += format(L" · %.0f %%", *s.battery);
    } else {
        tip += s.connection == Connection::connecting ? L" · Connecting" : L" · No Peak";
    }
    tip = tip.substr(0, 127);
    if (tip == trayTip && heating == trayHeating) return;
    trayTip = tip;
    trayIcon.uFlags = NIF_TIP;
    if (heating != trayHeating) {
        trayHeating = heating;
        trayIcon.uFlags |= NIF_ICON;
        trayIcon.hIcon = trayImage(heating);
    }
    wcscpy_s(trayIcon.szTip, tip.c_str());
    Shell_NotifyIconW(NIM_MODIFY, &trayIcon);
}

void showTrayHint(const wchar_t* title, const wchar_t* text) {
    hintIsUpdate = false;
    trayIcon.uFlags = NIF_INFO;
    wcscpy_s(trayIcon.szInfoTitle, title);
    wcscpy_s(trayIcon.szInfo, text);
    trayIcon.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
    Shell_NotifyIconW(NIM_MODIFY, &trayIcon);
}

config::Parsed settingsFile;
std::optional<std::filesystem::file_time_type> settingsFileTime;

std::filesystem::path configPath() { return std::filesystem::path(ipc::dataFolder()) / L"config.ini"; }

void writeConfigIfMissing() {
    std::error_code ignored;
    if (std::filesystem::exists(configPath(), ignored)) return;
    std::filesystem::create_directories(configPath().parent_path(), ignored);
    std::ofstream(configPath()) << config::defaultText();
}

// A copy that runs without being installed can't replace itself, so it only says when there's an update.
config::Updates updateMode() {
    const auto mode = settingsFile.config.updates;
    return mode == config::Updates::automatic && !system::isInstalledCopy() ? config::Updates::notify : mode;
}

// Reads the config file again if it changed. Returns whether it did.
bool readConfig(bool always = false) {
    std::error_code missing;
    const auto written = std::filesystem::last_write_time(configPath(), missing);
    const auto time = missing ? std::nullopt : std::optional(written);
    if (!always && time == settingsFileTime) return false;
    std::string text;
    if (time) {
        std::ifstream file(configPath());
        // An editor may still be saving it. The next look tries again.
        if (!file) return false;
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    settingsFileTime = time;
    settingsFile = config::parse(text);
    app.configure(settingsFile.config);
    updater.configure(updateMode(), settingsFile.config.checkEvery);
    return true;
}

void editConfig() {
    writeConfigIfMissing();
    const auto opened = ShellExecuteW(app.window, L"open", configPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(opened) <= 32) {
        ShellExecuteW(app.window, L"open", L"notepad.exe", (L"\"" + configPath().wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    }
}

constexpr ULONGLONG quietBeforeUpdate = 5 * 60 * 1000;
bool quitting = false;
bool trayMenuOpen = false;
// Someone clicked Update now, so it installs as soon as it's downloaded.
bool installWhenReady = false;

// Installing closes Puffy, so never while the Peak heats or something is on its way to it or the phone.
bool canInstallUpdate() {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const auto receiving = receiver().view().step;
    const auto sending = sender().view().step;
    using Receive = ProfileReceiver::Step;
    using Send = ProfileSender::Step;
    return !isHeating(s.state) && !s.cleaningCelsius && !s.stopUnconfirmed && !v.busy &&
           (receiving == Receive::idle || receiving == Receive::done || receiving == Receive::failed) &&
           (sending == Send::idle || sending == Send::done || sending == Send::failed);
}

void installUpdate() {
    if (quitting || !canInstallUpdate()) return;
    const auto version = updater.view().version;
    const auto setup = updater.verifiedSetup();
    if (setup.empty()) return;
    // If it fails, this Puffy starts again and doesn't try the same version by itself.
    changeSettings([&](Saved& saved) { saved.updateTried = version; });
    std::wstring command = L"\"" + setup.wstring() + L"\" --update";
    if (IsWindowVisible(app.window)) command += L" --show";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(setup.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) return;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    quitting = true;
    DestroyWindow(app.window);
}

void updateNow() {
    const auto v = updater.view();
    if (!system::isInstalledCopy()) {
        const auto link = L"https://github.com/w2log/puffy/releases/tag/windows-v" + widen(v.version);
        ShellExecuteW(app.window, L"open", link.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (v.step == Updater::Step::ready) {
        installUpdate();
    } else {
        installWhenReady = true;
        updater.download();
    }
}

void followUpdates() {
    const auto v = updater.view();
    if (v.step == Updater::Step::ready) {
        if (installWhenReady) {
            // Only once: if it can't now, the button is still there.
            installWhenReady = false;
            installUpdate();
            return;
        }
        const bool isQuiet = !IsWindowVisible(app.window) && !trayMenuOpen && GetTickCount64() - lastActivity >= quietBeforeUpdate;
        if (isQuiet && updateMode() == config::Updates::automatic && canInstallUpdate() && loadSettings().updateTried != v.version) {
            installUpdate();
        }
    } else if (v.step == Updater::Step::available) {
        if (installWhenReady && !v.message.empty()) installWhenReady = false;
        if (installWhenReady || !canInstallUpdate() || updateMode() == config::Updates::off) return;
        const auto saved = loadSettings();
        if (saved.updateSeen == v.version || (updateMode() == config::Updates::automatic && saved.updateTried != v.version)) return;
        changeSettings([&](Saved& s) { s.updateSeen = v.version; });
        if (IsWindowVisible(app.window) && page == Page::puffy) return;
        showTrayHint((L"Puffy " + widen(v.version) + L" is available").c_str(), L"Click here to see it, or update later in Settings.");
        hintIsUpdate = true;
    } else if (v.step == Updater::Step::failed || v.step == Updater::Step::current) {
        installWhenReady = false;
    }
}

void paintPuffy(Painter& p, std::vector<Hit>& next) {
    using Step = Updater::Step;
    const int width = windowWidth - 32;
    const auto v = updater.view();
    const auto version = widen(v.version);
    const bool isInstalled = system::isInstalledCopy();
    const auto mode = settingsFile.config.updates;

    backButton(p, next, [] { openSettings(); });
    p.text(L"Puffy", p.rect(72, 14, width - 56, 32), 20, primaryText, DT_LEFT, true);

    p.text(L"UPDATES", p.rect(20, 62, 200, 20), 12, secondaryText, DT_LEFT, true);
    std::wstring status = L"Not checked yet";
    if (v.step == Step::checking) status = L"Checking\u2026";
    if (v.step == Step::current) status = L"Up to date";
    if (v.step == Step::available) status = version + L" is available";
    if (v.step == Step::downloading) status = L"Downloading " + version + L"\u2026";
    if (v.step == Step::ready) status = version + L" is ready";
    if (v.step == Step::failed) status = L"Couldn't check";
    const bool hasUpdate = v.step == Step::available || v.step == Step::ready;
    int y = infoCard(p, 86, {{L"Puffy Companion", PUFFY_VERSION_WIDE, std::nullopt},
                             {L"Status", status, hasUpdate ? std::optional(heat) : std::nullopt}}) + 8;
    if (hasUpdate) {
        const bool canUpdate = !isInstalled || canInstallUpdate();
        button(p, next, p.rect(16, y, width, 44), isInstalled ? L"Update and restart Puffy" : L"Open the download page", heat, background,
               canUpdate, [] { updateNow(); });
    } else {
        const bool isWorking = v.step == Step::checking || v.step == Step::downloading;
        button(p, next, p.rect(16, y, width, 44), L"Check for updates", card, primaryText, !isWorking, [] { updater.check(); });
    }
    y += 54;
    std::wstring note = v.message;
    if (note.empty() && isInstalled && hasUpdate && !canInstallUpdate()) {
        note = L"You can update once the Peak Pro has stopped heating and Puffy isn't busy.";
    }
    if (note.empty()) {
        if (mode == config::Updates::off) note = L"Puffy doesn't check by itself.";
        else if (mode == config::Updates::notify || !isInstalled) note = L"Puffy checks GitHub, and tells you when there's an update.";
        else note = L"Puffy checks GitHub, and updates itself when you haven't used it for a few minutes. Never while the Peak Pro heats.";
    }
    p.wrapped(note, p.rect(20, y, width - 8, 40), 12, secondaryText, DT_LEFT);
    y += 52;

    p.text(L"CONFIG FILE", p.rect(20, y, 200, 20), 12, secondaryText, DT_LEFT, true);
    y += 24;
    button(p, next, p.rect(16, y, width, 44), L"Edit config file", card, primaryText, true, [] { editConfig(); });
    y += 54;
    p.wrapped(L"Polling rates, updates, reconnecting and more. Save the file and Puffy uses it right away.",
              p.rect(20, y, width - 8, 36), 12, secondaryText, DT_LEFT);
    y += 40;
    const auto& problems = settingsFile.problems;
    constexpr size_t shown = 4;
    for (size_t i = 0; i < std::min(problems.size(), shown); ++i) {
        p.wrapped(widen(problems[i]), p.rect(20, y, width - 8, 34), 12, stopRed, DT_LEFT);
        y += 36;
    }
    if (problems.size() > shown) {
        p.text(format(L"And %d more. The defaults are used for these.", static_cast<int>(problems.size() - shown)),
               p.rect(20, y, width - 8, 18), 12, stopRed);
    } else if (!problems.empty()) {
        p.text(L"The default is used instead.", p.rect(20, y, width - 8, 18), 12, secondaryText);
    }
}

void showWindow(HWND window) {
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window);
}

void quit(HWND window) {
    const auto s = app.view().snapshot;
    if (s.connection == Connection::connected && isHeating(s.state)) {
        const int answer = MessageBoxW(window,
                                       L"The Peak Pro keeps heating until its own timer ends, and Stream Deck can't stop it "
                                       L"while Puffy is closed.",
                                       L"Quit while heating?", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
        if (answer != IDOK) return;
    }
    quitting = true;
    DestroyWindow(window);
}

void showTrayMenu(HWND window) {
    enum : UINT { open = 1, stop, startup, quitItem, updateItem };
    const auto s = app.view().snapshot;
    const bool heating = s.connection == Connection::connected && isHeating(s.state);
    HMENU menu = CreatePopupMenu();
    if (s.connection == Connection::connected) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, (s.info.name.empty() ? std::wstring(L"Peak Pro") : widen(s.info.name)).c_str());
        if (s.battery) {
            const bool charging = s.charge == ChargeState::charging || s.charge == ChargeState::toppingUp;
            const wchar_t* how = !charging ? L""
                                 : s.chargeSource == ChargeSource::usb       ? L", charging over USB"
                                 : s.chargeSource == ChargeSource::wireless  ? L", charging wirelessly"
                                 : s.chargeSource == ChargeSource::powerDock ? L", charging on the Power Dock"
                                                                             : L", charging";
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, format(L"Battery %.0f %%%s", *s.battery, how).c_str());
        }
    } else {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0,
                    s.connection == Connection::connecting ? L"Connecting to the Peak Pro…" : L"No Peak Pro connected");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, open, L"Open Puffy");
    if (heating) AppendMenuW(menu, MF_STRING, stop, L"Stop heating");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (system::startsWithWindows() ? MF_CHECKED : 0), startup, L"Start with Windows");
    if (const auto v = updater.view(); v.step == Updater::Step::available || v.step == Updater::Step::ready) {
        AppendMenuW(menu, MF_STRING, updateItem, (L"Update to " + widen(v.version) + L"\u2026").c_str());
    }
    AppendMenuW(menu, MF_STRING, quitItem, L"Quit Puffy");
    SetMenuDefaultItem(menu, open, FALSE);
    POINT point;
    GetCursorPos(&point);
    // Without this the menu won't close when clicking elsewhere.
    SetForegroundWindow(window);
    trayMenuOpen = true;
    const UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0, window, nullptr);
    trayMenuOpen = false;
    DestroyMenu(menu);
    switch (chosen) {
    case open: showWindow(window); break;
    case stop: app.stop(); break;
    case startup: system::setStartsWithWindows(!system::startsWithWindows(), system::exePath()); break;
    case updateItem:
        page = Page::puffy;
        InvalidateRect(window, nullptr, FALSE);
        showWindow(window);
        break;
    case quitItem: quit(window); break;
    }
}

void fitWindow(HWND window) {
    if (contentHeight <= 0 || IsIconic(window)) return;
    const UINT dpi = GetDpiForWindow(window);
    const int wanted = MulDiv(std::max(contentHeight + 20, 240), static_cast<int>(dpi), 96);
    RECT client;
    GetClientRect(window, &client);
    if (std::abs(client.bottom - wanted) <= 1) return;
    RECT frame{0, 0, client.right, wanted};
    AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE, 0, dpi);
    RECT now;
    GetWindowRect(window, &now);
    int top = now.top;
    const int height = frame.bottom - frame.top;
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
        if (top + height > monitor.rcWork.bottom) top = std::max(monitor.rcWork.top, monitor.rcWork.bottom - height);
    }
    SetWindowPos(window, nullptr, now.left, top, now.right - now.left, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (message == taskbarCreated) {
        // Explorer restarted, so the icon has to be added again.
        addTrayIcon(window);
        return 0;
    }
    switch (message) {
    case WM_APP_REFRESH:
        updateTrayIcon();
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_TIMER:
        if (wParam != watchTimer) break;
        if (readConfig()) InvalidateRect(window, nullptr, FALSE);
        if (IsWindowVisible(window) && !IsIconic(window)) app.noteUse();
        if (IsWindowVisible(window) || isHeating(app.view().snapshot.state)) noteActivity();
        followUpdates();
        return 0;
    case WM_APP_TRAY:
        noteActivity();
        if (LOWORD(lParam) == NIN_BALLOONUSERCLICK) {
            if (hintIsUpdate) page = Page::puffy;
            InvalidateRect(window, nullptr, FALSE);
            showWindow(window);
        } else if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == NIN_SELECT || LOWORD(lParam) == WM_LBUTTONDBLCLK) {
            showWindow(window);
        } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            showTrayMenu(window);
        }
        return 0;
    case WM_APP_SAVED:
        if (page == Page::editProfile) {
            page = Page::main;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        static HBRUSH cardBrush = CreateSolidBrush(card);
        static HBRUSH boxBrush = CreateSolidBrush(cardPressed);
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool isNumber = numberFieldOf(reinterpret_cast<HWND>(lParam)).has_value();
        const bool disabled = message == WM_CTLCOLORSTATIC;
        SetTextColor(dc, disabled ? secondaryText : primaryText);
        SetBkColor(dc, isNumber ? cardPressed : card);
        return reinterpret_cast<LRESULT>(isNumber ? boxBrush : cardBrush);
    }
    case WM_COMMAND:
        if (HIWORD(wParam) == EN_CHANGE) {
            if (const auto id = numberFieldOf(reinterpret_cast<HWND>(lParam))) typedNumber(*id, reinterpret_cast<HWND>(lParam));
            InvalidateRect(window, nullptr, FALSE);
        }
        if (HIWORD(wParam) == EN_KILLFOCUS) InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_APP_CLEANED:
        cleaningDoneNote = true;
        InvalidateRect(window, nullptr, FALSE);
        if (settingsFile.config.cleaningNotice && (!IsWindowVisible(window) || GetForegroundWindow() != window)) {
            showTrayHint(L"Cleaning is done", L"Let the chamber cool until it's just warm, then wipe it out with a dry cotton swab.");
        }
        return 0;
    case system::showMessage:
        showWindow(window);
        return 0;
    case system::setupMessage:
        page = Page::setup;
        InvalidateRect(window, nullptr, FALSE);
        showWindow(window);
        return 0;
    case system::quitMessage:
        // From the installer, which is updating this copy.
        quitting = true;
        DestroyWindow(window);
        return 0;
    case WM_CLOSE:
        // The Stream Deck plugin needs Puffy running, so closing only hides the window.
        if (quitting) return DefWindowProcW(window, message, wParam, lParam);
        if (settingsFile.config.closeQuits) {
            quit(window);
            return 0;
        }
        ShowWindow(window, SW_HIDE);
        if (!loadSettings().trayHintShown) {
            changeSettings([](Saved& saved) { saved.trayHintShown = true; });
            showTrayHint(L"Puffy is still running", L"It keeps Stream Deck working. Right-click the Puffy icon here to quit.");
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT client;
        GetClientRect(window, &client);
        HDC buffer = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
        const auto old = SelectObject(buffer, bitmap);
        paint(buffer, GetDpiForWindow(window), client);
        BitBlt(dc, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, old);
        DeleteObject(bitmap);
        DeleteDC(buffer);
        EndPaint(window, &ps);
        fitWindow(window);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        // A click outside a text box leaves it, so Escape and Backspace reach the window again.
        if (const HWND focus = GetFocus(); focus && focus != window && IsChild(window, focus)) SetFocus(window);
        pressed.reset();
        for (size_t i = 0; i < hits.size(); ++i) {
            if (PtInRect(&hits[i].rect, point) && hits[i].action) pressed = i;
        }
        if (pressed) SetCapture(window);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        ReleaseCapture();
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const auto index = pressed;
        pressed.reset();
        if (index && *index < hits.size() && PtInRect(&hits[*index].rect, point) && hits[*index].action) {
            const auto action = hits[*index].action;
            action();
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) app.stop();
        if (wParam == VK_BACK && page == Page::deck) {
            page = builderReturn;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        placeNameField();
        return 0;
    }
    case WM_DESTROY:
        trayIcon.uFlags = 0;
        Shell_NotifyIconW(NIM_DELETE, &trayIcon);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

}  // namespace

// Settings stay unless asked, so a reinstall picks up where it left off.
int uninstall() {
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Uninstall"}};
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pButtons = buttons;
    dialog.cButtons = 1;
    dialog.nDefaultButton = IDCANCEL;
    dialog.pszWindowTitle = system::appName;
    dialog.hInstance = GetModuleHandleW(nullptr);
    dialog.pszMainIcon = MAKEINTRESOURCEW(1);
    dialog.dwFlags |= TDF_USE_HICON_MAIN;
    dialog.hMainIcon = loadIcon(1, 32);
    dialog.pszMainInstruction = L"Uninstall Puffy Companion?";
    dialog.pszContent = L"This also removes the Puffy plugin from Stream Deck. Puffy keys left on your Stream Deck "
                        L"stay until you delete them there.";
    dialog.pszVerificationText = L"Also remove Puffy's settings and saved layouts";
    int choice = 0;
    BOOL removeData = FALSE;
    if (FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, &removeData)) || choice != IDOK) return 0;

    // Marked before the companion closes: the plugin notices when it loses the companion.
    system::removeStreamDeckPlugin();
    system::closeRunningCopy(10000);
    system::setStartsWithWindows(false, system::exePath());
    std::error_code ignored;
    std::filesystem::remove(system::startMenuShortcut(), ignored);
    system::unregisterUninstall();
    if (removeData) {
        const auto data = std::filesystem::path(ipc::dataFolder());
        for (const auto& entry : std::filesystem::directory_iterator(data, ignored)) {
            // The backups may hold a borrowed profile, and the marker finishes removing the plugin.
            const auto name = entry.path().filename();
            if (name != L"backups" && name != L"remove-plugin") std::filesystem::remove_all(entry.path(), ignored);
        }
    }
    std::filesystem::remove_all(std::filesystem::path(ipc::dataFolder()) / L"updates", ignored);
    // This exe can't delete itself while it runs, so a short-lived command does it after it exits.
    const auto folder = system::exePath().parent_path();
    if (system::isInstalledCopy()) {
        std::wstring command = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & rmdir /s /q \"" + folder.wstring() + L"\"";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                           &process)) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Gdiplus::GdiplusStartupInput gdiplusInput;
    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr);
    const std::wstring_view arguments = commandLine ? commandLine : L"";
    if (arguments.find(L"--uninstall") != std::wstring_view::npos) return uninstall();
    const bool startHidden = arguments.find(L"--background") != std::wstring_view::npos;
    const bool openSetup = arguments.find(L"--setup") != std::wstring_view::npos;

    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\PuffyCompanion");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        for (int i = 0; i < 20 && !system::runningWindow(); ++i) Sleep(100);
        if (HWND running = system::runningWindow(); running && !startHidden) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(running, openSetup ? system::setupMessage : system::showMessage, 0, 0);
        }
        return 0;
    }

    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.lpfnWndProc = windowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    windowClass.hIconSm = loadIcon(1, GetSystemMetrics(SM_CXSMICON));
    windowClass.lpszClassName = L"PuffyCompanion";
    RegisterClassExW(&windowClass);

    const UINT dpi = GetDpiForSystem();
    RECT frame{0, 0, MulDiv(windowWidth, static_cast<int>(dpi), 96), MulDiv(windowHeight, static_cast<int>(dpi), 96)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
    HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"Puffy Companion", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                  frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;

    const BOOL dark = TRUE;
    using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        if (auto set = reinterpret_cast<SetAttribute>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            set(window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
        }
    }

    app.window = window;
    // So the Stream Deck plugin can open the companion when a key is pressed.
    {
        std::error_code ignored;
        std::filesystem::create_directories(ipc::dataFolder(), ignored);
        std::ofstream(ipc::dataFolder() + L"\\companion.path") << winrt::to_string(system::exePath().wstring());
    }
    // Before anything connects, so the first session already uses them.
    writeConfigIfMissing();
    noteActivity();
    updater.skip(loadSettings().updateTried);
    readConfig(/*always=*/true);
    updater.start(std::filesystem::path(ipc::dataFolder()) / L"updates", [] {
        if (app.window) PostMessageW(app.window, WM_APP_REFRESH, 0, 0);
    });
    SetTimer(window, watchTimer, 2000, nullptr);
    pluginLink.start([](const PluginLink::Command& command) {
        noteActivity();
        if (command.type == "start" && limits::isSlot(command.slot)) app.start(command.slot);
        if (command.type == "stop") app.stop();
        if (command.type == "addHeat") app.addHeat();
        if (command.type == "addTime") app.addTime();
        if (command.type == "clean" && limits::allowsCleaningFahrenheit(command.fahrenheit)) {
            app.startCleaning(command.fahrenheit);
        }
        if (command.type == "select" && limits::isSlot(command.slot)) app.select(command.slot);
        if (command.type == "show" && app.window) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(app.window, system::showMessage, 0, 0);
        }
    });
    addTrayIcon(window);
    app.begin(arguments.find(L"--demo") != std::wstring_view::npos);
    if (openSetup || (!loadSettings().deckSetupDone && deckStatus() != DeckStatus::noStreamDeck)) {
        page = Page::setup;
    }
    if (!startHidden) ShowWindow(window, show);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    app.window = nullptr;
    updater.stop();
    pluginLink.stop();
    app.end();
    if (single) CloseHandle(single);
    return 0;
}
