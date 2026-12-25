#include "kestrel/offline_renderer.hpp"

#include "kestrel/midi_scheduler.hpp"
#include "kestrel/resampler_table.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include <span>
#include <utility>
#include <vector>

namespace kestrel {

namespace {

[[nodiscard]] RenderError make_render_error(
    const RenderErrorCode code,
    std::string message) {
    return RenderError{code, std::move(message)};
}

[[nodiscard]] RenderError make_render_oom_error() noexcept {
    RenderError err;
    err.code = RenderErrorCode::MemoryBudgetExceeded;
    return err;
}

[[nodiscard]] RenderError validate_config(const OfflineRenderConfig& config) {
    if (config.voice_config.sample_rate != static_cast<double>(kOfflineOutputSampleRate)) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "voice_config.sample_rate must equal 48000.0");
    }
    if (config.block_size == 0U || config.block_size > kMaxRenderBlockSize) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "block_size must be in [1, kMaxRenderBlockSize]");
    }
    if (config.max_render_frames == 0U || config.max_render_frames > kMaxRenderFrames) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "max_render_frames must be in [1, kMaxRenderFrames]");
    }
    if (config.max_buffer_render_frames == 0U ||
        config.max_buffer_render_frames > kMaxBufferRenderFrames) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "max_buffer_render_frames must be in [1, kMaxBufferRenderFrames]");
    }
    if (config.max_tail_frames > kMaxTailFrames) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "max_tail_frames must be <= kMaxTailFrames");
    }
    if (config.interpolation_mode != InterpolationMode::Linear &&
        config.interpolation_mode != InterpolationMode::CubicHermite4 &&
        config.interpolation_mode != InterpolationMode::WindowedSinc32) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "interpolation_mode must be Linear, CubicHermite4, or WindowedSinc32");
    }
    if (validate_velocity_curve_config(config.velocity_config) != PlaybackErrorCode::None) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "velocity_config must have valid curve and finite gamma in [0.1, 4.0]");
    }
    if (validate_filter_config(config.filter_config) != FilterErrorCode::None) {
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            "filter_config must have valid mode and finite in-range parameters");
    }
    return RenderError{};
}

[[nodiscard]] RenderError map_bus_mixer_error(
    const BusMixerErrorCode code,
    const std::string& message) {
    if (code == BusMixerErrorCode::MemoryBudgetExceeded) {
        return make_render_error(RenderErrorCode::MemoryBudgetExceeded, message);
    }
    if (code == BusMixerErrorCode::NonFiniteOutput) {
        return make_render_error(RenderErrorCode::NonFiniteOutput, message);
    }
    return make_render_error(RenderErrorCode::InvalidConfig, message);
}

[[nodiscard]] RenderError map_playback_error(const PlaybackErrorCode pb_err) {
    switch (pb_err) {
        case PlaybackErrorCode::NonFiniteSample:
        case PlaybackErrorCode::NonFiniteOutput:
            return make_render_error(
                RenderErrorCode::NonFiniteOutput,
                "Non-finite audio sample or output detected");
        case PlaybackErrorCode::InvalidBufferSize:
        case PlaybackErrorCode::UnsupportedSampleRate:
        case PlaybackErrorCode::InvalidInterpolationMode:
        case PlaybackErrorCode::MissingResamplerTable:
        case PlaybackErrorCode::InvalidVelocityCurve:
        case PlaybackErrorCode::InvalidFilterConfig:
            return make_render_error(
                RenderErrorCode::InvalidConfig,
                "Invalid playback configuration during render");
        case PlaybackErrorCode::InvalidAsset:
        case PlaybackErrorCode::InvalidSampleBounds:
        case PlaybackErrorCode::UnsupportedChannelCount:
        case PlaybackErrorCode::InvalidCursorState:
        case PlaybackErrorCode::InvalidVelocity:
        default:
            return make_render_error(
                RenderErrorCode::VoiceEventFailed,
                "Voice playback error during render");
    }
}

[[nodiscard]] RenderError map_wav_error(const WavWriteError& err) {
    if (err.code == WavWriteErrorCode::OutputTooLarge) {
        return make_render_error(RenderErrorCode::OutputTooLarge, err.message);
    }
    return make_render_error(RenderErrorCode::OutputWriteFailed, err.message);
}

