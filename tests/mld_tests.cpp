#include "mld_player.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace {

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

std::vector<std::uint8_t> fixture() {
    std::vector<std::uint8_t> info;
    text(info, "note");
    be16(info, 2);
    be16(info, 1);
    text(info, "titl");
    be16(info, 4);
    text(info, "Test");

    std::vector<std::uint8_t> track{
        0, 0xff, 0xc3, 120,
        0, 0xff, 0xe0, 0,
        0, 12, 48, 0xfc,
        0, 0xff, 0xdf, 0
    };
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

int main() {
    const auto song = mld::parse(fixture());
    assert(song.title == "Test");
    assert(song.notes.size() == 1);
    assert(song.notes.front().key == 57);
    assert(song.notes.front().velocity == 126);
    assert(song.notes.front().instrument == 0);
    assert(song.notes.front().startSeconds == 0.0);
    assert(song.notes.front().durationSeconds == 0.5);

    const auto wave = mld::render(song);
    assert(wave.sampleRate == 22050);
    assert(!wave.stereoSamples.empty());
    assert(std::any_of(wave.stereoSamples.begin(), wave.stereoSamples.end(),
                       [](std::int16_t sample) { return sample != 0; }));
    const auto bytes = wave.toBytes();
    assert(bytes.size() == wave.stereoSamples.size() * 2 + 44);
    assert(bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F');
    assert(bytes[8] == 'W' && bytes[9] == 'A' && bytes[10] == 'V' && bytes[11] == 'E');

    bool rejected = false;
    try {
        mld::parse({0, 1, 2});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    assert(rejected);
    return 0;
}
