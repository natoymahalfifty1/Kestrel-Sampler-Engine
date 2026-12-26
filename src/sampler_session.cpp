#include "kestrel/sampler_session.hpp"

#include "kestrel/midi_scheduler.hpp"
#include "kestrel/resampler_table.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

namespace kestrel {

namespace {

[[nodiscard]] SamplerSessionError make_session_error(
    const SamplerSessionErrorCode code,
    std::string message) {
    return SamplerSessionError{code, std::move(message)};
}

[[nodiscard]] SamplerSessionError make_session_oom_error() noexcept {
    SamplerSessionError err;
    err.code = SamplerSessionErrorCode::MemoryBudgetExceeded;
    return err;
}

[[nodiscard]] SamplerSessionError validate_session_config(
    const SamplerSessionConfig& config) {
    if (config.voice_config.sample_rate != static_cast<double>(kOfflineOutputSampleRate)) {
        return make_session_error(
            SamplerSessionErrorCode::InvalidConfig,
            "voice_config.sample_rate must equal 48000.0");
    }
    if (config.max_block_size == 0U || config.max_block_size > kMaxRenderBlockSize) {
        return make_session_error(
            SamplerSessionErrorCode::InvalidConfig,
            "max_block_size must be in [1, kMaxRenderBlockSize]");
    }
    if (config.interpolation_mode != InterpolationMode::Linear &&
        config.interpolation_mode != InterpolationMode::CubicHermite4 &&
        config.interpolation_mode != InterpolationMode::WindowedSinc32) {
        return make_session_error(
            SamplerSessionErrorCode::InvalidConfig,
            "interpolation_mode must be Linear, CubicHermite4, or WindowedSinc32");
    }
    if (validate_velocity_curve_config(config.velocity_config) != PlaybackErrorCode::None) {
        return make_session_error(
            SamplerSessionErrorCode::InvalidConfig,
            "velocity_config must have valid curve and finite gamma in [0.1, 4.0]");
    }
    if (validate_filter_config(config.filter_config) != FilterErrorCode::None) {
        return make_session_error(
            SamplerSessionErrorCode::InvalidConfig,
            "filter_config must have valid mode and finite in-range parameters");
    }
    if (!std::isfinite(config.pitch_bend_range_semitones) ||
        config.pitch_bend_range_semitones <= 0.0 ||
        config.pitch_bend_range_semitones > 48.0) {
        return make_session_error(
            SamplerSessionErrorCode::InvalidConfig,
            "pitch_bend_range_semitones must be finite and in (0.0, 48.0]");
    }
    return SamplerSessionError{};
}

[[nodiscard]] SamplerSessionError map_bus_mixer_error(
    const BusMixerErrorCode code,
    const std::string& message) {
    if (code == BusMixerErrorCode::MemoryBudgetExceeded) {
        return make_session_error(SamplerSessionErrorCode::MemoryBudgetExceeded, message);
    }
    if (code == BusMixerErrorCode::NonFiniteOutput) {
        return make_session_error(SamplerSessionErrorCode::NonFiniteOutput, message);
    }
    return make_session_error(SamplerSessionErrorCode::InvalidConfig, message);
}

[[nodiscard]] SamplerSessionErrorCode map_playback_error_code(
    const PlaybackErrorCode pb_err) noexcept {
    switch (pb_err) {
        case PlaybackErrorCode::NonFiniteSample:
        case PlaybackErrorCode::NonFiniteOutput:
            return SamplerSessionErrorCode::NonFiniteOutput;
        case PlaybackErrorCode::InvalidBufferSize:
        case PlaybackErrorCode::UnsupportedSampleRate:
        case PlaybackErrorCode::InvalidInterpolationMode:
        case PlaybackErrorCode::MissingResamplerTable:
        case PlaybackErrorCode::InvalidVelocityCurve:
        case PlaybackErrorCode::InvalidFilterConfig:
            return SamplerSessionErrorCode::InvalidConfig;
        case PlaybackErrorCode::InvalidAsset:
        case PlaybackErrorCode::InvalidSampleBounds:
        case PlaybackErrorCode::UnsupportedChannelCount:
        case PlaybackErrorCode::InvalidCursorState:
        case PlaybackErrorCode::InvalidVelocity:
        default:
            return SamplerSessionErrorCode::VoiceEventFailed;
    }
}

void zero_output_spans(
    const std::span<float> out_left,
    const std::span<float> out_right) noexcept {
    std::fill(out_left.begin(), out_left.end(), 0.0F);
    std::fill(out_right.begin(), out_right.end(), 0.0F);
}

} // namespace

double compute_pitch_bend_ratio(
    const std::uint8_t lsb_data1,
    const std::uint8_t msb_data2,
    const double bend_semitones) noexcept {
    const std::uint16_t raw =
        static_cast<std::uint16_t>(lsb_data1 & 0x7FU) |
        (static_cast<std::uint16_t>(msb_data2 & 0x7FU) << 7U);
    const double centered = static_cast<double>(raw) - 8192.0;
    const double norm = (raw < 8192U) ? (centered / 8192.0) : (centered / 8191.0);
    return std::exp2((norm * bend_semitones) / 12.0);
}

SamplerSession::~SamplerSession() = default;

SamplerSessionCreateResult SamplerSession::create(
    const InstrumentManifest& manifest,
    std::shared_ptr<const SampleBank> samples,
    const SamplerSessionConfig& config) {
    return create_internal(manifest, std::move(samples), config, false);
}

SamplerSessionCreateResult SamplerSession::create_internal(
    const InstrumentManifest& manifest,
    std::shared_ptr<const SampleBank> samples,
    const SamplerSessionConfig& config,
    const bool allow_convolution) {
    SamplerSessionCreateResult result;

    const SamplerSessionError cfg_err = validate_session_config(config);
    if (cfg_err.code != SamplerSessionErrorCode::None) {
        result.error = cfg_err;
        return result;
    }

    if (samples == nullptr || !samples->matches_manifest(manifest)) {
        result.error = make_session_error(
            SamplerSessionErrorCode::SampleBankMismatch,
            "SampleBank is null or does not match InstrumentManifest");
        return result;
    }

    BoundedZoneSelectorBuildResult selector_res =
        ZoneSelector::create_bounded(manifest, config.selector_limits);
    if (!selector_res.ok()) {
        result.error = make_session_error(
            SamplerSessionErrorCode::SelectorBuildFailed,
            selector_res.error.message);
        return result;
    }

    VoiceEngineCreateResult engine_res = VoiceEngine::create(config.voice_config);
    if (!engine_res.ok()) {
        result.error = make_session_error(
            SamplerSessionErrorCode::EngineCreateFailed,
            engine_res.error.message);
        return result;
    }

    BusRoutingPlanResult plan_res = build_bus_routing_plan(manifest, config.bus_config);
    if (!plan_res.ok()) {
        result.error = map_bus_mixer_error(plan_res.error.code, plan_res.error.message);
        return result;
    }

    if (!allow_convolution && plan_res.plan->any_aux_convolution_enabled) {
        result.error = make_session_error(
            SamplerSessionErrorCode::LiveConvolutionRejected,
            "Auxiliary convolution is disabled for live SamplerSession in KSE-007");
        return result;
    }

    std::unique_ptr<SamplerSession> session(new (std::nothrow) SamplerSession());
    if (!session) {
        result.error = make_session_oom_error();
        return result;
    }

    session->config_ = config;
    session->samples_ = std::move(samples);
    session->routing_plan_ = std::move(*plan_res.plan);

    try {
        session->selector_ =
            std::make_unique<BoundedZoneSelector>(std::move(*selector_res.selector));
        session->engine_ =
            std::make_unique<VoiceEngine>(std::move(*engine_res.engine));

        const std::size_t max_voices = session->engine_->max_voices();
        session->cursors_.resize(max_voices);
        session->base_phase_increment_.resize(max_voices, 0.0);
        session->base_phase_increment_voice_ids_.resize(max_voices, 0U);
        if (config.filter_config.enabled) {
            session->filter_states_.resize(max_voices);
        }
        session->env_scratch_.resize(config.max_block_size, 0.0F);
        session->block_left_.resize(config.max_block_size, 0.0F);
        session->block_right_.resize(config.max_block_size, 0.0F);
        session->eot_snapshots_.resize(max_voices);

        const BusMixerError alloc_err = allocate_bus_mixer_state(
            session->routing_plan_,
            max_voices,
            config.max_block_size,
            session->mixer_state_);
        if (alloc_err.code != BusMixerErrorCode::None) {
            result.error = map_bus_mixer_error(alloc_err.code, alloc_err.message);
            return result;
        }
    } catch (const std::bad_alloc&) {
        result.error = make_session_oom_error();
        return result;
    }

    if (config.interpolation_mode == InterpolationMode::WindowedSinc32) {
        session->resampler_table_ = ResamplerTable::create();
        if (!session->resampler_table_) {
            result.error = make_session_oom_error();
            return result;
        }
    }

    result.session = std::move(session);
    return result;
}

bool SamplerSession::apply_live_event(
    const LiveMidiEvent& ev,
    RenderBlockTelemetry& telemetry) noexcept {
    switch (ev.type) {
    case LiveMidiEventType::NoteOn: {
        if (ev.data2 == 0U) {
            const NoteOffResult res = engine_->note_off(ev.channel, ev.data1);
            if (res.release_trigger_stolen.has_value()) {
                ++telemetry.stolen_voice_count;
            }
            if (res.release_trigger_id_exhausted) {
                ++telemetry.voice_id_exhausted_count;
            }
            return true;
        }
        const NoteOnResult res = engine_->note_on(*selector_, ev.channel, ev.data1, ev.data2);
        if (res.stolen.has_value()) {
            ++telemetry.stolen_voice_count;
        }
        switch (res.status) {
        case VoiceEventStatus::Ok:
            return true;
        case VoiceEventStatus::NoZoneMatch:
            ++telemetry.no_zone_match_count;
            if (config_.fail_on_missing_or_ambiguous_zone) {
                telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
                return false;
            }
            return true;
        case VoiceEventStatus::AmbiguousZone:
            ++telemetry.ambiguous_zone_count;
            if (config_.fail_on_missing_or_ambiguous_zone) {
                telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
                return false;
            }
            return true;
        case VoiceEventStatus::VoiceIdExhausted:
            ++telemetry.voice_id_exhausted_count;
            telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
            return false;
        case VoiceEventStatus::InvalidInput:
            telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
            return false;
        }
        telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
        return false;
    }
    case LiveMidiEventType::NoteOff: {
        const NoteOffResult res = engine_->note_off(ev.channel, ev.data1);
        if (res.release_trigger_stolen.has_value()) {
            ++telemetry.stolen_voice_count;
        }
        if (res.release_trigger_id_exhausted) {
            ++telemetry.voice_id_exhausted_count;
        }
        return true;
    }
    case LiveMidiEventType::SustainPedal: {
        const SustainResult res = engine_->set_sustain(ev.channel, ev.data2);
        if (res.release_trigger_id_exhausted) {
            ++telemetry.voice_id_exhausted_count;
        }
        return true;
    }
    case LiveMidiEventType::PitchBend: {
        if (ev.channel >= kMidiChannelCount || ev.data1 > 127U || ev.data2 > 127U) {
            telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
            return false;
        }
        const double ratio = compute_pitch_bend_ratio(
            ev.data1, ev.data2, config_.pitch_bend_range_semitones);
        if (engine_->set_pitch_bend(ev.channel, ratio) != VoiceEventStatus::Ok) {
            telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
            return false;
        }
        const std::size_t count = std::min(cursors_.size(), base_phase_increment_.size());
        for (std::size_t slot = 0U; slot < count; ++slot) {
            const VoiceId slot_id = engine_->slot_voice_id(slot);
            if (slot_id != 0U &&
                cursors_[slot].voice_id == slot_id &&
                base_phase_increment_voice_ids_[slot] == slot_id) {
                const std::optional<VoiceSnapshot> snap = engine_->voice_snapshot_at_slot(slot);
                if (snap.has_value() && snap->active && snap->channel == ev.channel) {
                    cursors_[slot].phase_increment = base_phase_increment_[slot] * ratio;
                }
            }
        }
        return true;
    }
    case LiveMidiEventType::AllSoundOff: {
        const AllNotesOffResult res = engine_->channel_all_sound_off(ev.channel);
        if (res.status != VoiceEventStatus::Ok) {
            telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
            return false;
        }
        return true;
    }
    case LiveMidiEventType::AllNotesOff: {
        const ChannelAllNotesOffResult res = engine_->channel_cc123_all_notes_off(ev.channel);
        if (res.status != VoiceEventStatus::Ok) {
            telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
            return false;
        }
        telemetry.stolen_voice_count += res.release_trigger_stolen_count;
        if (res.release_trigger_id_exhausted) {
            ++telemetry.voice_id_exhausted_count;
        }
        return true;
    }
    }
    telemetry.error_code = SamplerSessionErrorCode::VoiceEventFailed;
    return false;
}

void SamplerSession::sync_base_phase_increment_slots() noexcept {
    const std::size_t count = std::min(
        base_phase_increment_.size(),
        base_phase_increment_voice_ids_.size());
    for (std::size_t i = 0U; i < count; ++i) {
        const VoiceId current_id = engine_->slot_voice_id(i);
        if (current_id == 0U) {
            base_phase_increment_[i] = 0.0;
            base_phase_increment_voice_ids_[i] = 0U;
        } else if (current_id != base_phase_increment_voice_ids_[i]) {
            const std::optional<VoiceSnapshot> snap = engine_->voice_snapshot_at_slot(i);
            if (snap.has_value() && snap->active && snap->voice_id == current_id) {
                double inc = 0.0;
                if (compute_base_phase_increment(*snap, *samples_, inc) ==
                    PlaybackErrorCode::None) {
                    base_phase_increment_[i] = inc;
                    base_phase_increment_voice_ids_[i] = current_id;
                } else {
                    base_phase_increment_[i] = 0.0;
                    base_phase_increment_voice_ids_[i] = 0U;
                }
            } else {
                base_phase_increment_[i] = 0.0;
                base_phase_increment_voice_ids_[i] = 0U;
            }
        }
    }
}

bool SamplerSession::render_subblock(
    const std::size_t offset,
    const std::size_t chunk,
    const std::span<float> out_left,
    const std::span<float> out_right,
    RenderBlockTelemetry& telemetry) noexcept {
    if (chunk == 0U) {
        return true;
    }

    const std::span<float> left_span(block_left_.data(), chunk);
    const std::span<float> right_span(block_right_.data(), chunk);
    const std::span<float> env_span(env_scratch_.data(), chunk);

    if (routing_plan_.use_legacy_fast_path) {
        const PlaybackErrorCode pb_err = render_active_voices_block(
            *engine_,
            *samples_,
            cursors_,
            env_span,
            left_span,
            right_span,
            config_.interpolation_mode,
            resampler_table_.get(),
            config_.velocity_config,
            filter_states_,
            config_.filter_config);
        if (pb_err != PlaybackErrorCode::None) {
            const SamplerSessionErrorCode err_code = map_playback_error_code(pb_err);
            telemetry.error_code = err_code;
            telemetry.non_finite_output =
                (err_code == SamplerSessionErrorCode::NonFiniteOutput);
            return false;
        }
    } else {
        const PlaybackErrorCode pb_err = render_active_voices_routed(
            *engine_,
            *samples_,
            cursors_,
            env_span,
            routing_plan_,
            mixer_state_,
            chunk,
            config_.interpolation_mode,
            resampler_table_.get(),
            config_.velocity_config,
            filter_states_,
            config_.filter_config);
        if (pb_err != PlaybackErrorCode::None) {
            const SamplerSessionErrorCode err_code = map_playback_error_code(pb_err);
            telemetry.error_code = err_code;
            telemetry.non_finite_output =
                (err_code == SamplerSessionErrorCode::NonFiniteOutput);
            return false;
        }
        const BusMixerErrorCode mix_err =
            mix_and_process_buses(routing_plan_, mixer_state_, left_span, right_span);
        if (mix_err != BusMixerErrorCode::None) {
            if (mix_err == BusMixerErrorCode::NonFiniteOutput) {
                telemetry.error_code = SamplerSessionErrorCode::NonFiniteOutput;
                telemetry.non_finite_output = true;
            } else {
                telemetry.error_code = SamplerSessionErrorCode::InvalidConfig;
            }
            return false;
        }
    }

    sync_base_phase_increment_slots();

    for (std::size_t f = 0U; f < chunk; ++f) {
        if (std::fabs(left_span[f]) > 1.0F) {
            ++telemetry.clipped_sample_count;
        }
        if (std::fabs(right_span[f]) > 1.0F) {
            ++telemetry.clipped_sample_count;
        }
        out_left[offset + f] = left_span[f];
        out_right[offset + f] = right_span[f];
    }

    return true;
}

bool SamplerSession::sync_queue_generation(
    LiveMidiEventQueue& event_queue,
    RenderBlockTelemetry& telemetry) noexcept {
    const std::uint64_t observed_gen = event_queue.producer_generation();
    const bool disabled = event_queue.is_source_disabled();
    if (disabled) {
        bool any_sustain = false;
        for (std::uint8_t ch = 0U; ch < static_cast<std::uint8_t>(kMidiChannelCount); ++ch) {
            if (engine_->is_sustain_down(ch)) {
                any_sustain = true;
                break;
            }
        }
        const bool had_active_state =
            (event_queue.consumer_generation() != observed_gen) ||
            (engine_->active_voice_count() > 0U) ||
            (engine_->sustain_pending_count() > 0U) ||
            any_sustain;
        telemetry.source_disabled = true;
        if (had_active_state) {
            reset_voices_and_sustain();
            event_queue.set_consumer_generation(observed_gen);
            ++telemetry.overflow_recoveries;
            return true;
        }
        return false;
    }
    if (observed_gen != event_queue.consumer_generation()) {
        reset_voices_and_sustain();
        event_queue.set_consumer_generation(observed_gen);
        ++telemetry.overflow_recoveries;
        return true;
    }
    return false;
}

bool SamplerSession::render_block_with_queue_internal(
    LiveMidiEventQueue* const event_queue,
    const std::span<const LiveMidiEvent> span_events,
    const std::span<float> out_left,
    const std::span<float> out_right,
    RenderBlockTelemetry& telemetry,
    const RenderConcurrencyTestHook* const hook) noexcept {
    telemetry = RenderBlockTelemetry{};

    if (out_left.size() != out_right.size() || out_left.empty() ||
        out_left.size() > config_.max_block_size) {
        if (out_left.size() == out_right.size() && !out_left.empty()) {
            zero_output_spans(out_left, out_right);
        }
        telemetry.error_code = SamplerSessionErrorCode::InvalidConfig;
        return false;
    }

    if (event_queue == nullptr && span_events.size() > kMaxEventsPerRenderBlock) {
        if (out_left.size() == out_right.size() && !out_left.empty()) {
            zero_output_spans(out_left, out_right);
        }
        telemetry.error_code = SamplerSessionErrorCode::InvalidConfig;
        return false;
    }

    const std::size_t total_frames = out_left.size();
    const std::uint64_t block_start = current_frame_;
    const std::uint64_t block_end = block_start + static_cast<std::uint64_t>(total_frames);

    std::span<const LiveMidiEvent> events = span_events;
    if (event_queue != nullptr) {
        (void)sync_queue_generation(*event_queue, telemetry);

        std::size_t drained_count = 0U;
        std::size_t inspected = 0U;
        while (inspected < kMaxEventsPerRenderBlock) {
            if (sync_queue_generation(*event_queue, telemetry)) {
                telemetry.stale_events_discarded += drained_count;
                drained_count = 0U;
            }

            LiveMidiEvent ev{};
            if (!event_queue->try_peek(ev)) {
                break;
            }
            ++inspected;

            const std::uint64_t active_gen = event_queue->consumer_generation();
            if (ev.generation < active_gen) {
                event_queue->pop_discard();
                ++telemetry.stale_events_discarded;
                continue;
            }
            if (ev.generation > active_gen) {
                reset_voices_and_sustain();
                event_queue->set_consumer_generation(ev.generation);
                ++telemetry.overflow_recoveries;
                telemetry.stale_events_discarded += drained_count;
                drained_count = 0U;
                continue;
            }
            if (event_queue->is_source_disabled()) {
                event_queue->pop_discard();
                ++telemetry.stale_events_discarded;
                telemetry.source_disabled = true;
                continue;
            }
            if (ev.target_frame >= block_end) {
                break;
            }

            event_queue->pop_discard();
            drained_events_[drained_count++] = ev;
        }

        if (hook != nullptr && hook->on_stage != nullptr) {
            hook->on_stage(
                RenderConcurrencyStage::AfterDrainBeforeFirstEvent,
                drained_count,
                hook->user_data);
        }

        events = std::span<const LiveMidiEvent>(drained_events_.data(), drained_count);
    }

    std::size_t event_idx = 0U;
    std::uint64_t pos_frame = block_start;
    std::size_t out_offset = 0U;

    while (pos_frame < block_end) {
        while (event_idx < events.size() &&
               events[event_idx].target_frame < block_end) {
            const std::uint64_t clamped_frame =
                std::max(events[event_idx].target_frame, block_start);
            if (clamped_frame > pos_frame) {
                break;
            }

            if (event_queue != nullptr) {
                if (hook != nullptr && hook->on_stage != nullptr) {
                    hook->on_stage(
                        RenderConcurrencyStage::BeforeEventValidation,
                        event_idx,
                        hook->user_data);
                }

                // Event-dispatch linearization point: validate live queue generation
                // and source_disabled_ immediately before applying this staged event.
                const bool recovery_triggered =
                    sync_queue_generation(*event_queue, telemetry);
                const bool stale_or_disabled =
                    recovery_triggered ||
                    event_queue->is_source_disabled() ||
                    (events[event_idx].generation != event_queue->consumer_generation());
                if (stale_or_disabled) {
                    if (event_queue->is_source_disabled()) {
                        telemetry.source_disabled = true;
                    }
                    telemetry.stale_events_discarded += (events.size() - event_idx);
                    event_idx = events.size();
                    break;
                }
            }

            if (!apply_live_event(events[event_idx], telemetry)) {
                zero_output_spans(out_left, out_right);
                return false;
            }
            ++telemetry.events_processed;
            ++event_idx;
        }

        sync_base_phase_increment_slots();
        telemetry.peak_active_voices =
            std::max(telemetry.peak_active_voices, engine_->active_voice_count());

        if (event_queue != nullptr) {
            if (hook != nullptr && hook->on_stage != nullptr) {
                hook->on_stage(
                    RenderConcurrencyStage::AfterEventCommitBeforeSegmentRender,
                    event_idx,
                    hook->user_data);
            }
            if (sync_queue_generation(*event_queue, telemetry)) {
                telemetry.stale_events_discarded += (events.size() - event_idx);
                event_idx = events.size();
            }
        }

        std::uint64_t next_frame = block_end;
        if (event_idx < events.size() &&
            events[event_idx].target_frame < block_end) {
            const std::uint64_t clamped_frame =
                std::max(events[event_idx].target_frame, block_start);
            if (clamped_frame > pos_frame) {
                next_frame = std::min(next_frame, clamped_frame);
            }
        }

        const std::size_t chunk = static_cast<std::size_t>(next_frame - pos_frame);
        if (!render_subblock(out_offset, chunk, out_left, out_right, telemetry)) {
            zero_output_spans(out_left, out_right);
            return false;
        }

        if (event_queue != nullptr && hook != nullptr && hook->on_stage != nullptr) {
            hook->on_stage(
                RenderConcurrencyStage::DuringAudioSegment,
                event_idx,
                hook->user_data);
        }

        out_offset += chunk;
        pos_frame = next_frame;
    }

    current_frame_ = block_end;
    published_frame_.store(block_end, std::memory_order_release);
    telemetry.rendered_frames = total_frames;
    sync_base_phase_increment_slots();
    telemetry.active_voices = engine_->active_voice_count();
    telemetry.peak_active_voices =
        std::max(telemetry.peak_active_voices, telemetry.active_voices);
    return true;
}

bool SamplerSession::render_block(
    const std::span<const LiveMidiEvent> events,
    const std::span<float> out_left,
    const std::span<float> out_right,
    RenderBlockTelemetry& telemetry) noexcept {
    return render_block_with_queue_internal(
        nullptr, events, out_left, out_right, telemetry, nullptr);
}

bool SamplerSession::render_block(
    LiveMidiEventQueue& event_queue,
    const std::span<float> out_left,
    const std::span<float> out_right,
    RenderBlockTelemetry& telemetry) noexcept {
    return render_block_with_queue_internal(
        &event_queue, {}, out_left, out_right, telemetry, nullptr);
}

bool SamplerSession::apply_events(
    const std::span<const LiveMidiEvent> events,
    RenderBlockTelemetry& telemetry) noexcept {
    for (const LiveMidiEvent& ev : events) {
        if (!apply_live_event(ev, telemetry)) {
            return false;
        }
        ++telemetry.events_processed;
    }
    sync_base_phase_increment_slots();
    telemetry.active_voices = engine_->active_voice_count();
    telemetry.peak_active_voices =
        std::max(telemetry.peak_active_voices, telemetry.active_voices);
    return true;
}

void SamplerSession::apply_eot_release(
    std::uint64_t& stolen_voice_count,
    std::uint64_t& voice_id_exhausted_count) noexcept {
    // KSE-005 v14 Section 3.4:
    for (std::uint8_t ch = 0U; ch < static_cast<std::uint8_t>(kMidiChannelCount); ++ch) {
        if (engine_->is_sustain_down(ch)) {
            const SustainResult sus = engine_->set_sustain(ch, 0U);
            if (sus.release_trigger_id_exhausted) {
                ++voice_id_exhausted_count;
            }
        }
    }

    const std::size_t active_count = engine_->copy_active_snapshots(eot_snapshots_);
    for (std::size_t i = 0U; i < active_count; ++i) {
        const VoiceSnapshot& snap = eot_snapshots_[i];
        if (snap.active && snap.stage != EnvelopeStage::Idle &&
            snap.stage != EnvelopeStage::Release && !snap.is_one_shot) {
            const NoteOffResult off = engine_->note_off(snap.channel, snap.midi_key);
            if (off.release_trigger_stolen.has_value()) {
                ++stolen_voice_count;
            }
            if (off.release_trigger_id_exhausted) {
                ++voice_id_exhausted_count;
            }
        }
    }

    const std::size_t released = engine_->all_notes_off();
    (void)released;
}

void SamplerSession::reset_voices_and_sustain() noexcept {
    const std::size_t stopped = engine_->panic();
    (void)stopped;
    for (std::uint8_t ch = 0U; ch < static_cast<std::uint8_t>(kMidiChannelCount); ++ch) {
        const SustainResult unused = engine_->set_sustain(ch, 0U);
        (void)unused;
    }
    sync_base_phase_increment_slots();
}

std::size_t SamplerSession::max_voices() const noexcept {
    return engine_ ? engine_->max_voices() : 0U;
}

std::size_t SamplerSession::active_voice_count() const noexcept {
    return engine_ ? engine_->active_voice_count() : 0U;
}

double SamplerSession::channel_pitch_ratio(const std::uint8_t channel) const noexcept {
    return engine_ ? engine_->channel_pitch_ratio(channel) : 1.0;
}

bool SamplerSession::has_pending_tail() const noexcept {
    if (engine_ && engine_->active_voice_count() > 0U) {
        return true;
    }
    return !routing_plan_.use_legacy_fast_path &&
        has_pending_mixer_tail(routing_plan_, mixer_state_);
}

std::uint64_t SamplerSession::max_pending_convolution_tail_frames() const noexcept {
    if (routing_plan_.use_legacy_fast_path) {
        return 0U;
    }
    return kestrel::max_pending_convolution_tail_frames(routing_plan_, mixer_state_);
}

} // namespace kestrel