[[nodiscard]] RenderError apply_midi_event(
    VoiceEngine& engine,
    const BoundedZoneSelector& selector,
    const MidiEvent& ev,
    const OfflineRenderConfig& config,
    RenderReport& report) {
    switch (ev.type) {
    case MidiEventType::NoteOn: {
        const NoteOnResult res = engine.note_on(selector, ev.channel, ev.data1, ev.data2);
        if (res.stolen.has_value()) {
            ++report.stolen_voice_count;
        }
        switch (res.status) {
        case VoiceEventStatus::Ok:
            return RenderError{};
        case VoiceEventStatus::NoZoneMatch:
            ++report.no_zone_match_count;
            if (config.fail_on_missing_or_ambiguous_zone) {
                return make_render_error(
                    RenderErrorCode::VoiceEventFailed, "Note-on matched no zone");
            }
            return RenderError{};
        case VoiceEventStatus::AmbiguousZone:
            ++report.ambiguous_zone_count;
            if (config.fail_on_missing_or_ambiguous_zone) {
                return make_render_error(
                    RenderErrorCode::VoiceEventFailed, "Note-on matched ambiguous zones");
            }
            return RenderError{};
        case VoiceEventStatus::VoiceIdExhausted:
            ++report.voice_id_exhausted_count;
            return make_render_error(
                RenderErrorCode::VoiceEventFailed, "VoiceEngine VoiceId exhausted");
        case VoiceEventStatus::InvalidInput:
            return make_render_error(
                RenderErrorCode::VoiceEventFailed, "Invalid MIDI note-on input");
        }
        return make_render_error(
            RenderErrorCode::VoiceEventFailed, "Unknown NoteOn status");
    }
    case MidiEventType::NoteOff: {
        const NoteOffResult res = engine.note_off(ev.channel, ev.data1);
        if (res.release_trigger_stolen.has_value()) {
            ++report.stolen_voice_count;
        }
        if (res.release_trigger_id_exhausted) {
            ++report.voice_id_exhausted_count;
        }
        return RenderError{};
    }
    case MidiEventType::SustainPedal: {
        const SustainResult res = engine.set_sustain(ev.channel, ev.data2);
        if (res.release_trigger_id_exhausted) {
            ++report.voice_id_exhausted_count;
        }
        return RenderError{};
    }
    }
    return make_render_error(
        RenderErrorCode::VoiceEventFailed, "Unsupported MIDI event type");
}

void apply_eot_sequence(
    VoiceEngine& engine,
    std::span<VoiceSnapshot> eot_snapshots,
    RenderReport& report) noexcept {
    // KSE-005 v14 Section 3.4:
    // 1. Release CC64 sustain on all channels so deferred voices spawn Release-articulation voices.
    for (std::uint8_t ch = 0U; ch < static_cast<std::uint8_t>(kMidiChannelCount); ++ch) {
        if (engine.is_sustain_down(ch)) {
            const SustainResult sus = engine.set_sustain(ch, 0U);
            if (sus.release_trigger_id_exhausted) {
                ++report.voice_id_exhausted_count;
            }
        }
    }

    // 2. Copy active snapshots once and issue note_off() for held non-releasing, non-one-shot voices.
    const std::size_t active_count = engine.copy_active_snapshots(eot_snapshots);
    for (std::size_t i = 0U; i < active_count; ++i) {
        const VoiceSnapshot& snap = eot_snapshots[i];
        if (snap.active && snap.stage != EnvelopeStage::Idle &&
            snap.stage != EnvelopeStage::Release && !snap.is_one_shot) {
            const NoteOffResult off = engine.note_off(snap.channel, snap.midi_key);
            if (off.release_trigger_stolen.has_value()) {
                ++report.stolen_voice_count;
            }
            if (off.release_trigger_id_exhausted) {
                ++report.voice_id_exhausted_count;
            }
        }
    }

    // 3. Final sweep guarantees no channel sustain remains down.
    (void)engine.all_notes_off();
}

