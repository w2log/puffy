#include "transport/ble_link.h"

#include "transport/gatt.h"

#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Enumeration.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

namespace puffy {

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace winrt::Windows::Devices::Enumeration;
using namespace gatt;

namespace {

namespace uuid {
const guid lorax{"E276967F-EA8A-478A-A92E-D78F5DD15DD5"};
const guid version{"05434BCA-CC7F-4EF6-BBB3-B1C520B9800C"};
const guid command{"60133D5C-5727-4F2C-9697-D842C5292A3C"};
const guid reply{"8DC5EC05-8F7D-45AD-99DB-3FBDE65DBD9C"};
const guid event{"43312CD1-7D34-46CE-A7D3-0A98FD9B4CB8"};
// Firmware older than AB.
const guid legacy{"06CAF9C0-74D3-454F-9BE9-E30CD999C17A"};
const guid update{"1D14D6EE-FD63-4FA1-BFA4-8F47B42119F0"};
// Protected, so reading it triggers pairing.
const guid updateVersion{"0D77CC11-4AC1-49F2-BFA9-CD96AC7A92F8"};
}  // namespace uuid

constexpr uint16_t puffcoCompany = 3075;

std::string lowercase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool isPeak(const BluetoothLEAdvertisement& advertisement, const std::string& name) {
    for (const auto& service : advertisement.ServiceUuids()) {
        if (service == uuid::lorax || service == uuid::legacy) return true;
    }
    for (const auto& data : advertisement.ManufacturerData()) {
        if (data.CompanyId() == puffcoCompany) return true;
    }
    const auto lower = lowercase(name);
    return lower.rfind("peak", 0) == 0 || lower.rfind("puffco", 0) == 0;
}

}  // namespace

BluetoothError::BluetoothError(Kind kind, std::string message) : std::runtime_error(std::move(message)), kind(kind) {}

std::string formatAddress(uint64_t address) {
    char text[18];
    std::snprintf(
        text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", static_cast<unsigned>((address >> 40) & 0xff),
        static_cast<unsigned>((address >> 32) & 0xff), static_cast<unsigned>((address >> 24) & 0xff),
        static_cast<unsigned>((address >> 16) & 0xff), static_cast<unsigned>((address >> 8) & 0xff),
        static_cast<unsigned>(address & 0xff));
    return text;
}

std::optional<uint64_t> parseAddress(std::string_view text) {
    uint64_t address = 0;
    int digits = 0;
    for (char c : text) {
        if (c == ':' || c == '-') continue;
        const int value = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                          : std::isxdigit(static_cast<unsigned char>(c))
                              ? std::tolower(static_cast<unsigned char>(c)) - 'a' + 10
                              : -1;
        if (value < 0) return std::nullopt;
        address = address << 4 | static_cast<uint64_t>(value);
        ++digits;
    }
    if (digits != 12) return std::nullopt;
    return address;
}

namespace {

struct Found {
    std::mutex mutex;
    std::map<uint64_t, DiscoveredPeak> peaks;
};

void listen(const std::shared_ptr<Found>& found, std::chrono::milliseconds duration) {
    BluetoothLEAdvertisementWatcher watcher;
    watcher.ScanningMode(BluetoothLEScanningMode::Active);
    // Shared, because a handler can still be running after Stop.
    watcher.Received([found](const auto&, const BluetoothLEAdvertisementReceivedEventArgs& args) {
        const auto name = to_string(args.Advertisement().LocalName());
        std::lock_guard lock(found->mutex);
        // The name often comes in a separate scan response, which doesn't list the services.
        if (auto known = found->peaks.find(args.BluetoothAddress()); known != found->peaks.end()) {
            if (!name.empty()) known->second.name = name;
            known->second.rssi = args.RawSignalStrengthInDBm();
            return;
        }
        if (!isPeak(args.Advertisement(), name)) return;
        found->peaks[args.BluetoothAddress()] = {args.BluetoothAddress(), name, args.RawSignalStrengthInDBm()};
    });
    watcher.Start();
    std::this_thread::sleep_for(duration);
    watcher.Stop();
}

bool hasPeakService(const BluetoothLEDevice& device) {
    bool found = false;
    for (const auto& id : {uuid::lorax, uuid::legacy}) {
        const auto result = device.GetGattServicesForUuidAsync(id, BluetoothCacheMode::Cached).get();
        if (result.Status() != GattCommunicationStatus::Success) continue;
        for (const auto& service : result.Services()) {
            found = true;
            service.Close();
        }
    }
    return found;
}

// A connected Peak stops advertising, so the watcher never sees it. Windows still knows it; look it
// up by service in Windows' cache, which doesn't open a connection.
void addKnownPeaks(Found& found, const hstring& selector) {
    for (const auto& info : DeviceInformation::FindAllAsync(selector).get()) {
        try {
            const auto device = BluetoothLEDevice::FromIdAsync(info.Id()).get();
            if (!device) continue;
            const auto address = device.BluetoothAddress();
            const bool isOne = hasPeakService(device);
            const auto name = to_string(device.Name());
            device.Close();
            std::lock_guard lock(found.mutex);
            if (isOne) found.peaks.try_emplace(address, DiscoveredPeak{address, name, 0});
        } catch (const hresult_error&) {
        }
    }
}

}  // namespace

std::vector<DiscoveredPeak> scanForPeaks(std::chrono::milliseconds duration) {
    const auto found = std::make_shared<Found>();
    try {
        checkRadio();
        listen(found, duration);
    } catch (const hresult_error& error) {
        throw failed(error);
    }
    for (const auto& selector : {BluetoothLEDevice::GetDeviceSelectorFromPairingState(true),
                                 BluetoothLEDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected)}) {
        try {
            addKnownPeaks(*found, selector);
        } catch (const hresult_error&) {
        }
    }

