// Puffy Companion: the window. Plain Win32 and GDI, drawn by hand, so there's nothing to install.
//
// The UI thread never talks to the device. Commands go to a worker thread, except Stop, which
// runs at once on its own thread and jumps the request queue.

#include "deck/layout.h"
#include "device/peak_pro.h"
#include "plugin_link.h"
#include "system.h"
#include "transport/ble_link.h"
#include "transport/simulated_peak.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <windowsx.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <shellapi.h>
#include <rpc.h>

#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>

using namespace puffy;
using namespace std::chrono_literals;
using Connection = PeakSnapshot::Connection;

namespace {

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

constexpr UINT WM_APP_REFRESH = WM_APP + 1;
constexpr UINT WM_APP_TRAY = WM_APP + 2;
constexpr UINT WM_APP_CLEANED = WM_APP + 3;
constexpr int windowWidth = 400;
constexpr int windowHeight = 700;

// MARK: Colors and text

constexpr COLORREF background = RGB(0, 0, 0);
constexpr COLORREF card = RGB(28, 28, 30);
constexpr COLORREF cardPressed = RGB(44, 44, 46);
constexpr COLORREF primaryText = RGB(255, 255, 255);
constexpr COLORREF secondaryText = RGB(152, 152, 157);
constexpr COLORREF disabledText = RGB(72, 72, 74);
constexpr COLORREF heat = RGB(255, 122, 26);
constexpr COLORREF stopRed = RGB(255, 69, 58);
constexpr COLORREF good = RGB(48, 209, 88);

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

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

// MARK: Settings file

std::filesystem::path settingsPath() {
    PWSTR folder = nullptr;
    std::filesystem::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder))) path = folder;
    CoTaskMemFree(folder);
    return path / L"Puffy" / L"companion.ini";
}

struct Saved {
    std::optional<uint64_t> address;
    bool demo = false;
    /// The first-run Stream Deck setup was finished or skipped.
    bool deckSetupDone = false;
    /// Closing the window has already explained the notification area once.
    bool trayHintShown = false;
    float cleaningFahrenheit = limits::cleaningDefaultFahrenheit;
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
    file << "cleaning=" << static_cast<int>(saved.cleaningFahrenheit) << "\n";
}

/// Changes one thing and keeps the rest.
template <class Change>
void changeSettings(Change&& change) {
    auto saved = loadSettings();
    change(saved);
    storeSettings(saved);
}

// MARK: Device session

/// The link has to outlive the device model that uses it.
struct Session {
    std::unique_ptr<Link> link;
    std::unique_ptr<PeakPro> peak;

    ~Session() { peak.reset(); }
};

PluginLink pluginLink;

class App {
public:
    HWND window = nullptr;

    void begin(bool demo) {
        worker_ = std::thread([this] { work(); });
        const auto saved = loadSettings();
        if (demo || saved.demo) {
            // Only the Demo button makes it the default.
            useDemo(/*remember=*/saved.demo);
        } else if (saved.address) {
            useDevice(*saved.address, "");
        }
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

    // MARK: Commands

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
                auto found = scanForPeaks(6s);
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
            snapshot_ = {};
            found_.clear();
        }
        enqueue([old] {
            if (old && old->peak) old->peak->disconnect();
        });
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

