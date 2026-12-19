#pragma once

#include <cstddef>
#include <vector>

namespace kestrel {

/// Preallocated planar float audio storage.
/// Construct or resize this away from the real-time audio callback.
class AudioBuffer final {
public:
    AudioBuffer() = default;
    AudioBuffer(std::size_t channels, std::size_t frames);

    void resize(std::size_t channels, std::size_t frames);
    void clear() noexcept;

    [[nodiscard]] std::size_t channel_count() const noexcept { return channels_; }
    [[nodiscard]] std::size_t frame_count() const noexcept { return frames_; }

    [[nodiscard]] float* channel_data(std::size_t channel);
    [[nodiscard]] const float* channel_data(std::size_t channel) const;

    [[nodiscard]] float sample(std::size_t channel, std::size_t frame) const;
    void set_sample(std::size_t channel, std::size_t frame, float value);

private:
    std::size_t channels_{0};
    std::size_t frames_{0};
    std::vector<float> samples_;
};

} // namespace kestrel
