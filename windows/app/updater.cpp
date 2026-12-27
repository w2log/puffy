#include "updater.h"

#include "text.h"
#include "version.h"

#include <windows.h>
#include <winhttp.h>

#include <winrt/base.h>

#include <algorithm>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

using namespace puffy;
using namespace std::chrono_literals;

namespace {

constexpr const wchar_t* releasesUrl = L"https://api.github.com/repos/w2log/puffy/releases?per_page=50";
constexpr size_t largestAnswer = 8 * 1024 * 1024;
// Windows is busy enough right after signing in.
constexpr auto firstCheck = 30s;
constexpr auto retryAfter = 1h;

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Handle {
    HINTERNET value = nullptr;
    explicit Handle(HINTERNET h) : value(h) {}
    ~Handle() {
        if (value) WinHttpCloseHandle(value);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

// `take` gets each piece, and returns false to stop. WinHTTP follows GitHub's redirects, but never from
// https to http.
void get(const std::wstring& url, const std::function<bool(const char*, size_t)>& take) {
    const Failure unreachable("Puffy couldn't reach GitHub.");
    URL_COMPONENTS parts{sizeof(parts)};
    wchar_t host[256];
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) throw unreachable;

    // No version or PC details in here.
    const Handle session(WinHttpOpen(L"Puffy", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.value) throw unreachable;
    WinHttpSetTimeouts(session.value, 10'000, 10'000, 10'000, 20'000);
    const Handle connection(WinHttpConnect(session.value, host, parts.nPort, 0));
    if (!connection.value) throw unreachable;
    const Handle request(WinHttpOpenRequest(connection.value, L"GET", parts.lpszUrlPath, nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.value) throw unreachable;
    DWORD none = WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &none, sizeof(none));
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr)) {
        throw unreachable;
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) throw Failure("GitHub answered with error " + std::to_string(status) + ".");

    std::vector<char> buffer(64 * 1024);
    while (true) {
        DWORD read = 0;
        if (!WinHttpReadData(request.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) throw unreachable;
        if (read == 0) return;
        if (!take(buffer.data(), read)) throw Failure("The download stopped.");
    }
}

}  // namespace

struct Updater::Shared {
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::filesystem::path folder;
    std::function<void()> changed;
    View view;
    std::optional<update::Release> release;
    std::filesystem::path setup;
    std::string skipped;
    config::Updates mode = config::Updates::automatic;
    std::chrono::hours every{24};
    std::chrono::steady_clock::time_point lastCheck = std::chrono::steady_clock::now();
    std::chrono::seconds wait = firstCheck;
    bool wantsCheck = false;
    bool wantsDownload = false;
    bool quit = false;

    void set(Step step, const std::string& version = {}, std::wstring message = {}) {
        std::lock_guard lock(mutex);
        view = {step, version, std::move(message)};
        if (!quit) changed();
    }

    bool isQuitting() const {
        std::lock_guard lock(mutex);
        return quit;
    }
};

void Updater::start(std::filesystem::path folder, std::function<void()> changed) {
    if (!shared_) shared_ = std::make_shared<Shared>();
    shared_->folder = std::move(folder);
    shared_->changed = std::move(changed);
    std::thread([shared = shared_] { run(shared); }).detach();
}

void Updater::stop() {
    if (!shared_) return;
    {
        std::lock_guard lock(shared_->mutex);
        shared_->quit = true;
    }
    shared_->wake.notify_all();
}

void Updater::configure(config::Updates mode, std::chrono::hours every) {
    if (!shared_) shared_ = std::make_shared<Shared>();
    {
        std::lock_guard lock(shared_->mutex);
        shared_->mode = mode;
        shared_->every = every;
        // Turned to automatic after it was found.
        if (mode == config::Updates::automatic && shared_->view.step == Step::available &&
            shared_->view.version != shared_->skipped) {
            shared_->wantsDownload = true;
        }
    }
    shared_->wake.notify_all();
}

void Updater::skip(const std::string& version) {
    if (!shared_) shared_ = std::make_shared<Shared>();
    std::lock_guard lock(shared_->mutex);
    shared_->skipped = version;
}

void Updater::check() {
    {
        std::lock_guard lock(shared_->mutex);
        shared_->wantsCheck = true;
    }
    shared_->wake.notify_all();
}

void Updater::download() {
    {
        std::lock_guard lock(shared_->mutex);
        shared_->wantsDownload = true;
        shared_->view.message.clear();
    }
    shared_->wake.notify_all();
}

Updater::View Updater::view() const {
    std::lock_guard lock(shared_->mutex);
    return shared_->view;
}

std::filesystem::path Updater::verifiedSetup() {
    std::lock_guard lock(shared_->mutex);
    if (shared_->view.step != Step::ready || !shared_->release) return {};
    if (update::isIntact(shared_->setup, *shared_->release)) return shared_->setup;
    shared_->view = {Step::available, shared_->release->version, L"The download changed on this PC, so Puffy didn't use it."};
    return {};
}

void Updater::run(std::shared_ptr<Shared> shared) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    auto& s = *shared;
    // The setup that installed this version, or one that never got to run.
    std::error_code ignored;
    std::filesystem::remove_all(s.folder, ignored);