    /// Opens the Windows color picker, then sets the whole profile to that color.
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
        const auto current = profile->color.value_or(LightColor{255, 255, 255});
        static COLORREF custom[16] = {};
        CHOOSECOLORW choose{sizeof(choose)};
        choose.hwndOwner = window;
        choose.rgbResult = RGB(current.red, current.green, current.blue);
        choose.lpCustColors = custom;
        choose.Flags = CC_FULLOPEN | CC_RGBINIT;
        if (!ChooseColorW(&choose)) return;
        const LightColor color{GetRValue(choose.rgbResult), GetGValue(choose.rgbResult), GetBValue(choose.rgbResult)};
        // Keep the profile's effect, but a theme becomes a steady color.
        const auto animation = profile->light ? profile->light->animation : LightColor::Animation::steady;
        const auto layout = snapshot.info.lightLayout;
        run([slot, color, animation, layout](PeakPro& peak) {
            peak.setProfileLight(slot, ProfileLight(layout, color, animation));
        });
    }

    void addTime() {
        run([](PeakPro& peak) { peak.addTime(10); });
    }

    /// Not queued: a stop never waits behind other work.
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

    // MARK: State for drawing

    struct View {
        PeakSnapshot snapshot;
        std::wstring status;
        std::vector<DiscoveredPeak> found;
        bool scanning = false;
        bool hasDevice = false;
        bool busy = false;
    };

    View view() {
        std::lock_guard lock(mutex_);
        return {snapshot_, status_, found_, scanning_, session_ != nullptr, busy_};
    }

private:
    std::shared_ptr<Session> current() {
        std::lock_guard lock(mutex_);
        return session_ && session_->peak ? session_ : nullptr;
    }

    void replaceSession(std::function<std::shared_ptr<Session>()> make, const std::string& label) {
        std::shared_ptr<Session> old;
        {
            std::lock_guard lock(mutex_);
            old = std::move(session_);
            found_.clear();
            snapshot_ = {};
            wanted_ = true;
            status_ = L"Connecting to " + widen(label) + L"…";
        }
        enqueue([this, old, make] {
            if (old && old->peak) old->peak->disconnect();
            auto session = make();
            session->peak = std::make_unique<PeakPro>(*session->link);
            // Cleaning backs up profile 4 here, so a crash can't lose it.
            session->peak->setBackupFolder(std::filesystem::path(ipc::dataFolder()) / L"backups");
            session->peak->setObserver([this](const PeakSnapshot& snapshot) {
                bool busy = false;
                bool cleaned = false;
                {
                    std::lock_guard lock(mutex_);
                    cleaned = snapshot.cleaningsFinished > snapshot_.cleaningsFinished;
                    snapshot_ = snapshot;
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
            connectIfWanted();
        });
        refresh();
    }

    void run(std::function<void(PeakPro&)> command) {
        enqueue([this, command] {
            const auto session = current();
            if (!session) return;
            setBusy(true);
            try {
                command(*session->peak);
                setStatus(L"");
            } catch (const std::exception& error) {
                setStatus(widen(error.what()));
                pluginLink.sendError(error.what());
            }
            setBusy(false);
        });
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

    /// Runs queued work, and reconnects every few seconds after the link drops.
    void work() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock lock(queueMutex_);
                queueChanged_.wait_for(lock, 3s, [this] { return quit_ || !queue_.empty(); });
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

    std::mutex mutex_;
    std::shared_ptr<Session> session_;
    PeakSnapshot snapshot_;
    std::wstring status_;
    std::vector<DiscoveredPeak> found_;
    bool scanning_ = false;
    bool wanted_ = false;
    bool busy_ = false;

    std::thread worker_;
    std::mutex queueMutex_;
    std::condition_variable queueChanged_;
    std::deque<std::function<void()>> queue_;
    bool quit_ = false;
};

App app;

// MARK: Drawing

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
        for (auto& [size, font] : fonts_) DeleteObject(font);
    }

    int px(int logical) const { return MulDiv(logical, static_cast<int>(dpi_), 96); }

    RECT rect(int x, int y, int width, int height) const { return {px(x), px(y), px(x + width), px(y + height)}; }

    /// How far down anything was drawn, in logical pixels. The window grows or shrinks to fit it.
    int contentBottom() const { return MulDiv(bottom_, 96, static_cast<int>(dpi_)); }

    void fill(const RECT& r, COLORREF color, int radius = 12) {
        bottom_ = std::max(bottom_, static_cast<int>(r.bottom));
        HBRUSH brush = CreateSolidBrush(color);
        HPEN pen = CreatePen(PS_SOLID, 1, color);
        const auto oldBrush = SelectObject(dc_, brush);
        const auto oldPen = SelectObject(dc_, pen);
        RoundRect(dc_, r.left, r.top, r.right, r.bottom, px(radius), px(radius));
        SelectObject(dc_, oldBrush);
        SelectObject(dc_, oldPen);
        DeleteObject(brush);
        DeleteObject(pen);
    }

    void outline(const RECT& r, COLORREF color, int radius = 12) {
        bottom_ = std::max(bottom_, static_cast<int>(r.bottom));
        HPEN pen = CreatePen(PS_SOLID, px(2), color);
        const auto oldBrush = SelectObject(dc_, GetStockObject(NULL_BRUSH));
        const auto oldPen = SelectObject(dc_, pen);
        RoundRect(dc_, r.left, r.top, r.right, r.bottom, px(radius), px(radius));
        SelectObject(dc_, oldBrush);
        SelectObject(dc_, oldPen);
        DeleteObject(pen);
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

    void wrapped(const std::wstring& value, RECT r, int size, COLORREF color, UINT align = DT_CENTER) {
        SelectObject(dc_, font(size, false));
        SetTextColor(dc_, color);
        // Only as tall as the lines it takes.
        RECT measured = r;
        DrawTextW(dc_, value.c_str(), -1, &measured, align | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        bottom_ = std::max(bottom_, static_cast<int>(std::min(measured.bottom, r.bottom)));
        DrawTextW(dc_, value.c_str(), -1, &r, align | DT_WORDBREAK | DT_NOPREFIX);
    }

private:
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

// MARK: Stream Deck plugin

constexpr const char* pluginUuid = "dev.puffy.peak";

enum class DeckStatus { noStreamDeck, notInstalled, outdated, installed };

std::filesystem::path appData() {
    PWSTR folder = nullptr;
    std::filesystem::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &folder))) path = folder;
    CoTaskMemFree(folder);
    return path;
}

std::filesystem::path pluginBundle() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::filesystem::path(path).parent_path() / (std::string(pluginUuid) + ".streamDeckPlugin");
}

