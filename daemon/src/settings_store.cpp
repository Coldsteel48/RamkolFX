// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#include "settings_store.hpp"

#include <sstream>
#include <utility>

#include "ramkolfx/key_value_file.hpp"
#include "preset_store.hpp"
#include "ramkolfx/atomic_file.hpp"
#include "ramkolfx/xdg_paths.hpp"

namespace ramkolfx
{

namespace
{

// $XDG_CONFIG_HOME/ramkolfx, falling back to ~/.config/ramkolfx per the
// XDG base directory spec - unlike the control socket (XDG_RUNTIME_DIR,
// typically tmpfs), settings need to survive a reboot.
std::string DefaultSettingsPath()
{
    return RamkolfxConfigDir() + "/settings.conf";
}

std::string SpeakerKey(size_t Index, const char* Field)
{
    return "speaker." + std::to_string(Index) + "." + Field;
}

// Per-device modes are stored as `device_mode.count` plus
// `device_mode.<n>.device` / `.mode` pairs, like presets.conf's bindings:
// a device name used as a key could in principle contain '='.
std::string DeviceModeKey(size_t Index, const char* Field)
{
    return "device_mode." + std::to_string(Index) + "." + Field;
}

// A millisecond count; negative or out-of-range values read as Default
// (ClampAutoDetectTiming then brings it into range).
uint32 ReadMs(const KeyValueFile& File, const std::string& Key, uint32 Default)
{
    const long Value = File.GetLong(Key, -1);
    return Value >= 0 && Value <= 3600000 ? static_cast<uint32>(Value) : Default;
}

bool IsValidSpatialMode(long Value)
{
    return Value >= static_cast<long>(SpatialMode::Off) && Value <= static_cast<long>(SpatialMode::Advanced);
}

} // namespace

bool ApplyRememberedSpatialMode(std::map<std::string, SpatialMode>& Modes, const std::string& Device,
                                SpatialMode& InOutMode)
{
    if (!IsValidTargetName(Device))
    {
        return false;
    }
    const auto [It, bInserted] = Modes.try_emplace(Device, InOutMode);
    InOutMode = It->second;
    return bInserted;
}

SettingsStore::SettingsStore() : SettingsPath(DefaultSettingsPath())
{
}

SettingsStore::SettingsStore(std::string Path) : SettingsPath(std::move(Path))
{
}

std::optional<PersistedSettings> SettingsStore::Load() const
{
    const std::optional<KeyValueFile> File = KeyValueFile::Load(SettingsPath);
    if (!File)
    {
        return std::nullopt;
    }

    PersistedSettings Result;
    if (const long ModeValue = File->GetLong("mode", static_cast<long>(Result.Mode)); IsValidSpatialMode(ModeValue))
    {
        Result.Mode = static_cast<SpatialMode>(ModeValue);
    }
    Result.bNearFieldEnabled = File->GetBool("near_field", Result.bNearFieldEnabled);
    Result.OutputDeviceName = File->GetString("output_device", Result.OutputDeviceName);
    Result.ActiveHrtfDisplayName = File->GetString("hrtf_display_name", Result.ActiveHrtfDisplayName);
    for (size_t i = 0; i < SpeakerCount; ++i)
    {
        Result.SpeakerAzimuthDegrees[i] = File->GetFloat(SpeakerKey(i, "azimuth"), Result.SpeakerAzimuthDegrees[i]);
        Result.SpeakerDistanceMeters[i] =
            File->GetFloat(SpeakerKey(i, "distance"), Result.SpeakerDistanceMeters[i]);
        Result.SpeakerMuted[i] = File->GetBool(SpeakerKey(i, "muted"), Result.SpeakerMuted[i]);
    }
    ReadEqCurve(*File, "", Result.HwEqBands, Result.BassEnhancer);
    Result.ActivePresetName = File->GetString("eq_preset.active", Result.ActivePresetName);
    Result.bPresetModified = File->GetBool("eq_preset.modified", Result.bPresetModified);
    if (File->Has("eq_preset.active_builtin"))
    {
        Result.bActivePresetBuiltIn = File->GetBool("eq_preset.active_builtin", false);
    }

    const size_t DeviceModeCount = File->GetCount("device_mode.count");
    for (size_t i = 0; i < DeviceModeCount; ++i)
    {
        const std::string Device = File->GetString(DeviceModeKey(i, "device"), "");
        const long ModeValue = File->GetLong(DeviceModeKey(i, "mode"), -1);
        if (!Device.empty() && IsValidSpatialMode(ModeValue))
        {
            Result.DeviceSpatialModes[Device] = static_cast<SpatialMode>(ModeValue);
        }
    }
    if (const auto Device = InferenceDeviceFromKey(File->GetString("auto_detect.device", "")))
    {
        Result.AutoDetectDevice = *Device;
    }
    if (const auto Model = AutoDetectModelFromKey(File->GetString("auto_detect.model", "")))
    {
        Result.DetectModel = *Model;
    }
    // Clamped, so a hand-edited value can't stall or spin detection.
    const AutoDetectTiming Defaults;
    AutoDetectTiming Timing;
    Timing.CheckEveryMs = ReadMs(*File, "auto_detect.check_every_ms", Defaults.CheckEveryMs);
    Timing.SwitchAfterMs = ReadMs(*File, "auto_detect.switch_after_ms", Defaults.SwitchAfterMs);
    Timing.KeepAtLeastMs = ReadMs(*File, "auto_detect.keep_at_least_ms", Defaults.KeepAtLeastMs);
    Timing.CpuLimitPercent = File->GetFloat("auto_detect.cpu_limit_percent", Defaults.CpuLimitPercent);
    Result.DetectTiming = ClampAutoDetectTiming(Timing);
    if (const auto Priority = PlaybackPriorityFromKey(File->GetString("auto_switch.priority", "")))
    {
        Result.Priority = *Priority;
    }
    return Result;
}

void SettingsStore::Save(const PersistedSettings& InSettings) const
{
    std::ostringstream Out;
    Out << "mode=" << static_cast<int>(InSettings.Mode) << "\n";
    Out << "near_field=" << (InSettings.bNearFieldEnabled ? 1 : 0) << "\n";
    Out << "output_device=" << InSettings.OutputDeviceName << "\n";
    Out << "hrtf_display_name=" << InSettings.ActiveHrtfDisplayName << "\n";
    for (size_t i = 0; i < SpeakerCount; ++i)
    {
        Out << SpeakerKey(i, "azimuth") << "=" << InSettings.SpeakerAzimuthDegrees[i] << "\n";
        Out << SpeakerKey(i, "distance") << "=" << InSettings.SpeakerDistanceMeters[i] << "\n";
        Out << SpeakerKey(i, "muted") << "=" << (InSettings.SpeakerMuted[i] ? 1 : 0) << "\n";
    }
    WriteEqCurve(Out, "", InSettings.HwEqBands, InSettings.BassEnhancer);
    Out << "eq_preset.active=" << InSettings.ActivePresetName << "\n";
    Out << "eq_preset.modified=" << (InSettings.bPresetModified ? 1 : 0) << "\n";
    if (InSettings.bActivePresetBuiltIn)
    {
        Out << "eq_preset.active_builtin=" << (*InSettings.bActivePresetBuiltIn ? 1 : 0) << "\n";
    }
    Out << "device_mode.count=" << InSettings.DeviceSpatialModes.size() << "\n";
    size_t DeviceIndex = 0;
    for (const auto& [Device, DeviceMode] : InSettings.DeviceSpatialModes)
    {
        Out << DeviceModeKey(DeviceIndex, "device") << "=" << Device << "\n";
        Out << DeviceModeKey(DeviceIndex, "mode") << "=" << static_cast<int>(DeviceMode) << "\n";
        ++DeviceIndex;
    }
    if (const char* DeviceKey = InferenceDeviceKey(InSettings.AutoDetectDevice))
    {
        Out << "auto_detect.device=" << DeviceKey << "\n";
    }
    if (const char* ModelKey = AutoDetectModelKey(InSettings.DetectModel))
    {
        Out << "auto_detect.model=" << ModelKey << "\n";
    }
    Out << "auto_detect.check_every_ms=" << InSettings.DetectTiming.CheckEveryMs << "\n";
    Out << "auto_detect.switch_after_ms=" << InSettings.DetectTiming.SwitchAfterMs << "\n";
    Out << "auto_detect.keep_at_least_ms=" << InSettings.DetectTiming.KeepAtLeastMs << "\n";
    Out << "auto_detect.cpu_limit_percent=" << InSettings.DetectTiming.CpuLimitPercent << "\n";
    if (const char* PriorityKey = PlaybackPriorityKey(InSettings.Priority))
    {
        Out << "auto_switch.priority=" << PriorityKey << "\n";
    }
    WriteFileAtomically(SettingsPath, Out.str(), {.LogPrefix = "[ramkolfxd]"});
}

} // namespace ramkolfx
