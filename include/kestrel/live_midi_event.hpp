#pragma once

#include <cstdint>
#include <type_traits>

namespace kestrel {

inline constexpr std::size_t kDefaultMidiEventQueueCapacity = 2048U;
inline constexpr std::size_t kMaxEventsPerRenderBlock = 256U;

enum class LiveMidiEventType : std::uint8_t {
    NoteOn = 0,
    NoteOff,
    SustainPedal,
    PitchBend,
    AllSoundOff,
    AllNotesOff,
};

struct LiveMidiEvent final {
    std::uint64_t target_frame{0U};
    std::uint64_t generation{1U};
    LiveMidiEventType type{LiveMidiEventType::NoteOn};
    std::uint8_t channel{0U};
    std::uint8_t data1{0U};
    std::uint8_t data2{0U};
};

static_assert(std::is_trivially_copyable_v<LiveMidiEvent>);
static_assert(std::is_standard_layout_v<LiveMidiEvent>);
static_assert(std::is_trivially_destructible_v<LiveMidiEvent>);

} // namespace kestrel