/// Checked at most every few seconds, since drawing happens often.
DeckStatus deckStatus() {
    static DeckStatus cached = DeckStatus::noStreamDeck;
    static ULONGLONG checked = 0;
    if (checked != 0 && GetTickCount64() - checked < 3000) return cached;
    checked = GetTickCount64();
    const auto root = appData() / L"Elgato" / L"StreamDeck";
    std::error_code error;
    if (!std::filesystem::exists(root / L"Plugins", error)) return cached = DeckStatus::noStreamDeck;
    std::ifstream file(root / L"Plugins" / (std::string(pluginUuid) + ".sdPlugin") / L"manifest.json");
    if (!file) return cached = DeckStatus::notInstalled;
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    winrt::Windows::Data::Json::JsonObject manifest{nullptr};
    if (!winrt::Windows::Data::Json::JsonObject::TryParse(winrt::to_hstring(text), manifest)) {
        return cached = DeckStatus::outdated;
    }
    const auto version = winrt::to_string(manifest.GetNamedString(L"Version", L""));
    return cached = version == PUFFY_PLUGIN_VERSION ? DeckStatus::installed : DeckStatus::outdated;
}

/// Stream Deck shows its own install prompt for the file.
void installPlugin() {
    system::cancelPluginRemoval();
    const auto bundle = pluginBundle();
    if (!std::filesystem::exists(bundle)) {
        MessageBoxW(app.window, (L"The plugin file is missing:\n" + bundle.wstring()).c_str(), L"Puffy Companion", MB_ICONWARNING);
        return;
    }
    ShellExecuteW(app.window, L"open", bundle.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// MARK: Layout builder

/// Shown under the temperature after a cleaning, until the next session starts.
bool cleaningDoneNote = false;

enum class Page { main, deck, setup, cleaning };
Page page = Page::main;
/// Where the layout builder's Back goes: the main screen, or the first-run setup.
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

/// The Stream Deck models in the user's own profiles, most used first.
std::vector<std::string> modelsInUse() {
    std::map<std::string, int> counts;
    std::error_code error;
    const auto root = appData() / L"Elgato" / L"StreamDeck" / L"ProfilesV3";
    for (const auto& entry : std::filesystem::directory_iterator(root, error)) {
        std::ifstream file(entry.path() / L"manifest.json");
        std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
        winrt::Windows::Data::Json::JsonObject manifest{nullptr};
        if (!winrt::Windows::Data::Json::JsonObject::TryParse(winrt::to_hstring(text), manifest)) continue;
        const auto model = winrt::to_string(manifest.GetNamedObject(L"Device", {}).GetNamedString(L"Model", L""));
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
    /// Devices to offer: the ones in use first, then the rest.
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
        // Several model codes share a name; offer each name once.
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

void paintDeck(Painter& p, std::vector<Hit>& next);
void paintSetup(Painter& p, std::vector<Hit>& next);
void paintCleaning(Painter& p, std::vector<Hit>& next);
int paintDeckRow(Painter& p, std::vector<Hit>& next, int y);
void paintDisconnected(Painter& p, std::vector<Hit>& next, const App::View& v);

/// The height the current screen needs, from the last paint.
int contentHeight = 0;

void paint(HDC dc, UINT dpi, const RECT& client) {
    Painter p(dc, dpi);
    // Recorded however the screen's drawing returns.
    struct Record {
        Painter& painter;
        ~Record() { contentHeight = painter.contentBottom(); }
    } record{p};
    HBRUSH black = CreateSolidBrush(background);
    FillRect(dc, &client, black);
    DeleteObject(black);

    std::vector<Hit> next;
    if (page != Page::main) {
        if (page == Page::deck) paintDeck(p, next);
        if (page == Page::setup) paintSetup(p, next);
        if (page == Page::cleaning) paintCleaning(p, next);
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

    // Header
    const std::wstring title = !s.info.name.empty() ? widen(s.info.name) : L"Puffy";
    p.text(title, p.rect(16, 14, 260, 30), 22, primaryText, DT_LEFT, true);
    if (connected && s.battery) {
        const bool charging = s.charge == ChargeState::charging || s.charge == ChargeState::toppingUp;
        p.text(format(L"%s%.0f %%", charging ? L"⚡ " : L"", *s.battery), p.rect(260, 14, 124, 30), 15,
               *s.battery < limits::minimumBattery ? stopRed : secondaryText, DT_RIGHT);
    }
    std::wstring connection = L"Not connected";
    COLORREF connectionColor = secondaryText;
    if (s.connection == Connection::connecting) connection = L"Connecting…";
    if (connected) {
        connection = L"Connected";
        if (s.info.firmware) connection += L" · firmware " + widen(firmwareLetters(*s.info.firmware));
        if (s.info.chamber != Chamber::unknown) connection += L" · " + widen(name(s.info.chamber)) + L" chamber";
        connectionColor = good;
    }
    p.dot(16, 52, 8, connectionColor);
    p.text(connection, p.rect(30, 44, width - 14, 24), 13, secondaryText);

    // Temperature
    const RECT temperatureCard = p.rect(16, 80, width, 150);
    p.fill(temperatureCard, card, 16);
    if (connected && s.celsius) {
        // Centered in the card; with a progress bar under it, the pair moves up to make room.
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
        // Connected, but the first reading hasn't come in.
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

    // Session controls
    const int third = (width - 16) / 3;
    if (heating) {
        // Cleaning has a fixed temperature.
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

    // Profiles
    p.text(L"PROFILES", p.rect(20, 322, 200, 20), 12, secondaryText, DT_LEFT, true);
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
            p.text(fahrenheit(profile->celsius) + format(L" · %.0f s", profile->seconds), p.rect(x + 14, y + 34, half - 26, 20),
                   13, secondaryText);
            // The profile's own colors: every zone, or a sample of a theme. Click to change.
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
        }
    }

    // Device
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
        const int columns = v.hasDevice ? 3 : 2;
        const int w = (width - 8 * (columns - 1)) / columns;
        button(p, next, p.rect(16, y, w, 40), v.scanning ? L"Looking…" : L"Find Peak", card, primaryText, !v.scanning,
               [] { app.scan(); });
        button(p, next, p.rect(16 + w + 8, y, w, 40), L"Demo", card, primaryText, true, [] { app.useDemo(); });
        if (v.hasDevice) {
            button(p, next, p.rect(16 + 2 * (w + 8), y, w, 40), L"Forget", card, secondaryText, !heating,
                   [] { app.forget(); });
        }
        y += 46;
    }
    y = paintDeckRow(p, next, y);
    if (!v.status.empty()) {
        RECT r = p.rect(16, y + 4, width, 56);
        p.wrapped(v.status, r, 13, secondaryText);
    }

    hits = std::move(next);
}

/// The layout builder: a picture of the Stream Deck, one click per key to change it.
void paintDeck(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const int width = windowWidth - 32;
    const auto& d = builder.device();

    button(p, next, p.rect(16, 14, 80, 32), L"‹ Back", card, primaryText, true, [] { page = builderReturn; });
    p.text(L"Stream Deck layout", p.rect(108, 14, width - 92, 32), 20, primaryText, DT_LEFT, true);

    // Device
    p.text(L"DEVICE", p.rect(20, 62, 200, 20), 12, secondaryText, DT_LEFT, true);
    const std::wstring deviceLabel = widen(d.name) + (builder.models.size() > 1 ? L"   ›" : L"");
    button(p, next, p.rect(16, 84, width, 40), deviceLabel, card, primaryText, builder.models.size() > 1,
           [] { builder.nextDevice(); });

    // Keys, drawn the shape of the device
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
                // Profile keys show the Peak's own name and colors when it's connected.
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

    // Dials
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

    // What each choice does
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
    const std::wstring note = !ready ? L"Add the Puffy plugin to Stream Deck first, from the main screen." : builder.note;
    if (!note.empty()) p.wrapped(note, p.rect(16, y, width, 40), 12, ready ? good : stopRed);
}

/// The Stream Deck row under the main screen. Returns where the next thing goes.
int paintDeckRow(Painter& p, std::vector<Hit>& next, int y) {
    const int width = windowWidth - 32;
    switch (deckStatus()) {
    case DeckStatus::noStreamDeck:
        break;
    case DeckStatus::notInstalled:
    case DeckStatus::outdated:
        button(p, next, p.rect(16, y, width, 40),
               deckStatus() == DeckStatus::outdated ? L"Update the Stream Deck plugin" : L"Add Puffy to Stream Deck", card,
               heat, true, [] { installPlugin(); });
        y += 46;
        break;
    case DeckStatus::installed: {
        const bool linked = pluginLink.isConnected();
        p.dot(20, y + 16, 8, linked ? good : secondaryText);
        p.text(linked ? L"Stream Deck connected" : L"Stream Deck plugin waiting",
               p.rect(34, y + 6, width - 160, 28), 13, secondaryText);
        button(p, next, p.rect(16 + width - 140, y + 2, 140, 36), L"Layout…", card, heat, true, [] {
            builder.open();
            builderReturn = Page::main;
            page = Page::deck;
        });
        y += 46;
        break;
    }
    }
    return y;
}

/// When no Peak is connected: only what it takes to connect one.
void paintDisconnected(Painter& p, std::vector<Hit>& next, const App::View& v) {
    const int width = windowWidth - 32;
    const bool connecting = v.snapshot.connection == Connection::connecting;
    p.text(L"Puffy", p.rect(16, 14, width, 30), 22, primaryText, DT_LEFT, true);

    // What's going on, and what to do about it.
    std::wstring heading = L"Connect your Peak Pro";
    std::wstring detail = L"Turn it on, close Puffco's app and Puffy on your phone, then find it here.";
    if (v.hasDevice) {
        heading = connecting ? L"Connecting…" : L"Looking for your Peak Pro";
        detail = L"Make sure it's on and nearby. It talks to one app at a time, so close Puffco's app and Puffy on "
                 L"your phone.";
    }
    int y = 64;
    p.fill(p.rect(16, y, width, 124), card, 16);
    p.text(heading, p.rect(32, y + 20, width - 32, 30), 20, primaryText, DT_CENTER, true);
    p.wrapped(detail, p.rect(40, y + 58, width - 48, 48), 13, secondaryText);
    y += 124;
    // The last error, unless it only repeats the heading.
    if (!v.status.empty() && v.status.rfind(L"Connecting", 0) != 0) {
        RECT r = p.rect(24, y + 10, width - 16, 40);
        p.wrapped(v.status, r, 12, secondaryText);
        y += 50;
    }

    // Peaks found nearby.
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
    button(p, next, p.rect(16, y, width, 52), find, heat, background, !v.scanning, [] { app.scan(); });
    y += 60;
    const int half = (width - 8) / 2;
    if (v.hasDevice) {
        button(p, next, p.rect(16, y, half, 40), L"Try the demo", card, primaryText, true, [] { app.useDemo(); });
        button(p, next, p.rect(24 + half, y, half, 40), L"Forget this Peak", card, secondaryText, true, [] { app.forget(); });
    } else {
        button(p, next, p.rect(16, y, width, 40), L"Try the demo", card, primaryText, true, [] { app.useDemo(); });
    }
    y += 56;
    paintDeckRow(p, next, y);
}

/// One step of the first-run setup: a card with a plain status dot, a title, an optional line under
/// it, and a button on the right. Everything lines up on the card's center.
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
        // The line under the title may take two lines.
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

/// The first time the companion opens on a PC with Stream Deck.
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
    p.text(L"You can do all of this later from the main screen.", p.rect(16, buttons + 54, width, 20), 12, secondaryText,
           DT_CENTER);
}

void paintCleaning(Painter& p, std::vector<Hit>& next) {
    const auto v = app.view();
    const auto& s = v.snapshot;
    const int width = windowWidth - 32;
    const bool connected = s.connection == Connection::connected;
    static float chosen = loadSettings().cleaningFahrenheit;

    button(p, next, p.rect(16, 14, 80, 32), L"‹ Back", card, primaryText, true, [] { page = Page::main; });
    p.text(L"Cleaning", p.rect(108, 14, width - 92, 32), 20, primaryText, DT_LEFT, true);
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

// MARK: Notification area

NOTIFYICONDATAW trayIcon{};
std::wstring trayTip;
bool trayHeating = false;

HICON loadIcon(int id, int size) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(id), IMAGE_ICON, size, size, 0));
}

void addTrayIcon(HWND window) {
    trayIcon = {};
    trayIcon.cbSize = sizeof(trayIcon);
    trayIcon.hWnd = window;
    trayIcon.uID = 1;
    trayIcon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    trayIcon.uCallbackMessage = WM_APP_TRAY;
    trayIcon.hIcon = loadIcon(2, GetSystemMetrics(SM_CXSMICON));
    wcscpy_s(trayIcon.szTip, L"Puffy Companion");
    Shell_NotifyIconW(NIM_ADD, &trayIcon);
    trayTip = L"Puffy Companion";
    trayHeating = false;
}

/// The tooltip follows the Peak, and the icon turns orange while it heats.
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
        trayIcon.hIcon = loadIcon(heating ? 3 : 2, GetSystemMetrics(SM_CXSMICON));
    }
    wcscpy_s(trayIcon.szTip, tip.c_str());
    Shell_NotifyIconW(NIM_MODIFY, &trayIcon);
}

