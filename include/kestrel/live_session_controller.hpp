#pragma once

#include "kestrel/platform_audio.hpp"
#include "kestrel/platform_midi.hpp"
#include "kestrel/sampler_session.hpp"
#include "kestrel/spsc_ring_buffer.hpp"

#include <cstdint>
#include <string>

namespace kestrel {

enum class LiveControllerErrorCode : std::uint8_t {
    None = 0,
    InvalidState,
    AudioOpenFailed,
    AudioStartFailed,
    AudioStopFailed,
    MidiOpenFailed,
    MidiStartFailed,
    QuiescenceFailed,
    QueueResetFailed,
    RollbackFailed,
};

struct LiveControllerError final {
    LiveControllerErrorCode code{LiveControllerErrorCode::None};
    std::string message;
    std::int32_t platform_code{0};

    [[nodiscard]] bool ok() const noexcept {
        return code == LiveControllerErrorCode::None;
    }
};

/// Off-RT coordinator enforcing R4 startup, shutdown, and quiescence-verified
/// SPSC source restart ordering across IAudioOutputDevice, IMidiInputDevice,
/// SamplerSession, and LiveMidiEventQueue.
class LiveSessionController final {
public:
    LiveSessionController(
        IAudioOutputDevice& audio_device,
        IMidiInputDevice& midi_device,
        SamplerSession& session,
        LiveMidiEventQueue& event_queue) noexcept;

    ~LiveSessionController() noexcept;

    LiveSessionController(const LiveSessionController&) = delete;
    LiveSessionController& operator=(const LiveSessionController&) = delete;
    LiveSessionController(LiveSessionController&&) = delete;
    LiveSessionController& operator=(LiveSessionController&&) = delete;

    /// Normal startup: opens/starts audio consumer first, then opens/starts MIDI input,
    /// then enables MIDI event production. Rolls back cleanly on failure.
    [[nodiscard]] LiveControllerError start(const LiveHostConfig& config);

    /// Normal shutdown: disables MIDI enqueues, stops/closes/quiesces MIDI callbacks,
    /// stops/joins/quiesces audio consumer, and closes audio resources only when quiescent.
    [[nodiscard]] LiveControllerError stop() noexcept;

    /// Off-RT 12-step SPSC source restart lifecycle (e.g. on UINT64_MAX exhaustion).
    /// Never resets queue indices or storage unless both producer and consumer
    /// quiescence are confirmed. Rolls back with source disabled on failure.
    [[nodiscard]] LiveControllerError restart_midi_source(const LiveHostConfig& config);

    [[nodiscard]] bool is_running() const noexcept {
        return running_;
    }

private:
    IAudioOutputDevice& audio_;
    IMidiInputDevice& midi_;
    SamplerSession& session_;
    LiveMidiEventQueue& queue_;
    bool running_{false};
};

} // namespace kestrel
