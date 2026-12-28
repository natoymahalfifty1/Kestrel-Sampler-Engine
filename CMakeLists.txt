cmake_minimum_required(VERSION 3.20)

project(KestrelSamplerEngine
    VERSION 0.1.0
    DESCRIPTION "Portable multisample instrument engine"
    LANGUAGES CXX
)

option(KESTREL_BUILD_TESTS "Build Kestrel unit tests" ON)

add_library(kestrel_core
    src/audio_analysis.cpp
    src/audio_buffer.cpp
    src/bus_mixer.cpp
    src/convolution_ir.cpp
    src/dsp_compressor.cpp
    src/dsp_convolution.cpp
    src/dsp_eq.cpp
    src/dsp_fft.cpp
    src/filter_svf.cpp
    src/global_audio_memory_budget.cpp
    src/instrument_manifest.cpp
    src/json_parser.cpp
    src/live_session_controller.cpp
    src/midi_file.cpp
    src/midi_scheduler.cpp
    src/offline_renderer.cpp
    src/resampler_table.cpp
    src/sample_bank.cpp
    src/sample_cursor.cpp
    src/sampler_session.cpp
    src/voice_engine.cpp
    src/wav_reader.cpp
    src/wav_writer.cpp
    src/zone_selector.cpp
)

target_include_directories(kestrel_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(kestrel_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(kestrel_core PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(kestrel_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(WIN32)
    add_library(kestrel_platform_windows
        src/platform_windows/wasapi_audio_device.cpp
        src/platform_windows/winmm_midi_device.cpp
    )
    target_include_directories(kestrel_platform_windows
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_link_libraries(kestrel_platform_windows
        PUBLIC
            kestrel_core
        PRIVATE
            ole32
            avrt
            winmm
    )
    target_compile_features(kestrel_platform_windows PUBLIC cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_platform_windows PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_platform_windows PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()

if(KESTREL_BUILD_TESTS)
    enable_testing()
    find_package(Threads REQUIRED)

    add_executable(kestrel_core_tests
        tests/audio_buffer_tests.cpp
    )
    target_link_libraries(kestrel_core_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_core_tests PRIVATE cxx_std_20)

    if(MSVC)
        target_compile_options(kestrel_core_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_core_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_test(NAME kestrel_core_tests COMMAND kestrel_core_tests)

    add_executable(kestrel_wav_reader_tests
        tests/wav_reader_tests.cpp
    )
    target_link_libraries(kestrel_wav_reader_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_wav_reader_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_wav_reader_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_wav_reader_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_wav_reader_tests COMMAND kestrel_wav_reader_tests)

    add_executable(kestrel_manifest_tests
        tests/instrument_manifest_tests.cpp
    )
    target_link_libraries(kestrel_manifest_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_manifest_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_manifest_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_manifest_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_manifest_tests COMMAND kestrel_manifest_tests)

    add_executable(kestrel_zone_selector_tests
        tests/zone_selector_tests.cpp
    )
    target_link_libraries(kestrel_zone_selector_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_zone_selector_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_zone_selector_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_zone_selector_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_zone_selector_tests COMMAND kestrel_zone_selector_tests)

    add_executable(kestrel_voice_engine_tests
        tests/voice_engine_tests.cpp
    )
    target_link_libraries(kestrel_voice_engine_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_voice_engine_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_voice_engine_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_voice_engine_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_voice_engine_tests COMMAND kestrel_voice_engine_tests)

    add_executable(kestrel_bounded_arena_tests
        tests/bounded_arena_tests.cpp
    )
    target_include_directories(kestrel_bounded_arena_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_compile_features(kestrel_bounded_arena_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_bounded_arena_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_bounded_arena_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_bounded_arena_tests COMMAND kestrel_bounded_arena_tests)

    add_executable(kestrel_sample_bank_tests
        tests/sample_bank_tests.cpp
    )
    target_link_libraries(kestrel_sample_bank_tests PRIVATE kestrel_core Threads::Threads)
    target_compile_features(kestrel_sample_bank_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_sample_bank_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_sample_bank_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_sample_bank_tests COMMAND kestrel_sample_bank_tests)

    add_executable(kestrel_midi_file_tests
        tests/midi_file_tests.cpp
    )
    target_link_libraries(kestrel_midi_file_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_midi_file_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_midi_file_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_midi_file_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_midi_file_tests COMMAND kestrel_midi_file_tests)

    add_executable(kestrel_midi_scheduler_tests
        tests/midi_scheduler_tests.cpp
    )
    target_link_libraries(kestrel_midi_scheduler_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_midi_scheduler_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_midi_scheduler_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_midi_scheduler_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_midi_scheduler_tests COMMAND kestrel_midi_scheduler_tests)

    add_executable(kestrel_sample_cursor_tests
        tests/sample_cursor_tests.cpp
    )
    target_link_libraries(kestrel_sample_cursor_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_sample_cursor_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_sample_cursor_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_sample_cursor_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_sample_cursor_tests COMMAND kestrel_sample_cursor_tests)

    add_executable(kestrel_wav_writer_tests
        tests/wav_writer_tests.cpp
    )
    target_link_libraries(kestrel_wav_writer_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_wav_writer_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_wav_writer_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_wav_writer_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_wav_writer_tests COMMAND kestrel_wav_writer_tests)

    add_executable(kestrel_offline_renderer_tests
        tests/offline_renderer_tests.cpp
    )
    target_link_libraries(kestrel_offline_renderer_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_offline_renderer_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_offline_renderer_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_offline_renderer_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_offline_renderer_tests COMMAND kestrel_offline_renderer_tests)

    add_executable(kestrel_audio_analysis_tests
        tests/audio_analysis_tests.cpp
    )
    target_link_libraries(kestrel_audio_analysis_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_audio_analysis_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_audio_analysis_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_audio_analysis_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_audio_analysis_tests COMMAND kestrel_audio_analysis_tests)

    add_executable(kestrel_golden_reference_tests
        tests/golden_reference_tests.cpp
    )
    target_link_libraries(kestrel_golden_reference_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_golden_reference_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_golden_reference_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_golden_reference_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_golden_reference_tests COMMAND kestrel_golden_reference_tests)

    add_executable(kestrel_extended_listening_tests
        tests/extended_listening_tests.cpp
    )
    target_link_libraries(kestrel_extended_listening_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_extended_listening_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_extended_listening_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_extended_listening_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_extended_listening_tests COMMAND kestrel_extended_listening_tests)

    add_executable(kestrel_windowed_sinc_tests
        tests/windowed_sinc_tests.cpp
    )
    target_link_libraries(kestrel_windowed_sinc_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_windowed_sinc_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_windowed_sinc_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_windowed_sinc_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_windowed_sinc_tests COMMAND kestrel_windowed_sinc_tests)

    add_executable(kestrel_velocity_curve_tests
        tests/velocity_curve_tests.cpp
    )
    target_link_libraries(kestrel_velocity_curve_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_velocity_curve_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_velocity_curve_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_velocity_curve_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_velocity_curve_tests COMMAND kestrel_velocity_curve_tests)

    add_executable(kestrel_filter_svf_tests
        tests/filter_svf_tests.cpp
    )
    target_link_libraries(kestrel_filter_svf_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_filter_svf_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_filter_svf_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_filter_svf_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_filter_svf_tests COMMAND kestrel_filter_svf_tests)

    add_executable(kestrel_bus_mixer_tests
        tests/bus_mixer_tests.cpp
    )
    target_link_libraries(kestrel_bus_mixer_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_bus_mixer_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_bus_mixer_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_bus_mixer_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_bus_mixer_tests COMMAND kestrel_bus_mixer_tests)

    add_executable(kestrel_dsp_eq_tests
        tests/dsp_eq_tests.cpp
    )
    target_link_libraries(kestrel_dsp_eq_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_dsp_eq_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_dsp_eq_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_dsp_eq_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_dsp_eq_tests COMMAND kestrel_dsp_eq_tests)

    add_executable(kestrel_dsp_compressor_tests
        tests/dsp_compressor_tests.cpp
    )
    target_link_libraries(kestrel_dsp_compressor_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_dsp_compressor_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_dsp_compressor_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_dsp_compressor_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_dsp_compressor_tests COMMAND kestrel_dsp_compressor_tests)

    add_executable(kestrel_dsp006_aux_listening_tests
        tests/dsp006_aux_listening_tests.cpp
    )
    target_link_libraries(kestrel_dsp006_aux_listening_tests PRIVATE kestrel_core)
    target_compile_definitions(kestrel_dsp006_aux_listening_tests PRIVATE
        KESTREL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_compile_features(kestrel_dsp006_aux_listening_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_dsp006_aux_listening_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_dsp006_aux_listening_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_dsp006_aux_listening_tests COMMAND kestrel_dsp006_aux_listening_tests)

    add_executable(kestrel_dsp_fft_tests
        tests/dsp_fft_tests.cpp
    )
    target_link_libraries(kestrel_dsp_fft_tests PRIVATE kestrel_core)
    target_include_directories(kestrel_dsp_fft_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_features(kestrel_dsp_fft_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_dsp_fft_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_dsp_fft_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_dsp_fft_tests COMMAND kestrel_dsp_fft_tests)

    add_executable(kestrel_convolution_ir_tests
        tests/convolution_ir_tests.cpp
    )
    target_link_libraries(kestrel_convolution_ir_tests PRIVATE kestrel_core)
    target_include_directories(kestrel_convolution_ir_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_features(kestrel_convolution_ir_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_convolution_ir_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_convolution_ir_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_convolution_ir_tests COMMAND kestrel_convolution_ir_tests)

    add_executable(kestrel_dsp_convolution_tests
        tests/dsp_convolution_tests.cpp
    )
    target_link_libraries(kestrel_dsp_convolution_tests PRIVATE kestrel_core)
    target_include_directories(kestrel_dsp_convolution_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_features(kestrel_dsp_convolution_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_dsp_convolution_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_dsp_convolution_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_dsp_convolution_tests COMMAND kestrel_dsp_convolution_tests)

    add_executable(kestrel_dsp007_convolution_listening_tests
        tests/dsp007_convolution_listening_tests.cpp
    )
    target_link_libraries(kestrel_dsp007_convolution_listening_tests PRIVATE kestrel_core)
    target_compile_definitions(kestrel_dsp007_convolution_listening_tests PRIVATE
        KESTREL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_compile_features(kestrel_dsp007_convolution_listening_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_dsp007_convolution_listening_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_dsp007_convolution_listening_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_dsp007_convolution_listening_tests COMMAND kestrel_dsp007_convolution_listening_tests)

    add_executable(kestrel_spsc_ring_buffer_tests
        tests/spsc_ring_buffer_tests.cpp
    )
    target_link_libraries(kestrel_spsc_ring_buffer_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_spsc_ring_buffer_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_spsc_ring_buffer_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_spsc_ring_buffer_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_spsc_ring_buffer_tests COMMAND kestrel_spsc_ring_buffer_tests)

    add_executable(kestrel_sampler_session_tests
        tests/sampler_session_tests.cpp
    )
    target_link_libraries(kestrel_sampler_session_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_sampler_session_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_sampler_session_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_sampler_session_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_sampler_session_tests COMMAND kestrel_sampler_session_tests)

    add_executable(kestrel_live_session_controller_tests
        tests/live_session_controller_tests.cpp
    )
    target_link_libraries(kestrel_live_session_controller_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_live_session_controller_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_live_session_controller_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_live_session_controller_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_live_session_controller_tests COMMAND kestrel_live_session_controller_tests)

    add_executable(kestrel_global_audio_memory_budget_tests
        tests/global_audio_memory_budget_tests.cpp
    )
    target_link_libraries(kestrel_global_audio_memory_budget_tests PRIVATE kestrel_core Threads::Threads)
    target_compile_features(kestrel_global_audio_memory_budget_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kestrel_global_audio_memory_budget_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_global_audio_memory_budget_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME kestrel_global_audio_memory_budget_tests COMMAND kestrel_global_audio_memory_budget_tests)

    if(WIN32)
        add_executable(kestrel_platform_windows_tests
            tests/platform_windows_tests.cpp
        )
        target_link_libraries(kestrel_platform_windows_tests PRIVATE kestrel_platform_windows)
        target_compile_features(kestrel_platform_windows_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(kestrel_platform_windows_tests PRIVATE /W4 /WX /permissive-)
        else()
            target_compile_options(kestrel_platform_windows_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(NAME kestrel_platform_windows_tests COMMAND kestrel_platform_windows_tests)
    endif()
endif()
