#include "kestrel/audio_buffer.hpp"

#include <cmath>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_dimensions_and_zero_initialization() {
    const kestrel::AudioBuffer buffer(2, 64);
    require(buffer.channel_count() == 2, "channel count mismatch");
    require(buffer.frame_count() == 64, "frame count mismatch");
    require(buffer.sample(0, 0) == 0.0F, "buffer must start silent");
    require(buffer.sample(1, 63) == 0.0F, "buffer must start silent");
}

void test_planar_channel_access() {
    kestrel::AudioBuffer buffer(2, 4);
    buffer.set_sample(0, 2, 0.25F);
    buffer.set_sample(1, 2, -0.5F);

    require(std::abs(buffer.sample(0, 2) - 0.25F) < 1.0e-7F,
            "left channel sample mismatch");
    require(std::abs(buffer.sample(1, 2) + 0.5F) < 1.0e-7F,
            "right channel sample mismatch");
    require(buffer.channel_data(0)[2] == 0.25F, "channel pointer mismatch");
}

void test_clear() {
    kestrel::AudioBuffer buffer(2, 8);
    buffer.set_sample(0, 0, 1.0F);
    buffer.set_sample(1, 7, -1.0F);
    buffer.clear();

    require(buffer.sample(0, 0) == 0.0F, "clear failed on channel 0");
    require(buffer.sample(1, 7) == 0.0F, "clear failed on channel 1");
}

void test_invalid_indices() {
    kestrel::AudioBuffer buffer(2, 8);

    bool channel_threw = false;
    try {
        (void)buffer.channel_data(2);
    } catch (const std::out_of_range&) {
        channel_threw = true;
    }
    require(channel_threw, "invalid channel must throw");

    bool frame_threw = false;
    try {
        (void)buffer.sample(0, 8);
    } catch (const std::out_of_range&) {
        frame_threw = true;
    }
    require(frame_threw, "invalid frame must throw");
}

void test_make_empty() {
    kestrel::AudioBuffer empty_mono = kestrel::AudioBuffer::make_empty(1U);
    require(empty_mono.channel_count() == 1U, "empty mono channel count mismatch");
    require(empty_mono.frame_count() == 0U, "empty mono frame count must be 0");
    // Exercise const and non-const channel_data() without dereferencing.
    (void)empty_mono.channel_data(0U);
    (void)static_cast<const kestrel::AudioBuffer&>(empty_mono).channel_data(0U);
    bool mono_oob = false;
    try {
        (void)empty_mono.channel_data(1U);
    } catch (const std::out_of_range&) {
        mono_oob = true;
    }
    require(mono_oob, "empty mono channel_data(1) must throw std::out_of_range");

    kestrel::AudioBuffer empty_stereo = kestrel::AudioBuffer::make_empty(2U);
    require(empty_stereo.channel_count() == 2U, "empty stereo channel count mismatch");
    require(empty_stereo.frame_count() == 0U, "empty stereo frame count must be 0");
    (void)empty_stereo.channel_data(0U);
    (void)empty_stereo.channel_data(1U);
    (void)static_cast<const kestrel::AudioBuffer&>(empty_stereo).channel_data(0U);
    (void)static_cast<const kestrel::AudioBuffer&>(empty_stereo).channel_data(1U);
    bool stereo_oob = false;
    try {
        (void)static_cast<const kestrel::AudioBuffer&>(empty_stereo).channel_data(2U);
    } catch (const std::out_of_range&) {
        stereo_oob = true;
    }
    require(stereo_oob, "empty stereo channel_data(2) must throw std::out_of_range");

    auto expect_invalid = [](const std::size_t ch) {
        bool threw = false;
        try {
            (void)kestrel::AudioBuffer::make_empty(ch);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        require(threw, "make_empty must reject unsupported channel count");
    };
    expect_invalid(0U);
    expect_invalid(3U);

    // Existing resize / constructor behavior remains unchanged.
    bool ctor_threw = false;
    try {
        const kestrel::AudioBuffer bad(2U, 0U);
        (void)bad;
    } catch (const std::invalid_argument&) {
        ctor_threw = true;
    }
    require(ctor_threw, "AudioBuffer(2, 0) must still throw std::invalid_argument");
}

} // namespace

int main() {
    try {
        test_dimensions_and_zero_initialization();
        test_planar_channel_access();
        test_clear();
        test_invalid_indices();
        test_make_empty();
        std::cout << "All AudioBuffer tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}
