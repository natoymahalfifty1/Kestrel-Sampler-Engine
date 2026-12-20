#include "kestrel/resampler_table.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <new>
#include <numbers>

namespace kestrel {

namespace {

[[nodiscard]] double sinc(const double x) noexcept {
    if (x == 0.0) {
        return 1.0;
    }
    const double px = std::numbers::pi * x;
    return std::sin(px) / px;
}

[[nodiscard]] double bessel_i0(const double z) noexcept {
    double sum = 1.0;
    double term = 1.0;
    const double y = z * z * 0.25;
    for (int m = 1; m <= 39; ++m) {
        term *= y / (static_cast<double>(m) * static_cast<double>(m));
        sum += term;
        if (term < 1e-16 * sum) {
            break;
        }
    }
    return sum;
}

[[nodiscard]] double kaiser_window(const double u, const double beta, const double i0_beta) noexcept {
    const double clamped = std::clamp(u, 0.0, 1.0);
    const double r = 2.0 * clamped - 1.0;
    const double arg = beta * std::sqrt(std::max(0.0, 1.0 - r * r));
    return bessel_i0(arg) / i0_beta;
}

} // namespace

void ResamplerTable::populate() noexcept {
    const double i0_beta = bessel_i0(kSincKaiserBeta);
    for (std::size_t band = 0U; band < kSincCutoffBands; ++band) {
        const double fc = band_cutoff(band);
        for (std::size_t phase = 0U; phase < kSincPhases; ++phase) {
            const double mu = static_cast<double>(phase) / static_cast<double>(kSincPhases);
            std::array<double, kSincTaps> raw{};
            double sum = 0.0;
            for (std::size_t k = 0U; k < kSincTaps; ++k) {
                const double rel = static_cast<double>(k) - 15.0;
                const double x = rel - mu;
                const double u = (x + 16.0) / 32.0;
                const double w = kaiser_window(u, kSincKaiserBeta, i0_beta);
                const double val = w * (2.0 * fc) * sinc(2.0 * fc * x);
                raw[k] = val;
                sum += val;
            }
            const double inv_sum = (sum != 0.0 && std::isfinite(sum)) ? (1.0 / sum) : 1.0;
            for (std::size_t k = 0U; k < kSincTaps; ++k) {
                bands_[band][phase][k] = static_cast<float>(raw[k] * inv_sum);
            }
        }
    }
}

std::unique_ptr<const ResamplerTable> ResamplerTable::create() noexcept {
    ResamplerTable* raw = new (std::nothrow) ResamplerTable();
    if (raw == nullptr) {
        return nullptr;
    }
    raw->populate();
    return std::unique_ptr<const ResamplerTable>(raw);
}

} // namespace kestrel
