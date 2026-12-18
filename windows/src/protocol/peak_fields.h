#pragma once

#include "protocol/field.h"

/// Paths on the Peak Pro. Port of PuffyKit's PeakFields.swift.
/// Temperatures are °C, times are seconds.
namespace puffy::fields {

inline const auto apiVersion = integerField<uint32_t>("/p/sys/fw/api");
inline const auto firmware = integerField<uint32_t>("/p/sys/fw/ver");
inline const auto modelCode = integerField<uint32_t>("/p/sys/hw/mdcd");
inline const auto firmwareBuild = textField("/p/sys/fw/gith");
inline const auto serialNumber = textField("/p/sys/hw/ser");
/// Unix time.
inline const auto activated = integerField<uint32_t>("/u/sys/bday");
inline const auto name = textField("/u/sys/name");

inline const auto mode = modeField("/p/app/mc");
inline const auto state = integerField<uint8_t>("/p/app/stat/id");
inline const auto elapsed = floatField("/p/app/stat/elap");
inline const auto total = floatField("/p/app/stat/tott");
inline const auto temperature = floatField("/p/app/htr/temp");
inline const auto target = floatField("/p/app/htr/tcmd");
/// Changes the running session without touching the profile.
inline const auto sessionTarget = floatField("/p/app/thc/temp");
/// Added to the session target. A new value replaces the last one.
inline const auto temperatureBoost = floatField("/p/app/tmpo");
inline const auto timeBoost = floatField("/p/app/timo");
inline const auto chamber = integerField<uint8_t>("/p/htr/chmt");

inline const auto battery = floatField("/p/bat/soc");
inline const auto chargeState = integerField<uint8_t>("/p/bat/chg/stat");
inline const auto timeToFull = floatField("/p/bat/chg/etf");
/// Percent.
inline const auto chargeLimit = floatField("/u/bat/msoc");
inline const auto sessionsLeft = floatField("/p/app/info/drem");
inline const auto totalDabs = floatField("/p/app/odom/0/nc");

/// Unix time, or seconds since boot if the clock was never set.
inline const auto clock = integerField<uint32_t>("/p/sys/time");
/// Write an index to the selection, wait for the position to match, then read the entry.
inline const auto logBegin = integerField<uint32_t>("/p/logv/aud/begn");
inline const auto logEnd = integerField<uint32_t>("/p/logv/aud/end");
inline const auto logSelection = bytesField("/p/logv/aud/sel");
inline const auto logPosition = integerField<uint32_t>("/p/logv/aud/curr");
inline const auto logEntry = bytesField("/p/logv/aud/entr");

inline const auto selectedProfile = integerField<int8_t>("/p/app/hcs");
inline const auto readyProfile = floatField("/u/app/rdym/hc");
inline const auto stealth = integerField<uint8_t>("/u/app/ui/stlm");
inline const auto brightness = bytesField("/u/app/ui/lbrt");
inline const auto lantern = integerField<uint8_t>("/p/app/ltrn/cmd");
inline const auto lanternTime = floatField("/p/app/ltrn/time");
inline const auto lanternRemaining = floatField("/p/app/ltrn/remt");
/// Same path as `lanternColor`, but raw.
inline const auto lanternLight = bytesField("/p/app/ltrn/colr");
inline const auto lanternColor = colorField("/p/app/ltrn/colr");

inline std::string profilePath(int slot, const char* leaf) {
    return "/u/app/hc/" + std::to_string(slot) + "/" + leaf;
}

inline Field<std::string> profileName(int slot) { return textField(profilePath(slot, "name")); }
inline Field<float> profileTemperature(int slot) { return floatField(profilePath(slot, "temp")); }
inline Field<float> profileTime(int slot) { return floatField(profilePath(slot, "time")); }
inline Field<Bytes> profileLight(int slot) { return bytesField(profilePath(slot, "colr")); }
inline Field<float> profileVapor(int slot) { return floatField(profilePath(slot, "intn")); }
/// °F, unlike the profile's temperature.
inline Field<float> profileBoostHeat(int slot) { return floatField(profilePath(slot, "btmp")); }
inline Field<float> profileBoostTime(int slot) { return floatField(profilePath(slot, "btim")); }
/// Preheat and session lights, on firmware that has them.
inline std::vector<Field<Bytes>> profileStageLights(int slot) {
    return {bytesField(profilePath(slot, "phcl")), bytesField(profilePath(slot, "accl"))};
}

/// Lists 0-7 that 8-byte lights can refer to.
inline Field<Bytes> colorList(uint8_t index) { return bytesField("/u/app/led/ca/" + std::to_string(index)); }
inline Field<Bytes> offsetList(uint8_t index) { return bytesField("/u/app/led/oa/" + std::to_string(index)); }

}  // namespace puffy::fields
