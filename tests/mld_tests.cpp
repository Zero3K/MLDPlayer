#include "mld_player.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void be16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void be32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void text(std::vector<std::uint8_t>& out, const char* value) {
    for (; *value; ++value) out.push_back(static_cast<std::uint8_t>(*value));
}

double level(const mld::Wave& wave) {
    double sum = 0.0;
    for (const auto sample : wave.stereoSamples) {
        const auto value = static_cast<double>(sample) / 32768.0;
        sum += value * value;
    }
    return wave.stereoSamples.empty()
        ? 0.0
        : std::sqrt(sum / wave.stereoSamples.size());
}

std::vector<std::uint8_t> fixture(bool infiniteLoop = true,
                                  std::uint8_t bank = 0,
                                  std::uint8_t program = 0,
                                  bool drum = false,
                                  bool modulation = false,
                                  const std::vector<std::uint8_t>& extraEvents = {}) {
    std::vector<std::uint8_t> info;
    text(info, "note");
    be16(info, 2);
    be16(info, 1);
    text(info, "titl");
    be16(info, 4);
    text(info, "Test");

    std::vector<std::uint8_t> track{
        0, 0xff, 0xdd, 0,
        0, 0xff, 0xc3, 120,
        0, 0xff, 0xba, static_cast<std::uint8_t>(drum ? 9 : 0),
        0, 0xff, 0xe1, static_cast<std::uint8_t>(bank | (drum ? 0x40 : 0)),
        0, 0xff, 0xe0, static_cast<std::uint8_t>(program | (drum ? 0x40 : 0)),
        0, static_cast<std::uint8_t>(12 | (drum ? 0x40 : 0)), 48, 0xfc
    };
    track.insert(track.end(), extraEvents.begin(), extraEvents.end());
    if (modulation) {
        track.insert(track.end(), {6, 0xff, 0xea, 63});
    }
    const auto loopDelta = static_cast<std::uint8_t>(modulation ? 6 : 12);
    track.insert(track.end(), {
        loopDelta, 0xff, 0xdd, static_cast<std::uint8_t>(infiniteLoop ? 1 : 5),
        0, 0xff, 0xdf, 0
    });
    std::vector<std::uint8_t> file;
    text(file, "melo");
    be32(file, 0);
    be16(file, static_cast<std::uint16_t>(3 + info.size()));
    be16(file, 0x0101);
    file.push_back(1);
    file.insert(file.end(), info.begin(), info.end());
    text(file, "trac");
    be32(file, static_cast<std::uint32_t>(track.size()));
    file.insert(file.end(), track.begin(), track.end());
    const auto dataLength = static_cast<std::uint32_t>(file.size() - 8);
    file[4] = static_cast<std::uint8_t>(dataLength >> 24);
    file[5] = static_cast<std::uint8_t>(dataLength >> 16);
    file[6] = static_cast<std::uint8_t>(dataLength >> 8);
    file[7] = static_cast<std::uint8_t>(dataLength);
    return file;
}

} // namespace