    while (true) {
        bool shouldCheck = false;
        bool shouldDownload = false;
        std::optional<update::Release> release;
        {
            std::unique_lock lock(s.mutex);
            const auto isDue = [&] {
                return s.mode != config::Updates::off && std::chrono::steady_clock::now() - s.lastCheck >= s.wait;
            };
            while (!s.quit && !s.wantsCheck && !s.wantsDownload && !isDue()) {
                // At most a minute, because time asleep doesn't count towards a longer wait.
                std::chrono::steady_clock::duration left = 1min;
                if (s.mode != config::Updates::off) left = std::min(left, s.lastCheck + s.wait - std::chrono::steady_clock::now());
                s.wake.wait_for(lock, left);
            }
            if (s.quit) return;
            shouldCheck = s.wantsCheck || isDue();
            shouldDownload = s.wantsDownload;
            s.wantsCheck = false;
            s.wantsDownload = false;
            release = s.release;
            // Already downloaded and waiting for a quiet moment. A later version can wait for the next start.
            if (s.view.step == Step::ready) {
                s.lastCheck = std::chrono::steady_clock::now();
                s.wait = s.every;
                continue;
            }
        }

        if (shouldCheck) {
            s.set(Step::checking);
            try {
                std::string answer;
                get(releasesUrl, [&](const char* data, size_t size) {
                    answer.append(data, size);
                    return answer.size() <= largestAnswer && !s.isQuitting();
                });
                release = update::newerRelease(answer, PUFFY_VERSION_TEXT);
                {
                    std::lock_guard lock(s.mutex);
                    s.release = release;
                    s.wait = s.every;
                    shouldDownload = shouldDownload || (release && s.mode == config::Updates::automatic && release->version != s.skipped);
                }
                if (release) {
                    s.set(Step::available, release->version);
                } else {
                    s.set(Step::current);
                }
            } catch (const std::exception& error) {
                s.set(Step::failed, {}, widen(error.what()));
                release.reset();
                std::lock_guard lock(s.mutex);
                s.release.reset();
                s.wait = std::min<std::chrono::seconds>(retryAfter, s.every);
            }
            std::lock_guard lock(s.mutex);
            s.lastCheck = std::chrono::steady_clock::now();
        }

        if (shouldDownload && release) {
            s.set(Step::downloading, release->version);
            try {
                std::filesystem::create_directories(s.folder);
                const auto path = s.folder / (L"PuffySetup-" + widen(release->version) + L".exe");
                {
                    std::ofstream file(path, std::ios::binary | std::ios::trunc);
                    uint64_t total = 0;
                    get(widen(release->url), [&](const char* data, size_t size) {
                        total += size;
                        file.write(data, static_cast<std::streamsize>(size));
                        return total <= release->size && file.good() && !s.isQuitting();
                    });
                }
                if (!update::isIntact(path, *release)) {
                    std::filesystem::remove(path, ignored);
                    throw Failure("The download didn't match GitHub's checksum, so Puffy deleted it.");
                }
                {
                    std::lock_guard lock(s.mutex);
                    s.setup = path;
                }
                s.set(Step::ready, release->version);
            } catch (const std::filesystem::filesystem_error&) {
                s.set(Step::available, release->version, L"Puffy couldn't save the download.");
            } catch (const std::exception& error) {
                s.set(Step::available, release->version, widen(error.what()));
            }
        }
    }
}
