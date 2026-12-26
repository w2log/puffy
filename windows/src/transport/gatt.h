#pragma once

#include "protocol/bytes.h"
#include "transport/ble_link.h"

#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>

namespace puffy::gatt {

inline Bytes toBytes(const winrt::Windows::Storage::Streams::IBuffer& buffer) {
    Bytes out(buffer.Length());
    winrt::Windows::Storage::Streams::DataReader::FromBuffer(buffer).ReadBytes(out);
    return out;
}

inline winrt::Windows::Storage::Streams::IBuffer toBuffer(const Bytes& bytes) {
    winrt::Windows::Storage::Streams::DataWriter writer;
    writer.WriteBytes(winrt::array_view<const uint8_t>(bytes.data(), bytes.data() + bytes.size()));
    return writer.DetachBuffer();
}

// hresult_error isn't a std::exception, so callers would miss it.
inline BluetoothError failed(const winrt::hresult_error& error) {
    return BluetoothError(BluetoothError::Kind::disconnected, winrt::to_string(error.message()));
}

inline void checkRadio() {
    using namespace winrt::Windows::Devices;
    const auto adapter = Bluetooth::BluetoothAdapter::GetDefaultAsync().get();
    if (!adapter || !adapter.IsLowEnergySupported()) {
        throw BluetoothError(BluetoothError::Kind::unavailable, "This PC has no Bluetooth LE adapter.");
    }
    if (const auto radio = adapter.GetRadioAsync().get(); radio && radio.State() != Radios::RadioState::On) {
        throw BluetoothError(BluetoothError::Kind::poweredOff, "Bluetooth is turned off.");
    }
}

inline winrt::Windows::Devices::Bluetooth::GenericAttributeProfile::GattCharacteristic findCharacteristic(
    const winrt::Windows::Devices::Bluetooth::GenericAttributeProfile::GattDeviceService& service, const winrt::guid& id) {
    using namespace winrt::Windows::Devices::Bluetooth;
    const auto result = service.GetCharacteristicsForUuidAsync(id, BluetoothCacheMode::Uncached).get();
    if (result.Status() != GenericAttributeProfile::GattCommunicationStatus::Success || result.Characteristics().Size() == 0) {
        return nullptr;
    }
    return result.Characteristics().GetAt(0);
}

}  // namespace puffy::gatt