template <typename EmitFn>
[[nodiscard]] RenderError run_render_loop(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const OfflineRenderConfig& config,
    RenderReport& report,
    EmitFn&& emit_block) {
    const RenderError cfg_err = validate_config(config);
    if (cfg_err.code != RenderErrorCode::None) {
        return cfg_err;
    }

    if (!samples.matches_manifest(manifest)) {
        return make_render_error(
            RenderErrorCode::SampleBankMismatch,
            "SampleBank does not match InstrumentManifest");
    }

    BoundedZoneSelectorBuildResult selector_res =
        ZoneSelector::create_bounded(manifest, config.selector_limits);
    if (!selector_res.ok()) {
        return make_render_error(
            RenderErrorCode::SelectorBuildFailed,
            selector_res.error.message);
    }
    const BoundedZoneSelector& selector = *selector_res.selector;

    VoiceEngineCreateResult engine_res = VoiceEngine::create(config.voice_config);
    if (!engine_res.ok()) {
        return make_render_error(
            RenderErrorCode::EngineCreateFailed,
            engine_res.error.message);
    }
    VoiceEngine& engine = *engine_res.engine;

    MidiScheduleResult schedule_res = schedule_midi_sequence(midi, config.max_render_frames);
    if (!schedule_res.ok()) {
        if (schedule_res.error.code == ScheduleErrorCode::DurationLimitExceeded) {
            return make_render_error(
                RenderErrorCode::DurationLimitExceeded,
                schedule_res.error.message);
        }
        return make_render_error(
            RenderErrorCode::InvalidConfig,
            schedule_res.error.message);
    }
    const MidiSchedule& schedule = *schedule_res.schedule;

    BusRoutingPlanResult plan_res = build_bus_routing_plan(manifest, config.bus_config);
    if (!plan_res.ok()) {
        return map_bus_mixer_error(plan_res.error.code, plan_res.error.message);
    }
    const BusRoutingPlan& routing_plan = *plan_res.plan;

    std::vector<SampleCursor> cursors;
    std::vector<VoiceFilterState> filter_states;
    std::vector<float> env_scratch;
    std::vector<float> block_left;
    std::vector<float> block_right;
    std::vector<VoiceSnapshot> eot_snapshots;
    BusMixerState mixer_state;
    try {
        cursors.resize(engine.max_voices());
        if (config.filter_config.enabled) {
            filter_states.resize(engine.max_voices());
        }
        env_scratch.resize(config.block_size, 0.0F);
        block_left.resize(config.block_size, 0.0F);
        block_right.resize(config.block_size, 0.0F);
        eot_snapshots.resize(engine.max_voices());
        const BusMixerError alloc_err = allocate_bus_mixer_state(
            routing_plan, engine.max_voices(), config.block_size, mixer_state);
        if (alloc_err.code != BusMixerErrorCode::None) {
            return map_bus_mixer_error(alloc_err.code, alloc_err.message);
        }
    } catch (const std::bad_alloc&) {
        return make_render_oom_error();
    }

    report = RenderReport{};
    report.eot_frame = schedule.eot_frame;

    std::unique_ptr<const ResamplerTable> resampler_table;
    if (config.interpolation_mode == InterpolationMode::WindowedSinc32) {
        resampler_table = ResamplerTable::create();
        if (!resampler_table) {
            return make_render_oom_error();
        }
    }

    const std::uint64_t tail_budget =
        std::min(config.max_tail_frames, config.max_render_frames - schedule.eot_frame);

    std::uint64_t current_frame = 0U;
    std::size_t event_index = 0U;
    bool eot_handled = false;

    for (;;) {
        if (!eot_handled) {
            while (event_index < schedule.events.size() &&
                   schedule.events[event_index].frame == current_frame) {
                const RenderError ev_err = apply_midi_event(
                    engine, selector, schedule.events[event_index].event, config, report);
                if (ev_err.code != RenderErrorCode::None) {
                    return ev_err;
                }
                ++event_index;
            }
            report.peak_active_voices =
                std::max(report.peak_active_voices, engine.active_voice_count());

            if (current_frame == schedule.eot_frame) {
                eot_handled = true;
                if (config.auto_all_notes_off_at_eot) {
                    apply_eot_sequence(engine, eot_snapshots, report);
                }
                report.peak_active_voices =
                    std::max(report.peak_active_voices, engine.active_voice_count());
            }
        }

        if (eot_handled) {
            const std::uint64_t tail_done = current_frame - schedule.eot_frame;
            const bool mixer_tail = !routing_plan.use_legacy_fast_path &&
                has_pending_mixer_tail(routing_plan, mixer_state);
            const bool pending = (engine.active_voice_count() > 0U || mixer_tail);
            if (!pending || tail_done >= tail_budget) {
                report.tail_budget_exhausted = pending && (tail_done >= tail_budget);
                report.tail_frames = tail_done;
                report.rendered_frames = current_frame;
                return RenderError{};
            }
        }

        std::uint64_t chunk_u64 = 0U;
        if (!eot_handled) {
            const std::uint64_t next_frame =
                (event_index < schedule.events.size())
                    ? std::min(schedule.events[event_index].frame, schedule.eot_frame)
                    : schedule.eot_frame;
            chunk_u64 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(config.block_size),
                next_frame - current_frame);
        } else {
            const std::uint64_t remaining_tail =
                tail_budget - (current_frame - schedule.eot_frame);
            chunk_u64 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(config.block_size),
                remaining_tail);
            if (!routing_plan.use_legacy_fast_path && engine.active_voice_count() == 0U) {
                const std::uint64_t conv_tail =
                    max_pending_convolution_tail_frames(routing_plan, mixer_state);
                if (conv_tail > 0U) {
                    chunk_u64 = std::min<std::uint64_t>(chunk_u64, conv_tail);
                }
            }
        }

        const std::size_t chunk = static_cast<std::size_t>(chunk_u64);
        const std::span<float> left_span(block_left.data(), chunk);
        const std::span<float> right_span(block_right.data(), chunk);
        const std::span<float> env_span(env_scratch.data(), chunk);

        if (routing_plan.use_legacy_fast_path) {
            const PlaybackErrorCode pb_err = render_active_voices_block(
                engine, samples, cursors, env_span, left_span, right_span,
                config.interpolation_mode, resampler_table.get(), config.velocity_config,
                filter_states, config.filter_config);
            if (pb_err != PlaybackErrorCode::None) {
                return map_playback_error(pb_err);
            }
        } else {
            const PlaybackErrorCode pb_err = render_active_voices_routed(
                engine, samples, cursors, env_span, routing_plan, mixer_state, chunk,
                config.interpolation_mode, resampler_table.get(), config.velocity_config,
                filter_states, config.filter_config);
            if (pb_err != PlaybackErrorCode::None) {
                return map_playback_error(pb_err);
            }
            const BusMixerErrorCode mix_err =
                mix_and_process_buses(routing_plan, mixer_state, left_span, right_span);
            if (mix_err != BusMixerErrorCode::None) {
                return map_bus_mixer_error(mix_err, "Bus mixer processing error during render");
            }
        }

        for (std::size_t f = 0U; f < chunk; ++f) {
            if (std::fabs(left_span[f]) > 1.0F) {
                ++report.clipped_sample_count;
            }
            if (std::fabs(right_span[f]) > 1.0F) {
                ++report.clipped_sample_count;
            }
        }

        const RenderError emit_err = emit_block(current_frame, left_span, right_span);
        if (emit_err.code != RenderErrorCode::None) {
            return emit_err;
        }

        current_frame += chunk_u64;
        report.peak_active_voices =
            std::max(report.peak_active_voices, engine.active_voice_count());
    }
}

} // namespace