    std::vector<DiscoveredPeak> peaks;
    std::lock_guard lock(found->mutex);
    for (auto& [address, peak] : found->peaks) {
        if (peak.name.empty()) peak.name = "Peak Pro";
        peaks.push_back(peak);
    }
    return peaks;
}

struct BleLink::Impl : std::enable_shared_from_this<BleLink::Impl> {
    uint64_t address;
    StepHandler onStep;

    std::mutex mutex;
    ReplyHandler onReply;
    DropHandler onDrop;

    BluetoothLEDevice device{nullptr};
    GattSession session{nullptr};
    GattDeviceService lorax{nullptr};
    GattDeviceService update{nullptr};
    GattCharacteristic command{nullptr};
    GattCharacteristic reply{nullptr};
    GattCharacteristic event{nullptr};
    event_token replyToken{};
    event_token statusToken{};

    void step(const char* name) {
        if (onStep) onStep(name);
    }

    void connectAndPair();
    void pair();
    void subscribe();
    void dropped();
    void release();
};

BleLink::BleLink(uint64_t address, StepHandler onStep) : impl_(std::make_shared<Impl>()) {
    impl_->address = address;
    impl_->onStep = std::move(onStep);
}

BleLink::~BleLink() { close(); }

void BleLink::open(ReplyHandler onReply, DropHandler onDrop) {
    close();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->onReply = std::move(onReply);
        impl_->onDrop = std::move(onDrop);
    }
    try {
        checkRadio();
        impl_->connectAndPair();
    } catch (const hresult_error& error) {
        close();
        throw failed(error);
    } catch (...) {
        close();
        throw;
    }
}

void BleLink::send(const Bytes& frame) {
    GattCharacteristic command{nullptr};
    uint16_t maxPdu = 0;
    {
        std::lock_guard lock(impl_->mutex);
        command = impl_->command;
        if (impl_->session) maxPdu = impl_->session.MaxPduSize();
    }
    if (!command) throw BluetoothError(BluetoothError::Kind::disconnected, "The Peak Pro isn't connected.");
    // 3 bytes of each packet are the ATT header.
    if (maxPdu > 3 && frame.size() > static_cast<size_t>(maxPdu - 3)) {
        throw BluetoothError(BluetoothError::Kind::messageTooLong, "The message doesn't fit in one packet.");
    }
    try {
        const auto status = command.WriteValueAsync(toBuffer(frame), GattWriteOption::WriteWithoutResponse).get();
        if (status != GattCommunicationStatus::Success) {
            throw BluetoothError(BluetoothError::Kind::disconnected, "Sending to the Peak Pro failed.");
        }
    } catch (const hresult_error& error) {
        throw failed(error);
    }
}

void BleLink::close() {
    impl_->release();
}

void BleLink::Impl::connectAndPair() {
    step("connecting");
    device = BluetoothLEDevice::FromBluetoothAddressAsync(address).get();
    if (!device) throw BluetoothError(BluetoothError::Kind::deviceNotFound, "No Peak Pro with that address.");
    session = GattSession::FromDeviceIdAsync(device.BluetoothDeviceId()).get();
    if (session) session.MaintainConnection(true);

    step("finding services");
    const auto services = device.GetGattServicesAsync(BluetoothCacheMode::Uncached).get();
    if (services.Status() == GattCommunicationStatus::Unreachable) {
        throw BluetoothError(
            BluetoothError::Kind::deviceNotFound, "The Peak Pro is out of range or asleep. Press its button.");
    }
    if (services.Status() != GattCommunicationStatus::Success) {
        throw BluetoothError(BluetoothError::Kind::disconnected, "Couldn't read the Peak Pro's services.");
    }
    bool hasLegacy = false;
    for (const auto& service : services.Services()) {
        if (service.Uuid() == uuid::lorax) lorax = service;
        if (service.Uuid() == uuid::update) update = service;
        if (service.Uuid() == uuid::legacy) hasLegacy = true;
    }
    if (!lorax) {
        throw hasLegacy ? BluetoothError(BluetoothError::Kind::firmwareTooOld,
                                         "This Peak Pro's firmware is too old. Update it with Puffco's app.")
                        : BluetoothError(BluetoothError::Kind::notAPeakPro, "This device isn't a Peak Pro.");
    }
    command = findCharacteristic(lorax, uuid::command);
    reply = findCharacteristic(lorax, uuid::reply);
    event = findCharacteristic(lorax, uuid::event);
    if (!command || !reply) throw BluetoothError(BluetoothError::Kind::notAPeakPro, "This device isn't a Peak Pro.");

    step("pairing");
    pair();

    step("subscribing");
    // Puffco's app reads the version before subscribing.
    if (auto version = findCharacteristic(lorax, uuid::version)) version.ReadValueAsync(BluetoothCacheMode::Uncached).get();
    subscribe();
}

