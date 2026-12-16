#pragma once
#include <array>
#include <cstddef>
#include <memory>
#include <optional>

namespace atrium::wallpaper {
using Spectrum = std::array<float, 128>;

// The page sees only these 64 monotonically ordered bands per channel, never PCM.
class Analyzer {
public:
    static constexpr size_t kSamples = 2048;
    void Push(float left, float right);
    Spectrum Analyze(unsigned sampleRate) const;

private:
    std::array<float, kSamples> left_{}, right_{};
    size_t cursor_{};
};

// One shared, non-blocking playback loopback stream for all visible displays.
// Created only after the user explicitly enables it for the selected project.
class PlaybackSpectrum {
public:
    PlaybackSpectrum();
    ~PlaybackSpectrum();
    PlaybackSpectrum(const PlaybackSpectrum&) = delete;
    PlaybackSpectrum& operator=(const PlaybackSpectrum&) = delete;
    std::optional<Spectrum> Poll();
    bool Ready() const;

private:
    struct Stream;
    std::unique_ptr<Stream> stream_;
    unsigned long long retryAt_ = 0;
};
} // namespace atrium::wallpaper
