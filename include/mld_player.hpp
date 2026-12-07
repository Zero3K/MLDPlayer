#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mld {

struct Note {
    double startSeconds = 0.0;
    double durationSeconds = 0.0;
    std::uint8_t channel = 0;
    std::uint8_t key = 0;
    std::uint8_t velocity = 0;
    std::uint8_t instrument = 0;
    std::uint8_t pan = 64;
    std::uint8_t volume = 100;
    bool percussion = false;
};

struct AudioClip {
    std::vector<std::int16_t> monoSamples;
};

struct SampledVoice {
    double startSeconds = 0.0;
    std::uint8_t channel = 0;
    std::uint8_t clip = 0;
    std::uint8_t level = 127;
    std::uint8_t pan = 64;
};

struct ModulationChange {
    double timeSeconds = 0.0;
    std::uint8_t channel = 0;
    std::uint8_t depth = 0;
};

struct Song {
    std::string title;
    std::vector<Note> notes;
    std::vector<AudioClip> audioClips;
    std::vector<SampledVoice> sampledVoices;
    std::vector<ModulationChange> modulationChanges;
    double durationSeconds = 0.0;
    bool loopsForeverFromStart = false;
    double loopEndSeconds = 0.0;
};

struct Wave {
    std::uint32_t sampleRate = 22050;
    std::vector<std::int16_t> stereoSamples;

    std::vector<std::uint8_t> toBytes() const;
};

Song parse(const std::vector<std::uint8_t>& bytes);
Wave render(const Song& song, bool loop = false);

} // namespace mld