void showTrayHint(const wchar_t* title, const wchar_t* text) {
    trayIcon.uFlags = NIF_INFO;
    wcscpy_s(trayIcon.szInfoTitle, title);
    wcscpy_s(trayIcon.szInfo, text);
    trayIcon.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
    Shell_NotifyIconW(NIM_MODIFY, &trayIcon);
}

void showWindow(HWND window) {
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window);
}

bool quitting = false;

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
    enum : UINT { open = 1, stop, startup, quitItem };
    const auto s = app.view().snapshot;
    const bool heating = s.connection == Connection::connected && isHeating(s.state);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, open, L"Open Puffy");
    if (heating) AppendMenuW(menu, MF_STRING, stop, L"Stop heating");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (system::startsWithWindows() ? MF_CHECKED : 0), startup, L"Start with Windows");
    AppendMenuW(menu, MF_STRING, quitItem, L"Quit Puffy");
    SetMenuDefaultItem(menu, open, FALSE);
    POINT point;
    GetCursorPos(&point);
    // Without this the menu won't close when clicking elsewhere.
    SetForegroundWindow(window);
    const UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
    switch (chosen) {
    case open: showWindow(window); break;
    case stop: app.stop(); break;
    case startup: system::setStartsWithWindows(!system::startsWithWindows(), system::exePath()); break;
    case quitItem: quit(window); break;
    }
}

