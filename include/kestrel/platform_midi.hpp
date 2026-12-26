#pragma once

#include "kestrel/spsc_ring_buffer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace kestrel {

class SamplerSession;

enum class MidiDeviceErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    PortNotFound,
    OpenFailed,
    StartFailed,
    QuiescenceFailed,
};

struct MidiDeviceError final {
    MidiDeviceErrorCode code{MidiDeviceErrorCode::None};
    std::uint32_t platform_code{0U};
    std::string message;
};

struct MidiPortInfo final {
    std::uint32_t port_index{0U};
    std::string id;
    std::string name;
};

struct MidiInputTelemetry final {
    std::uint64_t messages_decoded{0U};
    std::uint64_t messages_enqueued{0U};
    std::uint64_t winmm_moredata_count{0U};
    std::uint64_t spsc_overflow_count{0U};
    std::uint64_t midi_driver_error_count{0U};
    std::uint64_t invalid_message_count{0U};
    std::uint64_t last_target_frame{0U};
    bool device_closed{false};
};

/// Portable C++20 MIDI input device abstraction (Phase 1: single selected port).
/// All enumeration, open, start, stop, close, and quiescence checks occur off-RT.
class IMidiInputDevice {
public:
    virtual ~IMidiInputDevice() = default;

    [[nodiscard]] virtual std::vector<MidiPortInfo> enumerate_ports() = 0;

    [[nodiscard]] virtual MidiDeviceError open(
        const std::string& port_id,
        LiveMidiEventQueue& event_queue) = 0;

    [[nodiscard]] virtual MidiDeviceError start() = 0;

    /// Stops, resets, and closes the MIDI device on the control thread and waits
    /// for all in-flight producer callbacks to quiesce.
    /// Returns true only if producer callback quiescence is confirmed.
    [[nodiscard]] virtual bool stop_and_quiesce() noexcept = 0;

    virtual void set_enqueues_enabled(bool enabled) noexcept = 0;

    /// Optionally binds an off-RT pointer to SamplerSession for absolute engine-frame
    /// calibration at start(). Must be called off-RT before start().
    virtual void set_engine_frame_source(const SamplerSession* session) noexcept {
        (void)session;
    }

    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    [[nodiscard]] virtual bool is_running() const noexcept = 0;
    [[nodiscard]] virtual bool is_producer_quiesced() const noexcept = 0;
    [[nodiscard]] virtual MidiInputTelemetry telemetry_snapshot() const noexcept = 0;
};

} // namespace kestrel
