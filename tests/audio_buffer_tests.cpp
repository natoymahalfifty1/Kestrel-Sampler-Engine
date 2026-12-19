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

} // namespace

int main() {
    try {
        test_dimensions_and_zero_initialization();
        test_planar_channel_access();
        test_clear();
        test_invalid_indices();
        std::cout << "All AudioBuffer tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}
