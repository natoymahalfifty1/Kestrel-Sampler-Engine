#include "kestrel/offline_renderer.hpp"

#include "kestrel/midi_scheduler.hpp"
#include "kestrel/sampler_session.hpp"
#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <memory>
#include <new>
#include <span>
#include <utility>
#include <vector>

namespace kestrel {

struct OfflineSessionAccess final {
    [[nodiscard]] static SamplerSessionCreateResult create_for_offline(
        const InstrumentManifest& manifest,
        std::shared_ptr<const SampleBank> samples,
        const SamplerSessionConfig& config) {
        return SamplerSession::create_internal(
            manifest, std::move(samples), config, true);
    }
};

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

[[nodiscard]] RenderError map_session_error(const SamplerSessionError& err) {
    switch (err.code) {
        case SamplerSessionErrorCode::None:
            return RenderError{};
        case SamplerSessionErrorCode::InvalidConfig:
        case SamplerSessionErrorCode::LiveConvolutionRejected:
            return make_render_error(RenderErrorCode::InvalidConfig, err.message);
        case SamplerSessionErrorCode::EngineCreateFailed:
            return make_render_error(RenderErrorCode::EngineCreateFailed, err.message);
        case SamplerSessionErrorCode::SelectorBuildFailed:
            return make_render_error(RenderErrorCode::SelectorBuildFailed, err.message);
        case SamplerSessionErrorCode::SampleBankMismatch:
            return make_render_error(RenderErrorCode::SampleBankMismatch, err.message);
        case SamplerSessionErrorCode::VoiceEventFailed:
            return make_render_error(RenderErrorCode::VoiceEventFailed, err.message);
        case SamplerSessionErrorCode::MemoryBudgetExceeded:
            return make_render_error(RenderErrorCode::MemoryBudgetExceeded, err.message);
        case SamplerSessionErrorCode::NonFiniteOutput:
            return make_render_error(RenderErrorCode::NonFiniteOutput, err.message);
    }
    return make_render_error(RenderErrorCode::InvalidConfig, err.message);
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

[[nodiscard]] SamplerSessionConfig to_session_config(const OfflineRenderConfig& config) {
    SamplerSessionConfig sc;
    sc.max_block_size = config.block_size;
    sc.fail_on_missing_or_ambiguous_zone = config.fail_on_missing_or_ambiguous_zone;
    sc.selector_limits = config.selector_limits;
    sc.voice_config = config.voice_config;
    sc.interpolation_mode = config.interpolation_mode;
    sc.velocity_config = config.velocity_config;
    sc.filter_config = config.filter_config;
    sc.bus_config = config.bus_config;
    return sc;
}

[[nodiscard]] LiveMidiEvent to_live_event(const ScheduledMidiEvent& scheduled) noexcept {
    LiveMidiEvent ev;
    ev.target_frame = scheduled.frame;
    ev.generation = 1U;
    switch (scheduled.event.type) {
        case MidiEventType::NoteOn:
            ev.type = LiveMidiEventType::NoteOn;
            break;
        case MidiEventType::NoteOff:
            ev.type = LiveMidiEventType::NoteOff;
            break;
        case MidiEventType::SustainPedal:
            ev.type = LiveMidiEventType::SustainPedal;
            break;
    }
    ev.channel = scheduled.event.channel;
    ev.data1 = scheduled.event.data1;
    ev.data2 = scheduled.event.data2;
    return ev;
}

[[nodiscard]] RenderError map_wav_error(const WavWriteError& err) {
    if (err.code == WavWriteErrorCode::OutputTooLarge) {
        return make_render_error(RenderErrorCode::OutputTooLarge, err.message);
    }
    return make_render_error(RenderErrorCode::OutputWriteFailed, err.message);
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

    std::shared_ptr<const SampleBank> borrowed_samples(
        &samples, [](const SampleBank*) noexcept {});
    SamplerSessionCreateResult session_res = OfflineSessionAccess::create_for_offline(
        manifest, std::move(borrowed_samples), to_session_config(config));
    if (!session_res.ok()) {
        return map_session_error(session_res.error);
    }
    SamplerSession& session = *session_res.session;

    std::vector<float> block_left;
    std::vector<float> block_right;
    std::vector<LiveMidiEvent> block_events;
    try {
        block_left.resize(config.block_size, 0.0F);
        block_right.resize(config.block_size, 0.0F);
    } catch (const std::bad_alloc&) {
        return make_render_oom_error();
    }

    report = RenderReport{};
    report.eot_frame = schedule.eot_frame;

    const std::uint64_t tail_budget =
        std::min(config.max_tail_frames, config.max_render_frames - schedule.eot_frame);

    std::uint64_t current_frame = 0U;
    std::size_t event_index = 0U;
    bool eot_handled = false;

    for (;;) {
        block_events.clear();
        if (!eot_handled) {
            while (event_index < schedule.events.size() &&
                   schedule.events[event_index].frame == current_frame) {
                try {
                    block_events.push_back(to_live_event(schedule.events[event_index]));
                } catch (const std::bad_alloc&) {
                    return make_render_oom_error();
                }
                ++event_index;
            }
        }

        std::uint64_t chunk_u64 = 0U;
        if (!eot_handled) {
            if (current_frame == schedule.eot_frame) {
                // Apply any events scheduled right at eot_frame before EOT release.
                if (!block_events.empty()) {
                    // Render 0 frames? No: apply events by splitting or handling EOT after events.
                    // Wait: in original offline_renderer, events at eot_frame are applied,
                    // peak_active_voices is updated, then apply_eot_sequence runs, then tail check!
                }
                // Let's preserve exact order: apply events at eot_frame, then EOT sequence!
            }
            const std::uint64_t next_frame =
                (event_index < schedule.events.size())
                    ? std::min(schedule.events[event_index].frame, schedule.eot_frame)
                    : schedule.eot_frame;
            if (current_frame < schedule.eot_frame) {
                chunk_u64 = std::min<std::uint64_t>(
                    static_cast<std::uint64_t>(config.block_size),
                    next_frame - current_frame);
            }
        }

        if (!eot_handled && current_frame == schedule.eot_frame) {
            if (!block_events.empty()) {
                RenderBlockTelemetry ev_tel{};
                if (!session.apply_events(block_events, ev_tel)) {
                    return map_session_error(
                        SamplerSessionError{ev_tel.error_code, "SamplerSession event error"});
                }
                report.stolen_voice_count += ev_tel.stolen_voice_count;
                report.no_zone_match_count += ev_tel.no_zone_match_count;
                report.ambiguous_zone_count += ev_tel.ambiguous_zone_count;
                report.voice_id_exhausted_count += ev_tel.voice_id_exhausted_count;
                report.peak_active_voices =
                    std::max(report.peak_active_voices, ev_tel.peak_active_voices);
                block_events.clear();
            }
            eot_handled = true;
            if (config.auto_all_notes_off_at_eot) {
                session.apply_eot_release(
                    report.stolen_voice_count, report.voice_id_exhausted_count);
            }
            report.peak_active_voices =
                std::max(report.peak_active_voices, session.active_voice_count());
        }

        if (eot_handled) {
            const std::uint64_t tail_done = current_frame - schedule.eot_frame;
            const bool pending = session.has_pending_tail();
            if (!pending || tail_done >= tail_budget) {
                report.tail_budget_exhausted = pending && (tail_done >= tail_budget);
                report.tail_frames = tail_done;
                report.rendered_frames = current_frame;
                return RenderError{};
            }
            const std::uint64_t remaining_tail =
                tail_budget - (current_frame - schedule.eot_frame);
            chunk_u64 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(config.block_size),
                remaining_tail);
            if (session.active_voice_count() == 0U) {
                const std::uint64_t conv_tail = session.max_pending_convolution_tail_frames();
                if (conv_tail > 0U) {
                    chunk_u64 = std::min<std::uint64_t>(chunk_u64, conv_tail);
                }
            }
        }

        const std::size_t chunk = static_cast<std::size_t>(chunk_u64);
        const std::span<float> left_span(block_left.data(), chunk);
        const std::span<float> right_span(block_right.data(), chunk);

        // If a single offline frame contains more than kMaxEventsPerRenderBlock events,
        // apply them in bounded batches in exact order before rendering the audio segment,
        // preserving the real-time 256-event bound on render_block() without dropping events.
        if (block_events.size() > kMaxEventsPerRenderBlock) {
            std::size_t batch_offset = 0U;
            while (batch_offset < block_events.size()) {
                const std::size_t batch_count = std::min<std::size_t>(
                    kMaxEventsPerRenderBlock,
                    block_events.size() - batch_offset);
                RenderBlockTelemetry ev_tel{};
                if (!session.apply_events(
                        std::span<const LiveMidiEvent>(
                            block_events.data() + batch_offset, batch_count),
                        ev_tel)) {
                    return map_session_error(
                        SamplerSessionError{ev_tel.error_code, "SamplerSession event error"});
                }
                report.stolen_voice_count += ev_tel.stolen_voice_count;
                report.no_zone_match_count += ev_tel.no_zone_match_count;
                report.ambiguous_zone_count += ev_tel.ambiguous_zone_count;
                report.voice_id_exhausted_count += ev_tel.voice_id_exhausted_count;
                report.peak_active_voices =
                    std::max(report.peak_active_voices, ev_tel.peak_active_voices);
                batch_offset += batch_count;
            }
            block_events.clear();
        }

        RenderBlockTelemetry telemetry{};
        if (!session.render_block(block_events, left_span, right_span, telemetry)) {
            return map_session_error(
                SamplerSessionError{telemetry.error_code, "SamplerSession render error"});
        }

        report.stolen_voice_count += telemetry.stolen_voice_count;
        report.clipped_sample_count += telemetry.clipped_sample_count;
        report.no_zone_match_count += telemetry.no_zone_match_count;
        report.ambiguous_zone_count += telemetry.ambiguous_zone_count;
        report.voice_id_exhausted_count += telemetry.voice_id_exhausted_count;
        report.peak_active_voices =
            std::max(report.peak_active_voices, telemetry.peak_active_voices);

        const RenderError emit_err = emit_block(current_frame, left_span, right_span);
        if (emit_err.code != RenderErrorCode::None) {
            return emit_err;
        }

        current_frame += chunk_u64;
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