// MARK: Window

/// Grows or shrinks the window to the screen it shows, keeping its top where it is unless the
/// bottom would leave the monitor.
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
    case WM_APP_TRAY:
        if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == NIN_SELECT || LOWORD(lParam) == WM_LBUTTONDBLCLK) {
            showWindow(window);
        } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            showTrayMenu(window);
        }
        return 0;
    case WM_APP_CLEANED:
        cleaningDoneNote = true;
        InvalidateRect(window, nullptr, FALSE);
        if (!IsWindowVisible(window) || GetForegroundWindow() != window) {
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
        // From the installer. It's updating this copy, so no questions.
        quitting = true;
        DestroyWindow(window);
        return 0;
    case WM_CLOSE:
        // The Stream Deck plugin needs Puffy running, so closing the window keeps it in the notification area.
        if (quitting) return DefWindowProcW(window, message, wParam, lParam);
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
        // Escape stops a session from the keyboard.
        if (wParam == VK_ESCAPE) app.stop();
        if (wParam == VK_BACK && page == Page::deck) {
            page = Page::main;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DESTROY:
        trayIcon.uFlags = 0;
        Shell_NotifyIconW(NIM_DELETE, &trayIcon);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

}  // namespace

// MARK: Uninstall

/// From Apps & features. Settings stay unless asked, so a reinstall picks up where it left off.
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

    // A profile still lent to cleaning is put back by the next connection, so keep its backup.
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
    const std::wstring_view arguments = commandLine ? commandLine : L"";
    if (arguments.find(L"--uninstall") != std::wstring_view::npos) return uninstall();
    const bool startHidden = arguments.find(L"--background") != std::wstring_view::npos;
    // Opens the Stream Deck setup again, even after it was finished once.
    const bool openSetup = arguments.find(L"--setup") != std::wstring_view::npos;

    // One copy at a time: a second launch shows the first one's window.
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
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
    HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"Puffy Companion", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                  frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;

    // Dark title bar, to match.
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
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::error_code ignored;
        std::filesystem::create_directories(ipc::dataFolder(), ignored);
        std::wofstream(ipc::dataFolder() + L"\\companion.path") << path;
    }
    pluginLink.start([](const PluginLink::Command& command) {
        if (command.type == "start" && limits::isSlot(command.slot)) app.start(command.slot);
        if (command.type == "stop") app.stop();
        if (command.type == "addHeat") app.addHeat();
        if (command.type == "addTime") app.addTime();
        // Only the temperatures the window offers.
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
    // The first time on a PC with Stream Deck, offer to set it up.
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
    pluginLink.stop();
    app.end();
    if (single) CloseHandle(single);
    return 0;
}
