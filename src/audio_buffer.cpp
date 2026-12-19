#include "kestrel/audio_buffer.hpp"

#include <algorithm>
#include <stdexcept>

namespace kestrel {

AudioBuffer::AudioBuffer(const std::size_t channels, const std::size_t frames) {
    resize(channels, frames);
}

AudioBuffer AudioBuffer::make_empty(const std::size_t channels) {
    if (channels != 1U && channels != 2U) {
        throw std::invalid_argument("AudioBuffer::make_empty channel count must be 1 or 2");
    }
    AudioBuffer buffer;
    buffer.channels_ = channels;
    buffer.frames_ = 0U;
    return buffer;
}

void AudioBuffer::resize(const std::size_t channels, const std::size_t frames) {
    if (channels == 0 || frames == 0) {
        throw std::invalid_argument("AudioBuffer dimensions must be non-zero");
    }
    if (channels > samples_.max_size() / frames) {
        throw std::length_error("AudioBuffer dimensions exceed maximum storage");
    }

    channels_ = channels;
    frames_ = frames;
    samples_.assign(channels_ * frames_, 0.0F);
}

void AudioBuffer::clear() noexcept {
    std::fill(samples_.begin(), samples_.end(), 0.0F);
}

float* AudioBuffer::channel_data(const std::size_t channel) {
    if (channel >= channels_) {
        throw std::out_of_range("AudioBuffer channel out of range");
    }
    if (frames_ == 0U) {
        return samples_.data();
    }
    return samples_.data() + (channel * frames_);
}

const float* AudioBuffer::channel_data(const std::size_t channel) const {
    if (channel >= channels_) {
        throw std::out_of_range("AudioBuffer channel out of range");
    }
    if (frames_ == 0U) {
        return samples_.data();
    }
    return samples_.data() + (channel * frames_);
}

float AudioBuffer::sample(const std::size_t channel, const std::size_t frame) const {
    if (channel >= channels_ || frame >= frames_) {
        throw std::out_of_range("AudioBuffer sample index out of range");
    }
    return samples_[channel * frames_ + frame];
}

void AudioBuffer::set_sample(
    const std::size_t channel,
    const std::size_t frame,
    const float value) {
    if (channel >= channels_ || frame >= frames_) {
        throw std::out_of_range("AudioBuffer sample index out of range");
    }
    samples_[channel * frames_ + frame] = value;
}

} // namespace kestrel