// Without pairing, the Peak Pro accepts commands but never replies.
void BleLink::Impl::pair() {
    const auto pairing = device.DeviceInformation().Pairing();
    if (!pairing.IsPaired()) {
        const auto custom = pairing.Custom();
        // Just Works pairing. Anything that asks for a code is left to Windows Settings.
        const auto token = custom.PairingRequested([](const auto&, const DevicePairingRequestedEventArgs& args) {
            if (args.PairingKind() == DevicePairingKinds::ConfirmOnly) args.Accept();
        });
        const auto result = custom.PairAsync(DevicePairingKinds::ConfirmOnly, DevicePairingProtectionLevel::Encryption).get();
        custom.PairingRequested(token);
        const auto status = result.Status();
        if (status != DevicePairingResultStatus::Paired && status != DevicePairingResultStatus::AlreadyPaired) {
            throw BluetoothError(
                BluetoothError::Kind::pairingRefused,
                "The Peak Pro didn't pair. Put it in pairing mode, or pair it in Windows Settings > Bluetooth.");
        }
    }
    if (!update) return;
    const auto protectedValue = findCharacteristic(update, uuid::updateVersion);
    if (!protectedValue) return;
    for (int attempt = 1; attempt <= 4; ++attempt) {
        const auto result = protectedValue.ReadValueAsync(BluetoothCacheMode::Uncached).get();
        if (result.Status() == GattCommunicationStatus::Success) return;
        if (result.Status() != GattCommunicationStatus::ProtocolError) break;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    throw BluetoothError(
        BluetoothError::Kind::pairingRefused,
        "The pairing with this Peak Pro is out of date. Remove it in Windows Settings > Bluetooth and try again.");
}

void BleLink::Impl::subscribe() {
    const std::weak_ptr<Impl> weak = weak_from_this();
    replyToken = reply.ValueChanged([weak](const auto&, const GattValueChangedEventArgs& args) {
        const auto self = weak.lock();
        if (!self) return;
        const auto bytes = toBytes(args.CharacteristicValue());
        ReplyHandler handler;
        {
            std::lock_guard lock(self->mutex);
            handler = self->onReply;
        }
        if (handler) handler(bytes);
    });
    const auto status = reply.WriteClientCharacteristicConfigurationDescriptorAsync(
        GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
    if (status != GattCommunicationStatus::Success) {
        throw BluetoothError(BluetoothError::Kind::disconnected, "Couldn't subscribe to the Peak Pro's replies.");
    }
    // Not every firmware has events.
    if (event) {
        try {
            event.WriteClientCharacteristicConfigurationDescriptorAsync(
                GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
        } catch (const hresult_error&) {
        }
    }
    statusToken = device.ConnectionStatusChanged([weak](const BluetoothLEDevice& sender, const auto&) {
        const auto self = weak.lock();
        if (!self) return;
        if (sender.ConnectionStatus() == BluetoothConnectionStatus::Disconnected) self->dropped();
    });
}

void BleLink::Impl::dropped() {
    DropHandler handler;
    {
        std::lock_guard lock(mutex);
        handler = onDrop;
    }
    if (handler) handler();
}

void BleLink::Impl::release() {
    std::lock_guard lock(mutex);
    onReply = nullptr;
    onDrop = nullptr;
    try {
        if (reply && replyToken) reply.ValueChanged(replyToken);
        if (device && statusToken) device.ConnectionStatusChanged(statusToken);
    } catch (const hresult_error&) {
    }
    replyToken = {};
    statusToken = {};
    command = nullptr;
    reply = nullptr;
    event = nullptr;
    if (lorax) lorax.Close();
    if (update) update.Close();
    lorax = nullptr;
    update = nullptr;
    if (session) session.Close();
    session = nullptr;
    if (device) device.Close();
    device = nullptr;
}

}  // namespace puffy
