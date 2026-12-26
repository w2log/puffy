#include "plugin_link.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <cmath>
#include <cstdio>

namespace puffy {

using namespace winrt::Windows::Data::Json;

namespace {

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                out += escaped;
            } else {
                out += c;
            }
        }
    }
    return out + "\"";
}

std::string number(const std::optional<float>& value) {
    if (!value || !std::isfinite(*value)) return "null";
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f", *value);
    return text;
}

std::string hexColor(const LightColor& color) {
    char text[16];
    std::snprintf(text, sizeof(text), "\"#%02x%02x%02x\"", color.red, color.green, color.blue);
    return text;
}

std::optional<float> fahrenheit(const std::optional<float>& celsius) {
    if (!celsius) return std::nullopt;
    return temperature::fahrenheit(*celsius);
}

const char* connectionName(PeakSnapshot::Connection connection) {
    switch (connection) {
    case PeakSnapshot::Connection::connected: return "connected";
    case PeakSnapshot::Connection::connecting: return "connecting";
    default: return "disconnected";
    }
}

const char* faultName(PeakSnapshot::Fault fault) {
    switch (fault) {
    case PeakSnapshot::Fault::tooHot: return "\"tooHot\"";
    case PeakSnapshot::Fault::lostReadings: return "\"lostReadings\"";
    case PeakSnapshot::Fault::cleaningNotFollowed: return "\"cleaningNotFollowed\"";
    default: return "null";
    }
}

std::string profileColors(const HeatProfile& profile) {
    std::vector<LightColor> colors;
    if (profile.light) {
        for (const auto zone : zones(profile.light->layout)) colors.push_back((*profile.light)[zone]);
    } else if (profile.pattern) {
        const auto size = static_cast<double>(profile.pattern->colors.size());
        for (int i = 0; i < 6; ++i) colors.push_back(profile.pattern->colorAt(i * size / 6));
    } else if (profile.color) {
        colors.push_back(*profile.color);
    }
    std::string out = "[";
    for (size_t i = 0; i < colors.size(); ++i) out += (i ? "," : "") + hexColor(colors[i]);
    return out + "]";
}

const char* chargeName(ChargeState charge) {
    switch (charge) {
    case ChargeState::charging: return "charging";
    case ChargeState::toppingUp: return "toppingUp";
    case ChargeState::full: return "full";
    case ChargeState::pausedForTemperature: return "paused";
    case ChargeState::notCharging: return "notCharging";
    default: return "";
    }
}

}  // namespace

std::string stateJson(const PeakSnapshot& s, bool busy) {
    const bool connected = s.connection == PeakSnapshot::Connection::connected;
    std::string json = "{\"type\":\"state\"";
    json += ",\"connection\":\"" + std::string(connectionName(s.connection)) + "\"";
    json += ",\"name\":" + quoted(s.info.name);
    json += ",\"state\":" + quoted(connected ? name(s.state) : "");
    json += ",\"heating\":" + std::string(connected && isHeating(s.state) ? "true" : "false");
    json += ",\"active\":" + std::string(connected && s.state == PeakState::active ? "true" : "false");
    json += ",\"canStart\":" + std::string(connected && canStartHeating(s.state) && !busy ? "true" : "false");
    json += ",\"busy\":" + std::string(busy ? "true" : "false");
    json += ",\"fahrenheit\":" + number(fahrenheit(s.celsius));
    json += ",\"target\":" + number(fahrenheit(s.targetCelsius));
    json += ",\"elapsed\":" + number(s.elapsed);
    json += ",\"total\":" + number(s.total);
    json += ",\"battery\":" + number(s.battery);
    json += ",\"charge\":" + quoted(connected ? chargeName(s.charge) : "");
    json += ",\"timeToFull\":" + number(connected ? s.timeToFull : std::optional<float>{});
    json += ",\"sessionsLeft\":" + (connected && s.sessionsLeft ? std::to_string(*s.sessionsLeft) : std::string("null"));
    json += ",\"selected\":" + (s.selectedSlot ? std::to_string(*s.selectedSlot) : std::string("null"));
    json += ",\"fault\":" + std::string(faultName(s.fault));
    json += ",\"stopUnconfirmed\":" + std::string(s.stopUnconfirmed ? "true" : "false");
    json += ",\"cleaning\":" + std::string(connected && s.cleaningCelsius ? "true" : "false");
    json += ",\"cleaningsFinished\":" + std::to_string(s.cleaningsFinished);
    json += ",\"profiles\":[";
    bool first = true;
    for (const auto& profile : connected ? s.profiles : std::vector<HeatProfile>{}) {
        if (!first) json += ",";
        first = false;
        json += "{\"slot\":" + std::to_string(profile.slot);
        json += ",\"name\":" + quoted(profile.name);
        json += ",\"fahrenheit\":" + number(temperature::fahrenheit(profile.celsius));
        json += ",\"seconds\":" + number(profile.seconds);
        json += ",\"colors\":" + profileColors(profile) + "}";
    }
    return json + "]}";
}

