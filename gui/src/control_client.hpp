// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#pragma once

#include <array>
#include <optional>
#include <vector>

#include "ramkolfx/protocol.hpp"
#include "ramkolfx/types.hpp"

namespace ramkolfx::gui
{

// Thin synchronous wrapper around the daemon's Unix control socket. Calls
// happen directly on the render thread: this is a local Unix socket with
// sub-millisecond RTT, so a short send/recv timeout is enough of a guard
// against a hung daemon without needing a background IO thread.
class ControlClient
{
public:
    // Attempts to (re)connect to the daemon's control socket. Returns
    // false (and leaves the client disconnected) if the daemon isn't
    // running or the socket doesn't exist yet.
    bool Connect();

    void Disconnect();

    bool IsConnected() const
    {
        return SocketFd >= 0;
    }

    // Each of these sends one request and waits for the matching
    // response. On any failure (send/recv error, timeout, malformed
    // reply, or an ErrorResponse from the daemon), the connection is
    // closed and nullopt is returned - the caller should treat this as
    // "disconnected" and let Connect() retry later.
    std::optional<Status> RequestStatus();
    std::optional<Status> SetSpatialMode(SpatialMode Mode);
    std::optional<Status> SetSpeakerAzimuth(uint8 SpeakerIndex, float AzimuthDegrees);
    std::optional<Status> SetSpeakerDistance(uint8 SpeakerIndex, float DistanceMeters);
    std::optional<Status> SetNearFieldEnabled(bool bEnabled);
    std::optional<Status> ResetSpeakerPositions();
    std::optional<Status> SetOutputDevice(const std::string& DeviceName);
    std::optional<Status> SetSpeakerMute(uint8 SpeakerIndex, bool bMuted);
    std::optional<Status> SetTestNoiseEnabled(bool bEnabled);
    std::optional<std::vector<AudioDeviceInfo>> RequestDevices();
    std::optional<std::vector<std::string>> RequestHrtfCatalog();
    std::optional<Status> SetHrtfFile(uint8 HrtfIndex);
    std::optional<Status> SetHwEqBand(uint8 BandIndex, const EqBand& Band);
    std::optional<std::array<EqBand, MaxEqBands>> RequestHwEqState();
    std::optional<Status> SetBassEnhancer(const BassEnhancerSettings& Settings);
    std::optional<BassEnhancerSettings> RequestBassEnhancerState();
    std::optional<std::vector<EqPresetInfo>> RequestEqPresetCatalog();
    std::optional<Status> ApplyEqPreset(const std::string& PresetName);
    std::optional<Status> SaveEqPreset(const std::string& PresetName);
    std::optional<Status> DeleteEqPreset(const std::string& PresetName);
    // Empty PresetName unbinds.
    std::optional<Status> BindDevicePreset(const std::string& DeviceName, const std::string& PresetName);
    std::optional<Status> BindAppPreset(const std::string& AppName, const std::string& PresetName);
    std::optional<std::vector<ContentStreamInfo>> RequestContentStreams();
    // Auto-detect (docs/content-detect-plan.md). BindDevicePreset /
    // BindAppPreset with an empty preset unbind Auto-detect too.
    std::optional<Status> BindDeviceAutoDetect(const std::string& DeviceName);
    std::optional<Status> BindAppAutoDetect(const std::string& AppName);
    // Empty PresetName = no switch for that class.
    std::optional<Status> BindDetectedClass(DetectedClass Class, const std::string& PresetName);
    std::optional<Status> SetAutoDetectDevice(InferenceDevice Device);
    std::optional<Status> SetAutoDetectModel(AutoDetectModel Model);
    std::optional<Status> SetAutoDetectTiming(const AutoDetectTiming& Timing);
    std::optional<Status> SetPlaybackPriority(PlaybackPriority Priority);
    std::optional<DetectionReport> RequestDetectedClasses();
    // Peak levels since the previous call (see protocol.hpp's
    // ChannelLevels). An older daemon that doesn't know this request
    // answers with an ErrorResponse: nullopt with the connection still up.
    std::optional<ChannelLevels> RequestChannelLevels();

private:
    struct RawResponse
    {
        Opcode MessageOpcode;
        std::vector<uint8> Payload;
    };

    // Sends a request and returns the response's opcode and raw payload
    // verbatim, without assuming what kind of response it is - shared by
    // SendStatusRequest() and RequestDevices(), which each decode it
    // differently.
    std::optional<RawResponse> SendRawRequest(const std::vector<uint8>& Request);

    // Sends Request and decodes the reply with Decode (one of protocol.hpp's
    // Decode*Response functions) if it carries ExpectedOpcode. nullopt on
    // no reply or a different opcode; a reply that fails to decode also
    // disconnects. Shared by every Request*/Set* call.
    template <typename DecodeFn>
    auto RequestDecoded(const std::vector<uint8>& Request, Opcode ExpectedOpcode, DecodeFn Decode)
        -> decltype(Decode(nullptr, uint16{}));

    // Sends a request and decodes a StatusResponse from the reply.
    std::optional<Status> SendStatusRequest(const std::vector<uint8>& Request);

    int SocketFd = -1;
};

} // namespace ramkolfx::gui
