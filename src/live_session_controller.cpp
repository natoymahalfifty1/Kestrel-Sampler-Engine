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
    stop();
}

LiveControllerError LiveSessionController::start(const LiveHostConfig& config) {
    if (running_) {
        return LiveControllerError{
            LiveControllerErrorCode::InvalidState,
            "LiveSessionController is already running"};
    }

    midi_.set_enqueues_enabled(false);

    const AudioDeviceError audio_open_err = audio_.open(config, session_, queue_);
    if (audio_open_err.code != AudioDeviceErrorCode::None) {
        audio_.close();
        return LiveControllerError{
            LiveControllerErrorCode::AudioOpenFailed,
            audio_open_err.message};
    }

    const AudioDeviceError audio_start_err = audio_.start();
    if (audio_start_err.code != AudioDeviceErrorCode::None) {
        (void)audio_.stop_and_quiesce();
        audio_.close();
        return LiveControllerError{
            LiveControllerErrorCode::AudioStartFailed,
            audio_start_err.message};
    }

    if (!config.midi_port_id.empty()) {
        const MidiDeviceError midi_open_err = midi_.open(config.midi_port_id, queue_);
        if (midi_open_err.code != MidiDeviceErrorCode::None) {
            (void)midi_.stop_and_quiesce();
            (void)audio_.stop_and_quiesce();
            audio_.close();
            return LiveControllerError{
                LiveControllerErrorCode::MidiOpenFailed,
                midi_open_err.message};
        }

        const MidiDeviceError midi_start_err = midi_.start();
        if (midi_start_err.code != MidiDeviceErrorCode::None) {
            (void)midi_.stop_and_quiesce();
            (void)audio_.stop_and_quiesce();
            audio_.close();
            return LiveControllerError{
                LiveControllerErrorCode::MidiStartFailed,
                midi_start_err.message};
        }

        midi_.set_enqueues_enabled(true);
    }

    running_ = true;
    return LiveControllerError{};
}

void LiveSessionController::stop() noexcept {
    midi_.set_enqueues_enabled(false);
    (void)midi_.stop_and_quiesce();
    (void)audio_.stop_and_quiesce();
    audio_.close();
    running_ = false;
}

LiveControllerError LiveSessionController::restart_midi_source(
    const LiveHostConfig& config) {
    // 1. Disable MIDI source enqueues.
    midi_.set_enqueues_enabled(false);

    // 2-4. Stop, reset, close MIDI input and wait for all callbacks to quiesce.
    const bool producer_quiesced = midi_.stop_and_quiesce();

    // 5. Stop or quiesce the audio consumer.
    const bool consumer_quiesced = audio_.stop_and_quiesce();

    // 6. Verify mutual producer/consumer quiescence before touching queue storage.
    if (!producer_quiesced || !consumer_quiesced ||
        !midi_.is_producer_quiesced() || !audio_.is_consumer_quiesced()) {
        // Keep source disabled; do NOT reset queue indices or mutate queue storage.
        (void)queue_.reset_after_quiescence(false, false);
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::QuiescenceFailed,
            "Cannot reset SPSC queue: producer/consumer quiescence not confirmed"};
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
        (void)audio_.stop_and_quiesce();
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::AudioStartFailed,
            audio_start_err.message};
    }

    // 11. Reopen and start MIDI input.
    const MidiDeviceError midi_open_err = midi_.open(config.midi_port_id, queue_);
    if (midi_open_err.code != MidiDeviceErrorCode::None) {
        (void)midi_.stop_and_quiesce();
        (void)audio_.stop_and_quiesce();
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::MidiOpenFailed,
            midi_open_err.message};
    }

    const MidiDeviceError midi_start_err = midi_.start();
    if (midi_start_err.code != MidiDeviceErrorCode::None) {
        (void)midi_.stop_and_quiesce();
        (void)audio_.stop_and_quiesce();
        running_ = false;
        return LiveControllerError{
            LiveControllerErrorCode::MidiStartFailed,
            midi_start_err.message};
    }

    // 12. Re-enable source enqueues only after successful initialization.
    midi_.set_enqueues_enabled(true);
    running_ = true;
    return LiveControllerError{};
}

} // namespace kestrel
