// puffy-probe: tries the protocol port against a real Peak Pro. It only reads, it never heats.
//
//   puffy-probe scan [seconds]
//   puffy-probe info <address>

#include "protocol/peak_fields.h"
#include "transport/ble_link.h"
#include "transport/lorax_client.h"

#include <winrt/Windows.Foundation.h>

#include <cstdio>
#include <string>

using namespace puffy;

namespace {

int usage() {
    std::puts("usage: puffy-probe scan [seconds]\n       puffy-probe info <address>");
    return 2;
}

int scan(int seconds) {
    std::printf("Scanning for %d s. Wake the Peak Pro and keep it out of other apps.\n", seconds);
    const auto peaks = scanForPeaks(std::chrono::seconds(seconds));
    if (peaks.empty()) {
        std::puts("No Peak Pro found.");
        return 1;
    }
    for (const auto& peak : peaks) {
        std::printf("%s  %-20s %d dBm\n", formatAddress(peak.address).c_str(), peak.name.c_str(), peak.rssi);
    }
    return 0;
}

template <class T>
void show(const char* label, const std::optional<T>& value, auto&& format) {
    if (value) {
        std::printf("%-16s %s\n", label, format(*value).c_str());
    } else {
        std::printf("%-16s -\n", label);
    }
}

std::string fahrenheit(float celsius) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.0f °F", temperature::fahrenheit(celsius));
    return text;
}

int info(uint64_t address) {
    BleLink link(address, [](const char* step) { std::printf("… %s\n", step); });
    LoraxClient client(link, std::chrono::seconds(2), /*readOnly=*/true);
    client.connect();
    std::puts("Connected and unlocked.\n");

    show("Name", client.readIfAvailable(fields::name), [](auto& v) { return v; });
    show("Serial", client.readIfAvailable(fields::serialNumber), [](auto& v) { return v; });
    show("Firmware", client.readIfAvailable(fields::firmware), [](uint32_t v) {
        return firmwareLetters(v) + " (" + std::to_string(v) + ")";
    });
    show("Build", client.readIfAvailable(fields::firmwareBuild), [](auto& v) { return v; });
    show("Chamber", client.readIfAvailable(fields::chamber), [](uint8_t v) { return std::string(name(chamber(v))); });
    show("State", client.readIfAvailable(fields::state), [](uint8_t v) { return std::string(name(peakState(v))); });
    show("Bowl", client.readIfAvailable(fields::temperature), fahrenheit);
    show("Battery", client.readIfAvailable(fields::battery), [](float v) { return std::to_string(static_cast<int>(v)) + " %"; });
    show("Selected", client.readIfAvailable(fields::selectedProfile), [](int8_t v) { return std::to_string(v); });

    std::puts("\nProfiles");
    for (int slot = 0; slot < 4; ++slot) {
        const auto profileName = client.readIfAvailable(fields::profileName(slot));
        const auto celsius = client.readIfAvailable(fields::profileTemperature(slot));
        const auto seconds = client.readIfAvailable(fields::profileTime(slot));
        std::printf(
            "  %d  %-16s %8s %5s\n", slot, profileName.value_or("?").c_str(),
            celsius ? fahrenheit(*celsius).c_str() : "-",
            seconds ? (std::to_string(static_cast<int>(*seconds)) + " s").c_str() : "-");
    }
    client.disconnect();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    if (argc < 2) return usage();
    const std::string command = argv[1];
    try {
        if (command == "scan") return scan(argc > 2 ? std::max(1, std::atoi(argv[2])) : 8);
        if (command == "info" && argc > 2) {
            const auto address = parseAddress(argv[2]);
            if (!address) {
                std::fprintf(stderr, "Not a Bluetooth address: %s\n", argv[2]);
                return 2;
            }
            return info(*address);
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Error: %s\n", error.what());
        return 1;
    } catch (const winrt::hresult_error& error) {
        std::fprintf(stderr, "Error: %s\n", winrt::to_string(error.message()).c_str());
        return 1;
    }
    return usage();
}