int main(int argc, char** argv) {
    const auto song = mld::parse(fixture());
    require(song.title == "Test", "title did not parse");
    require(song.notes.size() == 1, "note count did not parse");
    require(song.notes.front().key == 57, "note pitch did not parse");
    require(song.notes.front().velocity == 126, "note velocity did not parse");
    require(song.notes.front().instrument == 0, "instrument did not parse");
    const auto mapped = mld::parse(fixture(true, 3, 17));
    require(mapped.notes.front().instrument == 81,
            "instrument mapping lost high bank information");
    const auto mappedEvenBank = mld::parse(fixture(true, 2, 38));
    require(mappedEvenBank.notes.front().instrument == 38,
            "instrument mapping lost an even non-default bank");
    const auto drum = mld::parse(fixture(true, 2, 0, true));
    require(drum.notes.front().percussion && drum.notes.front().key == 47,
            "drum mode and pitch were not preserved");
    const auto modulated = mld::parse(fixture(true, 0, 0, false, true));
    require(modulated.modulationChanges.size() == 1 &&
                modulated.modulationChanges.front().channel == 0 &&
                modulated.modulationChanges.front().depth == 63 &&
                std::abs(modulated.modulationChanges.front().timeSeconds - 0.0625) < 1e-9,
            "modulation control event was not retained");
    require(song.notes.front().startSeconds == 0.0, "note start time is incorrect");
    require(song.notes.front().durationSeconds == 0.5, "note duration is incorrect");
    require(song.loopsForeverFromStart, "infinite loop marker was not detected");
    require(std::abs(song.loopEndSeconds - 0.125) < 1e-9,
            "loop end was not converted from ticks");
    const auto finiteLoop = mld::parse(fixture(false));
    require(!finiteLoop.loopsForeverFromStart,
            "finite loop was incorrectly classified as an infinite loop");

    const auto extended = mld::parse(fixture(true, 0, 0, false, false, {
        3, 0xff, 0xdc, 1,
        2, 0xff, 0xdc, 2,
        1, 0xff, 0xea, 63,
        4, 12, 48, 0xfc
    }));
    require(extended.notes.size() == 2 &&
                std::abs(extended.notes[1].startSeconds - 778.0 / 96.0) < 1e-9,
            "extended deltas did not accumulate before the following note");
    require(extended.modulationChanges.size() == 1 &&
                std::abs(extended.modulationChanges[0].timeSeconds - 774.0 / 96.0) < 1e-9,
            "extended delta did not delay the following control event");
    require(extended.loopsForeverFromStart &&
                std::abs(extended.loopEndSeconds - 790.0 / 96.0) < 1e-9,
            "extended delta did not delay the loop marker");

    std::vector<std::uint8_t> excessiveDeltas;
    for (int i = 0; i < 226; ++i) {
        excessiveDeltas.insert(excessiveDeltas.end(), {0, 0xff, 0xdc, 255});
    }
    bool rejectedExcessiveDeltas = false;
    try {
        mld::parse(fixture(true, 0, 0, false, false, excessiveDeltas));
    } catch (const std::runtime_error&) {
        rejectedExcessiveDeltas = true;
    }
    require(rejectedExcessiveDeltas, "extended deltas bypassed the tick limit");

    const auto wave = mld::render(song);
    const auto loopingWave = mld::render(song, true);
    require(wave.stereoSamples == mld::render(song).stereoSamples,
            "FM rendering is not deterministic");
    require(loopingWave.stereoSamples.size() == 2 * 2756,
            "loop render does not end at the loop marker");
    require(loopingWave.stereoSamples[0] != 0,
            "sustained note tails were not mixed across the loop boundary");
    auto clipLoop = song;
    clipLoop.notes.clear();
    clipLoop.loopEndSeconds = 0.01;
    clipLoop.audioClips = {{{12000, 12000, 12000, 12000, 12000, 12000}}};
    mld::SampledVoice voice;
    voice.startSeconds = 0.0099;
    voice.clip = 0;
    clipLoop.sampledVoices = {voice};
    const auto clipWave = mld::render(clipLoop, true);
    require(clipWave.stereoSamples[0] != 0,
            "sampled-audio tails were not mixed across the loop boundary");
    bool rejectedLoop = false;
    try {
        mld::render(finiteLoop, true);
    } catch (const std::runtime_error&) {
        rejectedLoop = true;
    }
    require(rejectedLoop, "non-looping song accepted for loop rendering");
    require(wave.sampleRate == 22050, "unexpected rendered sample rate");
    require(!wave.stereoSamples.empty(), "rendered audio is empty");
    require(std::any_of(wave.stereoSamples.begin(), wave.stereoSamples.end(),
                        [](std::int16_t sample) { return sample != 0; }),
            "rendered audio is silent");
    const auto drumWave = mld::render(drum);
    require(drumWave.stereoSamples != wave.stereoSamples, "drum used melodic rendering");
    require(drumWave.stereoSamples == mld::render(drum).stereoSamples,
            "drum rendering is not deterministic");
    auto firstDrumSong = drum;
    firstDrumSong.notes.front().key = 42;
    auto secondDrumSong = firstDrumSong;
    secondDrumSong.notes.front().startSeconds = 0.2;
    secondDrumSong.durationSeconds += 0.2;
    const auto firstDrumWave = mld::render(firstDrumSong);
    const auto secondDrumWave = mld::render(secondDrumSong);
    const auto hitFrames = static_cast<std::size_t>(0.1 * firstDrumWave.sampleRate) * 2;
    const auto delayedHit = static_cast<std::size_t>(0.2 * secondDrumWave.sampleRate) * 2;
    require(!std::equal(firstDrumWave.stereoSamples.begin(),
                        firstDrumWave.stereoSamples.begin() + hitFrames,
                        secondDrumWave.stereoSamples.begin() + delayedHit),
            "repeated drum hits reused an identical noise sequence");
    const auto lead = mld::render(mapped);
    require(lead.stereoSamples != wave.stereoSamples, "lead used the default waveform");
    require(std::any_of(lead.stereoSamples.begin(), lead.stereoSamples.end(),
                        [](std::int16_t sample) { return sample != 0; }),
            "mapped lead rendered as silence");
    require(level(lead) < level(wave), "lead mix level was not reduced");
    const auto organ = mld::render(mld::parse(fixture(true, 0, 2)));
    require(organ.stereoSamples != wave.stereoSamples,
            "FM patch family did not change the rendered timbre");
    const auto modulatedWave = mld::render(modulated);
    require(modulatedWave.stereoSamples != wave.stereoSamples,
            "modulation did not change a held note's rendered pitch");
    auto invalidChannel = song;
    invalidChannel.notes.front().channel = 255;
    require(!mld::render(invalidChannel).stereoSamples.empty(),
            "render rejected a note with an out-of-range channel");
    const auto bytes = wave.toBytes();
    require(bytes.size() == wave.stereoSamples.size() * 2 + 44, "WAV length is incorrect");
    require(bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F',
            "WAV RIFF signature is missing");
    require(bytes[8] == 'W' && bytes[9] == 'A' && bytes[10] == 'V' && bytes[11] == 'E',
            "WAV format signature is missing");

    bool rejected = false;
    try {
        mld::parse({0, 1, 2});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "invalid input was accepted");

    for (int i = 1; i < argc; ++i) {
        std::ifstream input(argv[i], std::ios::binary);
        if (!input) throw std::runtime_error("could not open sample file");
        const std::vector<std::uint8_t> sampleBytes{
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        const auto sample = mld::parse(sampleBytes);
        if (sample.loopsForeverFromStart) {
            const auto looped = mld::render(sample, true);
            const auto expectedFrames = static_cast<std::size_t>(
                std::round(sample.loopEndSeconds * looped.sampleRate));
            require(looped.stereoSamples.size() == expectedFrames * 2,
                    "sample loop length does not match the loop marker");
        }
        if (sample.notes.empty() &&
            (sample.audioClips.empty() || sample.sampledVoices.empty())) {
            throw std::runtime_error("audio-only MLD sample has no decoded playback data");
        }
        if (sample.notes.empty()) {
            const auto rendered = mld::render(sample);
            if (std::none_of(rendered.stereoSamples.begin(), rendered.stereoSamples.end(),
                             [](std::int16_t value) { return value != 0; })) {
                throw std::runtime_error("audio-only MLD sample rendered as silence");
            }
        }
        std::cout << std::filesystem::path(argv[i]).filename().string()
                  << ": " << sample.notes.size() << " notes, "
                  << sample.sampledVoices.size() << " sampled voices, "
                  << (sample.loopsForeverFromStart ? "infinite loop" : "no start loop")
                  << '\n';
    }
    return 0;
}
