#pragma once

#include "kestrel/bus_mixer.hpp"

#include <cstddef>

namespace kestrel::detail {

[[nodiscard]] BusMixerError allocate_bus_mixer_state_with_budget(
    const BusRoutingPlan& plan,
    std::size_t max_voices,
    std::size_t block_size,
    std::size_t max_scratch_bytes,
    std::size_t max_convolution_state_bytes,
    BusMixerState& out_state);

} // namespace kestrel::detail