OfflineRenderResult render_midi_to_buffer(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const OfflineRenderConfig& config) {
    OfflineRenderResult result;

    // Pass 1: deterministic dry-run to compute exact rendered frame count while
    // enforcing max_buffer_render_frames with zero full-song output allocation.
    RenderReport count_report{};
    const RenderError count_err = run_render_loop(
        manifest,
        samples,
        midi,
        config,
        count_report,
        [&](const std::uint64_t current_frame,
            const std::span<const float> left_span,
            const std::span<const float>) -> RenderError {
            const std::uint64_t chunk = static_cast<std::uint64_t>(left_span.size());
            if (chunk > config.max_buffer_render_frames - current_frame) {
                return make_render_error(
                    RenderErrorCode::MemoryBudgetExceeded,
                    "Rendered frames exceed max_buffer_render_frames");
            }
            return RenderError{};
        });

    if (count_err.code != RenderErrorCode::None) {
        result.error = count_err;
        return result;
    }

    // R1-02: Zero-frame render returns a valid default-constructed AudioBuffer (0x0) without throwing.
    if (count_report.rendered_frames == 0U) {
        result.buffer.emplace();
        result.report.emplace(count_report);
        return result;
    }

    // R1-01: Allocate one exact-sized planar stereo AudioBuffer (<= max_buffer_render_frames * 8 B)
    // and render directly into its channel planes with zero duplicate full-song vectors.
    AudioBuffer buffer;
    try {
        buffer.resize(2U, static_cast<std::size_t>(count_report.rendered_frames));
    } catch (const std::bad_alloc&) {
        result.error = make_render_oom_error();
        return result;
    }

    float* dst_left = buffer.channel_data(0U);
    float* dst_right = buffer.channel_data(1U);

    RenderReport render_report{};
    const RenderError render_err = run_render_loop(
        manifest,
        samples,
        midi,
        config,
        render_report,
        [&](const std::uint64_t current_frame,
            const std::span<const float> left_span,
            const std::span<const float> right_span) -> RenderError {
            const std::uint64_t chunk = static_cast<std::uint64_t>(left_span.size());
            if (chunk > count_report.rendered_frames - current_frame) {
                return make_render_error(
                    RenderErrorCode::MemoryBudgetExceeded,
                    "Rendered frames exceeded precomputed buffer size");
            }
            const std::size_t offset = static_cast<std::size_t>(current_frame);
            std::copy(left_span.begin(), left_span.end(), dst_left + offset);
            std::copy(right_span.begin(), right_span.end(), dst_right + offset);
            return RenderError{};
        });

    if (render_err.code != RenderErrorCode::None) {
        result.error = render_err;
        return result;
    }

    result.buffer.emplace(std::move(buffer));
    result.report.emplace(render_report);
    return result;
}

