// The companion's side of the Stream Deck link: the state it sends, and the pipe itself.

#include "check.h"
#include "ipc/pipe.h"
#include "plugin_link.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <thread>

using namespace puffy;
using namespace winrt::Windows::Data::Json;

namespace {

JsonObject parsed(const std::string& text) {
    static const bool started = [] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
        } catch (...) {
        }
        return true;
    }();
    (void)started;
    JsonObject object{nullptr};
    if (!JsonObject::TryParse(winrt::to_hstring(text), object)) check::fail(__FILE__, __LINE__, "not JSON: " + text);
    return object;
}

PeakSnapshot connectedSnapshot() {
    PeakSnapshot s;
    s.connection = PeakSnapshot::Connection::connected;
    s.state = PeakState::idle;
    s.celsius = 25.0f;
    s.battery = 85.0f;
    s.selectedSlot = 1;
    s.info.name = "Quote \" and \\ slash";
    HeatProfile profile;
    profile.slot = 1;
    profile.name = "MEDIUM";
    profile.celsius = temperature::celsius(505);
    profile.seconds = 25;
    profile.color = LightColor{255, 0, 128};
    s.profiles.push_back(profile);
    return s;
}

}  // namespace

TEST(pluginStateIsValidJson) {
    const auto o = parsed(stateJson(connectedSnapshot(), false));
    CHECK(o.GetNamedString(L"type") == L"state");
    CHECK(o.GetNamedString(L"connection") == L"connected");
    CHECK(o.GetNamedString(L"name") == L"Quote \" and \\ slash");
    CHECK(o.GetNamedBoolean(L"canStart"));
    CHECK(!o.GetNamedBoolean(L"heating"));
    CHECK_NEAR(o.GetNamedNumber(L"fahrenheit"), 77, 0.1);
    CHECK(o.GetNamedNumber(L"selected") == 1);
    CHECK(o.GetNamedValue(L"target").ValueType() == JsonValueType::Null);
    const auto profile = o.GetNamedArray(L"profiles").GetObjectAt(0);
    CHECK(profile.GetNamedString(L"name") == L"MEDIUM");
    CHECK_NEAR(profile.GetNamedNumber(L"fahrenheit"), 505, 0.1);
    CHECK(profile.GetNamedArray(L"colors").GetStringAt(0) == L"#ff0080");
}

TEST(pluginCannotStartWhileBusyOrHeating) {
    auto s = connectedSnapshot();
    CHECK(!parsed(stateJson(s, true)).GetNamedBoolean(L"canStart"));
    s.state = PeakState::preheating;
    const auto o = parsed(stateJson(s, false));
    CHECK(!o.GetNamedBoolean(L"canStart"));
    CHECK(o.GetNamedBoolean(L"heating"));
}

TEST(pluginSeesNoProfilesWhenDisconnected) {
    auto s = connectedSnapshot();
    s.connection = PeakSnapshot::Connection::disconnected;
    const auto o = parsed(stateJson(s, false));
    CHECK(o.GetNamedArray(L"profiles").Size() == 0);
    CHECK(!o.GetNamedBoolean(L"canStart"));
}

/// Never the companion's own pipe: a companion that's running would answer instead.
std::wstring testPipe() { return ipc::pipeName() + L"-test-" + std::to_wstring(GetCurrentProcessId()); }

TEST(pipeCarriesLinesBothWays) {
    HANDLE cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::unique_ptr<ipc::Channel> server;
    std::thread accepting([&] { server = ipc::acceptClient(cancel, testPipe()); });
    std::unique_ptr<ipc::Channel> client;
    for (int i = 0; i < 100 && !client; ++i) {
        client = ipc::connectToCompanion(testPipe());
        if (!client) Sleep(20);
    }
    accepting.join();
    CHECK(client != nullptr);
    CHECK(server != nullptr);

    CHECK(client->writeLine("{\"type\":\"stop\"}"));
    std::string line;
    CHECK(server->readLine(line, cancel));
    CHECK(line == "{\"type\":\"stop\"}");

    // Two lines in one write still arrive as two.
    CHECK(server->writeLine("one\ntwo"));
    CHECK(client->readLine(line, cancel));
    CHECK(line == "one");
    CHECK(client->readLine(line, cancel));
    CHECK(line == "two");

    // A closed companion ends the plugin's read.
    server.reset();
    CHECK(!client->readLine(line, cancel));
    CloseHandle(cancel);
}

TEST(pipeAcceptStopsWhenCancelled) {
    HANDLE cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::unique_ptr<ipc::Channel> server;
    std::thread accepting([&] { server = ipc::acceptClient(cancel, testPipe()); });
    Sleep(50);
    SetEvent(cancel);
    accepting.join();
    CHECK(server == nullptr);
    CloseHandle(cancel);
}
