#include "transfer/phone_link.h"

#include "transfer/transfer.h"
#include "transport/ble_link.h"
#include "transport/gatt.h"

#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>

#include <mutex>
#include <thread>

namespace puffy::transfer {

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace gatt;

namespace {

const guid service{serviceId};
const guid toPhoneService{toPhoneServiceId};
const guid request{requestId};
const guid reply{replyId};

BluetoothError lost(const char* message) { return BluetoothError(BluetoothError::Kind::disconnected, message); }

}  // namespace

std::optional<uint64_t> findPhone(std::chrono::milliseconds limit, const std::atomic<bool>& cancelled, Direction direction) {
    // Shared, because a handler can still be running after Stop. 0 until a phone is found.
    const auto found = std::make_shared<std::atomic<uint64_t>>(0);
    try {
        checkRadio();
        BluetoothLEAdvertisementWatcher watcher;
        watcher.ScanningMode(BluetoothLEScanningMode::Active);
        watcher.AdvertisementFilter().Advertisement().ServiceUuids().Append(direction == Direction::toPC ? service : toPhoneService);
        watcher.Received([found](const auto&, const BluetoothLEAdvertisementReceivedEventArgs& args) {
            uint64_t none = 0;
            found->compare_exchange_strong(none, args.BluetoothAddress());
        });
        watcher.Start();
        const auto end = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < end && !cancelled && *found == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        watcher.Stop();
    } catch (const hresult_error& error) {
        throw failed(error);
    }
    const uint64_t address = *found;
    return address != 0 ? std::optional(address) : std::nullopt;
}

struct PhoneLink::Impl : std::enable_shared_from_this<PhoneLink::Impl> {
    std::mutex mutex;
    PieceHandler onPiece;
    DropHandler onDrop;
    BluetoothLEDevice device{nullptr};
    GattSession session{nullptr};
    GattDeviceService transfer{nullptr};
    GattCharacteristic request{nullptr};
    GattCharacteristic reply{nullptr};
    event_token replyToken{};
    event_token statusToken{};

    void release() {
        std::lock_guard lock(mutex);
        onPiece = nullptr;
        onDrop = nullptr;
        try {
            if (reply && replyToken) reply.ValueChanged(replyToken);
            if (device && statusToken) device.ConnectionStatusChanged(statusToken);
        } catch (const hresult_error&) {
        }
        replyToken = {};
        statusToken = {};
        request = nullptr;
        reply = nullptr;
        if (transfer) transfer.Close();
        transfer = nullptr;
        if (session) session.Close();
        session = nullptr;
        if (device) device.Close();
        device = nullptr;
    }
};

PhoneLink::PhoneLink() : impl_(std::make_shared<Impl>()) {}

PhoneLink::~PhoneLink() { close(); }

void PhoneLink::open(uint64_t address, PieceHandler onPiece, DropHandler onDrop, Direction direction) {
    close();
    auto& d = *impl_;
    {
        std::lock_guard lock(d.mutex);
        d.onPiece = std::move(onPiece);
        d.onDrop = std::move(onDrop);
    }
    try {
        d.device = BluetoothLEDevice::FromBluetoothAddressAsync(address).get();
        if (!d.device) throw BluetoothError(BluetoothError::Kind::deviceNotFound, "The phone went out of range.");
        d.session = GattSession::FromDeviceIdAsync(d.device.BluetoothDeviceId()).get();
        if (d.session) d.session.MaintainConnection(true);
        const auto wanted = direction == Direction::toPC ? service : toPhoneService;
        const auto services = d.device.GetGattServicesForUuidAsync(wanted, BluetoothCacheMode::Uncached).get();
        if (services.Status() != GattCommunicationStatus::Success || services.Services().Size() == 0) {
            throw lost(direction == Direction::toPC ? "The phone stopped sending. Open Send to PC again."
                                                    : "The phone stopped waiting. Open Get from PC again.");
        }
        d.transfer = services.Services().GetAt(0);
        d.request = findCharacteristic(d.transfer, transfer::request);
        d.reply = findCharacteristic(d.transfer, transfer::reply);
        if (!d.request || !d.reply) throw lost("This phone's Puffy doesn't match. Update both apps.");

        const std::weak_ptr<Impl> weak = impl_;
        d.replyToken = d.reply.ValueChanged([weak](const auto&, const GattValueChangedEventArgs& args) {
            const auto self = weak.lock();
            if (!self) return;
            PieceHandler handler;
            {
                std::lock_guard lock(self->mutex);
                handler = self->onPiece;
            }
            if (handler) handler(toBytes(args.CharacteristicValue()));
        });
        const auto status = d.reply.WriteClientCharacteristicConfigurationDescriptorAsync(
            GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
        if (status != GattCommunicationStatus::Success) throw lost("Couldn't listen to the phone.");
        d.statusToken = d.device.ConnectionStatusChanged([weak](const BluetoothLEDevice& sender, const auto&) {
            const auto self = weak.lock();
            if (!self || sender.ConnectionStatus() != BluetoothConnectionStatus::Disconnected) return;
            DropHandler handler;
            {
                std::lock_guard lock(self->mutex);
                handler = self->onDrop;
            }
            if (handler) handler();
        });
    } catch (const hresult_error& error) {
        close();
        throw failed(error);
    } catch (...) {
        close();
        throw;
    }
}

void PhoneLink::send(const Bytes& message) {
    GattCharacteristic writer{nullptr};
    size_t packet = 20;
    {
        std::lock_guard lock(impl_->mutex);
        writer = impl_->request;
        // 3 bytes of each packet are the ATT header.
        if (impl_->session && impl_->session.MaxPduSize() > 23) packet = impl_->session.MaxPduSize() - 3;
    }
    if (!writer) throw lost("The phone isn't connected.");
    try {
        for (const auto& piece : fragments(message, packet)) {
            const auto result = writer.WriteValueWithResultAsync(toBuffer(piece), GattWriteOption::WriteWithResponse).get();
            if (result.Status() != GattCommunicationStatus::Success) throw lost("Sending to the phone failed.");
        }
    } catch (const hresult_error& error) {
        throw failed(error);
    }
}

void PhoneLink::close() { impl_->release(); }

}  // namespace puffy::transfer