OfflineRenderFileResult render_midi_to_wav_file(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const std::filesystem::path& output_wav_path,
    const OfflineRenderConfig& config) {
    OfflineRenderFileResult result;

    // Validate config/manifest/schedule BEFORE creating any output file.
    const RenderError cfg_err = validate_config(config);
    if (cfg_err.code != RenderErrorCode::None) {
        result.error = cfg_err;
        return result;
    }
    if (!samples.matches_manifest(manifest)) {
        result.error = make_render_error(
            RenderErrorCode::SampleBankMismatch,
            "SampleBank does not match InstrumentManifest");
        return result;
    }

    std::vector<float> interleaved;
    try {
        interleaved.resize(config.block_size * 2U, 0.0F);
    } catch (const std::bad_alloc&) {
        result.error = make_render_oom_error();
        return result;
    }

    WavStreamOpenResult opened = WavFloat32StreamWriter::open(
        output_wav_path,
        kOfflineOutputSampleRate,
        2U,
        config.block_size);
    if (!opened.ok()) {
        result.error = map_wav_error(opened.error);
        return result;
    }
    WavFloat32StreamWriter& writer = *opened.writer;

    RenderReport report{};
    const RenderError err = run_render_loop(
        manifest,
        samples,
        midi,
        config,
        report,
        [&](const std::uint64_t,
            const std::span<const float> left_span,
            const std::span<const float> right_span) -> RenderError {
            const std::size_t chunk = left_span.size();
            for (std::size_t f = 0U; f < chunk; ++f) {
                interleaved[f * 2U] = left_span[f];
                interleaved[f * 2U + 1U] = right_span[f];
            }
            const WavWriteResult wr = writer.append_interleaved_block(
                std::span<const float>(interleaved.data(), chunk * 2U));
            if (!wr.ok()) {
                return map_wav_error(wr.error);
            }
            return RenderError{};
        });

    if (err.code != RenderErrorCode::None) {
        writer.abort_and_remove();
        result.error = err;
        return result;
    }

    const WavWriteResult fin = writer.finalize();
    if (!fin.ok()) {
        result.error = map_wav_error(fin.error);
        return result;
    }

    result.report.emplace(report);
    return result;
}

} // namespace kestrel