PluginLink::~PluginLink() { stop(); }

void PluginLink::start(CommandHandler onCommand) {
    onCommand_ = std::move(onCommand);
    cancel_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { serve(); });
}

void PluginLink::stop() {
    if (!cancel_) return;
    SetEvent(cancel_);
    if (thread_.joinable()) thread_.join();
    CloseHandle(cancel_);
    cancel_ = nullptr;
}

bool PluginLink::isConnected() {
    std::lock_guard lock(mutex_);
    return channel_ != nullptr;
}

void PluginLink::sendState(const PeakSnapshot& snapshot, bool busy) {
    const auto line = stateJson(snapshot, busy);
    {
        std::lock_guard lock(mutex_);
        if (line == lastState_) return;
        lastState_ = line;
    }
    send(line);
}

void PluginLink::sendError(const std::string& message) {
    send("{\"type\":\"error\",\"message\":" + quoted(message) + "}");
}

void PluginLink::send(const std::string& line) {
    std::shared_ptr<ipc::Channel> channel;
    {
        std::lock_guard lock(mutex_);
        channel = channel_;
    }
    if (channel) channel->writeLine(line);
}

void PluginLink::handle(const std::string& line) {
    JsonObject message{nullptr};
    if (!JsonObject::TryParse(winrt::to_hstring(line), message)) return;
    Command command;
    command.type = winrt::to_string(message.GetNamedString(L"type", L""));
    if (command.type == "devices") {
        DeckInfo info;
        info.known = true;
        info.streamDeckVersion = winrt::to_string(message.GetNamedString(L"streamDeck", L""));
        info.pluginVersion = winrt::to_string(message.GetNamedString(L"plugin", L""));
        for (const auto& value : message.GetNamedArray(L"devices", JsonArray())) {
            if (value.ValueType() != JsonValueType::Object) continue;
            info.devices.push_back(winrt::to_string(value.GetObject().GetNamedString(L"name", L"Stream Deck")));
        }
        {
            std::lock_guard lock(mutex_);
            deckInfo_ = std::move(info);
        }
    } else {
        command.slot = static_cast<int>(message.GetNamedNumber(L"slot", -1));
        command.fahrenheit = static_cast<float>(message.GetNamedNumber(L"fahrenheit", 0));
    }
    if (onCommand_) onCommand_(command);
}

void PluginLink::serve() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    while (WaitForSingleObject(cancel_, 0) != WAIT_OBJECT_0) {
        std::shared_ptr<ipc::Channel> channel = ipc::acceptClient(cancel_);
        if (!channel) {
            // Cancelled, or the pipe couldn't be made. Don't spin.
            if (WaitForSingleObject(cancel_, 1000) == WAIT_OBJECT_0) return;
            continue;
        }
        std::string state;
        {
            std::lock_guard lock(mutex_);
            channel_ = channel;
            state = lastState_;
        }
        if (!state.empty()) channel->writeLine(state);
        std::string line;
        while (channel->readLine(line, cancel_)) {
            try {
                handle(line);
            } catch (const winrt::hresult_error&) {
                // A field of the wrong type. Skip the message.
            }
        }
        std::lock_guard lock(mutex_);
        channel_.reset();
        deckInfo_ = {};
    }
}

PluginLink::DeckInfo PluginLink::deckInfo() {
    std::lock_guard lock(mutex_);
    return deckInfo_;
}

}  // namespace puffy
