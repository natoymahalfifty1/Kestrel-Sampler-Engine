#include "kestrel/live_session_controller.hpp"

namespace kestrel {

LiveSessionController::LiveSessionController(
    IAudioOutputDevice& audio_device,
    IMidiInputDevice& midi_device,
    SamplerSession& session,
    LiveMidiEventQueue& event_queue) noexcept
    : audio_(audio_device),
      midi_(midi_device),
      session_(session),
      queue_(event_queue) {}

LiveSessionController::~LiveSessionController() noexcept {
    (void)stop();
}

LiveControllerError LiveSessionController::start(const LiveHostConfig& config) {
    if (running_) {
        return LiveControllerError{
            LiveControllerErrorCode::InvalidState,
            "LiveSessionController is already running"};
    }

    midi_.set_enqueues_enabled(false);
    midi_.set_engine_frame_source(&session_);

    const AudioDeviceError audio_open_err = audio_.open(config, session_, queue_);
    if (audio_open_err.code != AudioDeviceErrorCode::None) {
        if (audio_.is_consumer_quiesced()) {
            audio_.close();
        }
        return LiveControllerError{
            LiveControllerErrorCode::AudioOpenFailed,
            audio_open_err.message,
            audio_open_err.platform_code};
    }

    const AudioDeviceError audio_start_err = audio_.start();
    if (audio_start_err.code != AudioDeviceErrorCode::None) {
        const bool stopped = audio_.stop_and_quiesce();
        if (audio_.is_consumer_quiesced()) {
            audio_.close();
        }
        if (!stopped || !audio_.is_consumer_quiesced()) {
            return LiveControllerError{
                LiveControllerErrorCode::RollbackFailed,
                "Audio start failed and consumer quiescence failed during rollback"};
        }
        return LiveControllerError{
            LiveControllerErrorCode::AudioStartFailed,
            audio_start_err.message,
            audio_start_err.platform_code};
    }

    if (!config.midi_port_id.empty()) {
        const MidiDeviceError midi_open_err = midi_.open(config.midi_port_id, queue_);
        if (midi_open_err.code != MidiDeviceErrorCode::None) {
            const bool midi_stopped = midi_.stop_and_quiesce();
            const bool audio_stopped = audio_.stop_and_quiesce();
            if (audio_.is_consumer_quiesced()) {
                audio_.close();
            }
            if (!midi_stopped || !audio_stopped ||
                !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
                return LiveControllerError{
                    LiveControllerErrorCode::RollbackFailed,
                    "MIDI open failed and rollback quiescence failed"};
            }
            return LiveControllerError{
                LiveControllerErrorCode::MidiOpenFailed,
                midi_open_err.message,
                static_cast<std::int32_t>(midi_open_err.platform_code)};
        }

        const MidiDeviceError midi_start_err = midi_.start();
        if (midi_start_err.code != MidiDeviceErrorCode::None) {
            const bool midi_stopped = midi_.stop_and_quiesce();
            const bool audio_stopped = audio_.stop_and_quiesce();
            if (audio_.is_consumer_quiesced()) {
                audio_.close();
            }
            if (!midi_stopped || !audio_stopped ||
                !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
                return LiveControllerError{
                    LiveControllerErrorCode::RollbackFailed,
                    "MIDI start failed and rollback quiescence failed"};
            }
            return LiveControllerError{
                LiveControllerErrorCode::MidiStartFailed,
                midi_start_err.message,
                static_cast<std::int32_t>(midi_start_err.platform_code)};
        }

        midi_.set_enqueues_enabled(true);
    }

    running_ = true;
    return LiveControllerError{};
}

LiveControllerError LiveSessionController::stop() noexcept {
    midi_.set_enqueues_enabled(false);
    const bool midi_ok = midi_.stop_and_quiesce();
    const bool audio_ok = audio_.stop_and_quiesce();
    if (audio_.is_consumer_quiesced()) {
        audio_.close();
    }
    running_ = false;

    if (!midi_ok || !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
        return LiveControllerError{
            LiveControllerErrorCode::QuiescenceFailed,
            "Failed to establish producer/consumer quiescence during stop()"};
    }
    if (!audio_ok) {
        return LiveControllerError{
            LiveControllerErrorCode::AudioStopFailed,
            "Audio consumer quiesced, but device Stop() reported an error"};
    }
    return LiveControllerError{};
}

LiveControllerError LiveSessionController::restart_midi_source(
    const LiveHostConfig& config) {
    // 1. Disable MIDI source enqueues.
    midi_.set_enqueues_enabled(false);
    midi_.set_engine_frame_source(&session_);

    // 2-4. Stop, reset, close MIDI input and wait for all callbacks to quiesce.
    const bool producer_quiesced = midi_.stop_and_quiesce();

    // 5. Stop or quiesce the audio consumer.
    const bool consumer_stopped = audio_.stop_and_quiesce();

    // 6. Verify mutual producer/consumer quiescence before touching queue storage.
    if (!producer_quiesced || !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
        // Keep source disabled; do NOT reset queue indices or mutate queue storage.
        (void)queue_.reset_after_quiescence(false, false);
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::QuiescenceFailed,
            "Cannot reset SPSC queue: producer/consumer quiescence not confirmed"};
    }
    if (!consumer_stopped) {
        (void)queue_.reset_after_quiescence(false, false);
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::AudioStopFailed,
            "Audio device Stop() failed during restart; source remains disabled"};
    }

    // 7-8. Reset queue storage, indices, and generations (to 1U) off-RT.
    if (!queue_.reset_after_quiescence(true, true, 1U)) {
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::QueueResetFailed,
            "SPSC queue reset_after_quiescence failed"};
    }

    // 9. Reset session voice and sustain state (preserves per-channel pitch bend).
    session_.reset_voices_and_sustain();

    // 10. Start the audio consumer first.
    const AudioDeviceError audio_start_err = audio_.start();
    if (audio_start_err.code != AudioDeviceErrorCode::None) {
        const bool audio_stopped = audio_.stop_and_quiesce();
        running_ = false;
        if (!audio_stopped || !audio_.is_consumer_quiesced() || !midi_.is_producer_quiesced()) {
            return LiveControllerError{
                LiveControllerErrorCode::RollbackFailed,
                "Audio restart failed and consumer/producer quiescence failed during rollback"};
        }
        return LiveControllerError{
            LiveControllerErrorCode::AudioStartFailed,
            audio_start_err.message,
            audio_start_err.platform_code};
    }

    // 11. Reopen and start MIDI input.
    const MidiDeviceError midi_open_err = midi_.open(config.midi_port_id, queue_);
    if (midi_open_err.code != MidiDeviceErrorCode::None) {
        midi_.set_enqueues_enabled(false);
        const bool midi_stopped = midi_.stop_and_quiesce();
        const bool audio_stopped = audio_.stop_and_quiesce();
        running_ = false;
        if (!midi_stopped || !audio_stopped ||
            !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
            return LiveControllerError{
                LiveControllerErrorCode::RollbackFailed,
                "MIDI open failed during restart and rollback quiescence failed"};
        }
        return LiveControllerError{
            LiveControllerErrorCode::MidiOpenFailed,
            midi_open_err.message,
            static_cast<std::int32_t>(midi_open_err.platform_code)};
    }

    const MidiDeviceError midi_start_err = midi_.start();
    if (midi_start_err.code != MidiDeviceErrorCode::None) {
        midi_.set_enqueues_enabled(false);
        const bool midi_stopped = midi_.stop_and_quiesce();
        const bool audio_stopped = audio_.stop_and_quiesce();
        running_ = false;
        if (!midi_stopped || !audio_stopped ||
            !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
            return LiveControllerError{
                LiveControllerErrorCode::RollbackFailed,
                "MIDI start failed during restart and rollback quiescence failed"};
        }
        return LiveControllerError{
            LiveControllerErrorCode::MidiStartFailed,
            midi_start_err.message,
            static_cast<std::int32_t>(midi_start_err.platform_code)};
    }

    // 12. Re-enable source enqueues only after successful initialization.
    midi_.set_enqueues_enabled(true);
    running_ = true;
    return LiveControllerError{};
}

} // namespace kestrel
