#include "spectrum.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace atrium::wallpaper {
namespace {
using Complex = std::complex<float>;
constexpr size_t N = Analyzer::kSamples;
constexpr float Tau = 2.0f * std::numbers::pi_v<float>;
using Samples = std::array<float, N>;
const auto& Window()
{
    static const auto values = [] {
        Samples window{};
        for (size_t i = 0; i < N; ++i)
            window[i] = 0.5f - 0.5f * std::cos(Tau * static_cast<float>(i) / static_cast<float>(N - 1));
        return window;
    }();
    return values;
}

void Transform(std::array<Complex, N>& a)
{
    for (size_t i = 1, j = 0; i < N; ++i) {
        size_t bit = N >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t width = 2; width <= N; width *= 2) {
        const auto root = std::polar(1.0f, -Tau / static_cast<float>(width));
        for (size_t i = 0; i < N; i += width) {
            Complex w = 1.0f;
            for (size_t j = 0; j < width / 2; ++j, w *= root) {
                const auto u = a[i + j], v = w * a[i + j + width / 2];
                a[i + j] = u + v;
                a[i + j + width / 2] = u - v;
            }
        }
    }
}

// Recover two real spectra from a single transform of L+iR using conjugate symmetry.
// The magnitude of R is unchanged by the factor -i, so it can be omitted.
Spectrum StereoBands(const std::array<Complex, N>& a, unsigned rate)
{
    Spectrum bins{};
    // Narrow bins for bass. Ignore DC and frequencies beyond 20 kHz.
    const double range = std::min(20000.0, rate / 2.0) * N / rate;
    size_t first = 1;
    for (size_t i = 0; i < 64; ++i) {
        const auto end = std::min(N / 2 + 1, std::max(first + 1, static_cast<size_t>(std::round(std::pow(range, (i + 1.0) / 64)))));
        float left = 0, right = 0;
        for (size_t j = first; j < end; ++j) {
            const auto mirror = std::conj(a[N - j]);
            left = std::max(left, std::norm(a[j] + mirror));
            right = std::max(right, std::norm(a[j] - mirror));
        }
        bins[i] = std::min(1.0f, std::sqrt(left) * (2.0f / N));
        bins[64 + i] = std::min(1.0f, std::sqrt(right) * (2.0f / N));
        first = end;
    }
    return bins;
}
} // namespace

void Analyzer::Push(float left, float right)
{
    left_[cursor_] = std::isfinite(left) ? std::clamp(left, -1.0f, 1.0f) : 0.0f;
    right_[cursor_] = std::isfinite(right) ? std::clamp(right, -1.0f, 1.0f) : 0.0f;
    cursor_ = (cursor_ + 1) % N;
}

Spectrum Analyzer::Analyze(unsigned sampleRate) const
{
    if (!sampleRate)
        return {};
    std::array<Complex, N> samples{};
    const auto& window = Window();
    for (size_t i = 0; i < N; ++i) {
        const auto j = (cursor_ + i) % N;
        samples[i] = Complex(left_[j], right_[j]) * window[i];
    }
    Transform(samples);
    return StereoBands(samples, sampleRate);
}
} // namespace atrium::wallpaper
