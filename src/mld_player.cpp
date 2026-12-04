#include "mld_player.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace mld {
namespace {

constexpr std::uint32_t kSampleRate = 22050;
constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kMaxFileBytes = 64 * 1024 * 1024;
constexpr std::uint64_t kMaxTicks = 48ULL * 60ULL * 20ULL * 255ULL;

std::uint16_t be16(const std::vector<std::uint8_t>& data, std::size_t at) {
    if (at + 2 > data.size()) throw std::runtime_error("truncated MLD header");
    return static_cast<std::uint16_t>((data[at] << 8) | data[at + 1]);
}

std::uint32_t be32(const std::vector<std::uint8_t>& data, std::size_t at) {
    if (at + 4 > data.size()) throw std::runtime_error("truncated MLD header");
    return (static_cast<std::uint32_t>(data[at]) << 24) |
           (static_cast<std::uint32_t>(data[at + 1]) << 16) |
           (static_cast<std::uint32_t>(data[at + 2]) << 8) |
           static_cast<std::uint32_t>(data[at + 3]);
}

struct Event {
    std::uint64_t tick = 0;
    std::size_t order = 0;
    std::uint8_t track = 0;
    bool note = false;
    std::uint8_t channel = 0;
    std::uint8_t key = 0;
    std::uint8_t velocity = 0;
    std::uint8_t gate = 0;
    std::uint8_t command = 0;
    std::uint8_t value = 0;
};

struct TempoPoint {
    std::uint64_t tick = 0;
    std::uint32_t tempo = 125;
    std::uint32_t timebase = 48;
};

std::uint32_t timebaseFor(std::uint8_t value) {
    const auto exponent = value & 7;
    return (value & 8) ? (15u << exponent) : (6u << exponent);
}

double secondsAt(std::uint64_t tick, const std::vector<TempoPoint>& points) {
    double seconds = 0.0;
    auto active = points.front();
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (points[i].tick > tick) break;
        const auto delta = points[i].tick - active.tick;
        seconds += static_cast<double>(delta) * 60.0 /
                   (active.tempo * active.timebase);
        active = points[i];
    }
    seconds += static_cast<double>(tick - active.tick) * 60.0 /
               (active.tempo * active.timebase);
    return seconds;
}

double envelope(double t, double duration, std::uint8_t instrument) {
    const double attack = std::min(0.012, duration * 0.25);
    if (t < attack) return attack > 0.0 ? t / attack : 1.0;
    const double release = (instrument >= 48 && instrument <= 55) ? 0.18 : 0.06;
    if (t > duration) return std::max(0.0, 1.0 - (t - duration) / release);
    if (instrument == 8 || instrument == 9 || instrument == 10 ||
        instrument == 11 || instrument == 14 || instrument == 15) {
        return std::exp(-2.2 * (t - attack) / std::max(0.1, duration));
    }
    return 1.0;
}

double waveform(double phase, std::uint8_t instrument, double elapsed) {
    const double sine = std::sin(phase);
    if (instrument >= 8 && instrument <= 15) {
        const double partial = std::sin(phase * 2.0) * std::exp(-elapsed * 5.0);
        return 0.68 * sine + 0.32 * partial;
    }
    if (instrument >= 24 && instrument <= 31) {
        return 0.74 * sine + 0.18 * std::sin(phase * 2.0) +
               0.08 * std::sin(phase * 3.0);
    }
    if ((instrument >= 40 && instrument <= 55) ||
        (instrument >= 88 && instrument <= 103)) {
        return 0.62 * sine + 0.25 * std::sin(phase * 2.0) +
               0.13 * std::sin(phase * 3.0);
    }
    if (instrument >= 56 && instrument <= 63) {
        return 0.58 * sine + 0.29 * std::sin(phase * 2.0) +
               0.13 * std::sin(phase * 3.0);
    }
    return sine;
}

void put16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xff));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
}

void put32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

} // namespace

Song parse(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() > kMaxFileBytes) throw std::runtime_error("MLD file is too large");
    if (bytes.size() < 13 || std::memcmp(bytes.data(), "melo", 4) != 0) {
        throw std::runtime_error("not an MFi/MLD file (expected melo header)");
    }

    const auto declaredSize = be32(bytes, 4);
    const auto infoLength = be16(bytes, 8);
    const auto trackCount = bytes[12];
    const std::size_t infoEnd = 10u + infoLength;
    if (infoEnd > bytes.size() || infoEnd < 13) throw std::runtime_error("invalid MLD info length");
    if (declaredSize > bytes.size() - 8) throw std::runtime_error("truncated MLD data");

    Song song;
    std::uint8_t noteExtraBytes = 0;
    std::uint8_t extendedBytes = 0;
    std::size_t cursor = 13;
    while (cursor + 6 <= infoEnd) {
        const std::string tag(reinterpret_cast<const char*>(bytes.data() + cursor), 4);
        const auto length = be16(bytes, cursor + 4);
        cursor += 6;
        if (length > infoEnd - cursor) throw std::runtime_error("invalid MLD info chunk length");
        if (tag == "titl" && length) {
            song.title.assign(reinterpret_cast<const char*>(bytes.data() + cursor), length);
            for (auto& ch : song.title) {
                if (static_cast<unsigned char>(ch) < 0x20) ch = ' ';
            }
        } else if (tag == "note" && length == 2) {
            noteExtraBytes = static_cast<std::uint8_t>(be16(bytes, cursor));
            if (noteExtraBytes > 1) throw std::runtime_error("unsupported MLD note format");
        } else if (tag == "exst" && length == 2) {
            extendedBytes = static_cast<std::uint8_t>(be16(bytes, cursor));
            if (extendedBytes > 16) throw std::runtime_error("invalid MLD extended status length");
        }
        cursor += length;
    }

    std::vector<Event> events;
    std::size_t eventOrder = 0;
    std::uint8_t track = 0;
    cursor = infoEnd;
    while (cursor < bytes.size()) {
        if (cursor + 8 > bytes.size()) throw std::runtime_error("truncated MLD track header");
        const std::string tag(reinterpret_cast<const char*>(bytes.data() + cursor), 4);
        const auto length = be32(bytes, cursor + 4);
        cursor += 8;
        if (length > bytes.size() - cursor) throw std::runtime_error("invalid MLD track length");
        const auto trackEnd = cursor + length;
        if (tag == "trac") {
            std::uint64_t tick = 0;
            while (cursor < trackEnd) {
                if (trackEnd - cursor < 2) throw std::runtime_error("truncated MLD event");
                const auto delta = bytes[cursor++];
                const auto status = bytes[cursor++];
                tick += delta;
                if (tick > kMaxTicks) throw std::runtime_error("MLD duration exceeds 20 minutes");

                if (status != 0xff) {
                    const auto needed = static_cast<std::size_t>(1 + noteExtraBytes);
                    if (needed > trackEnd - cursor) throw std::runtime_error("truncated MLD note");
                    Event event;
                    event.tick = tick;
                    event.order = eventOrder++;
                    event.track = track;
                    event.note = true;
                    event.channel = static_cast<std::uint8_t>(track * 4 + (status >> 6));
                    event.key = static_cast<std::uint8_t>(std::clamp<int>(45 + (status & 0x3f), 0, 127));
                    event.gate = bytes[cursor++];
                    event.velocity = 126;
                    if (noteExtraBytes) {
                        const auto attr = bytes[cursor++];
                        const int octave[] = {0, 12, -24, -12};
                        event.velocity = static_cast<std::uint8_t>(
                            std::clamp<int>(((attr >> 2) & 0x3f) * 2, 1, 127));
                        event.key = static_cast<std::uint8_t>(
                            std::clamp<int>(event.key + octave[attr & 3], 0, 127));
                    }
                    events.push_back(event);
                    continue;
                }

                if (cursor >= trackEnd) throw std::runtime_error("truncated MLD control event");
                const auto command = bytes[cursor++];
                Event event;
                event.tick = tick;
                event.order = eventOrder++;
                event.track = track;
                event.command = command;
                if (command < 0x80) {
                    const auto size = static_cast<std::size_t>(1 + extendedBytes);
                    if (size > trackEnd - cursor) throw std::runtime_error("truncated MLD extended event");
                    cursor += size;
                } else if (command < 0xf0) {
                    if (cursor >= trackEnd) throw std::runtime_error("truncated MLD control value");
                    event.value = bytes[cursor++];
                    if (command == 0xdf) {
                        cursor = trackEnd;
                    } else if (command >= 0xe0 && command <= 0xea) {
                        event.channel = static_cast<std::uint8_t>(track * 4 + (event.value >> 6));
                        event.value &= 0x3f;
                        events.push_back(event);
                    } else if ((command >= 0xc0 && command <= 0xce) ||
                               command == 0xbc || command == 0xbf) {
                        events.push_back(event);
                    }
                } else {
                    if (trackEnd - cursor < 2) throw std::runtime_error("truncated MLD long event");
                    const auto size = be16(bytes, cursor);
                    cursor += 2;
                    if (size > trackEnd - cursor) throw std::runtime_error("invalid MLD long event length");
                    cursor += size;
                }
            }
        } else {
            cursor = trackEnd;
        }
        ++track;
        cursor = trackEnd;
    }

    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.track != b.track) return a.track < b.track;
        return a.order < b.order;
    });

    std::vector<TempoPoint> tempos{{0, 125, 48}};
    std::uint32_t tempo = 125;
    std::uint32_t timebase = 48;
    for (const auto& event : events) {
        if (event.note || event.track != 0) continue;
        if (event.command >= 0xc0 && event.command <= 0xce) {
            const auto timebaseIndex = event.command & 0x0f;
            const auto newTimebase = timebaseFor(timebaseIndex);
            if (newTimebase && event.value >= 20) {
                timebase = newTimebase;
                tempo = event.value;
                tempos.push_back({event.tick, tempo, timebase});
            }
        } else if (event.command == 0xbc && event.value < 0x80) {
            const auto adjusted = static_cast<int>(tempo) + static_cast<int>(event.value) - 0x40;
            tempo = static_cast<std::uint32_t>(std::clamp(adjusted, 20, 255));
            tempos.push_back({event.tick, tempo, timebase});
        } else if (event.command == 0xbf) {
            tempo = 125;
            tempos.push_back({event.tick, tempo, timebase});
        }
    }
    std::stable_sort(tempos.begin(), tempos.end(), [](const TempoPoint& a, const TempoPoint& b) {
        return a.tick < b.tick;
    });

    std::array<std::uint8_t, 64> instruments{};
    std::array<std::uint8_t, 64> pans{};
    pans.fill(64);
    std::array<std::uint8_t, 64> banks{};
    double lastEventTime = 0.0;
    for (const auto& event : events) {
        if (event.note) {
            Note note;
            note.channel = event.channel;
            note.key = event.key;
            note.velocity = event.velocity;
            note.instrument = instruments[event.channel] | banks[event.channel];
            note.pan = pans[event.channel];
            note.startSeconds = secondsAt(event.tick, tempos);
            const auto endTick = event.tick + event.gate;
            note.durationSeconds = std::max(0.015, secondsAt(endTick, tempos) - note.startSeconds);
            song.durationSeconds = std::max(song.durationSeconds, note.startSeconds + note.durationSeconds + 0.25);
            song.notes.push_back(note);
            lastEventTime = std::max(lastEventTime, note.startSeconds + note.durationSeconds);
        } else if (event.command == 0xe0) {
            instruments[event.channel] = event.value & 0x3f;
        } else if (event.command == 0xe1) {
            banks[event.channel] = static_cast<std::uint8_t>((event.value & 1) << 6);
        } else if (event.command == 0xe3) {
            pans[event.channel] = static_cast<std::uint8_t>(
                std::clamp<int>((event.value * 127 + 31) / 63, 0, 127));
        }
    }
    if (song.title.empty()) song.title = "Untitled MLD";
    song.durationSeconds = std::max(song.durationSeconds, lastEventTime + 0.25);
    return song;
}

Wave render(const Song& song) {
    if (song.durationSeconds < 0.0 || song.durationSeconds > 1200.0) {
        throw std::runtime_error("song duration is outside the supported range");
    }
    Wave wave;
    const auto frameCount = static_cast<std::size_t>(
        std::ceil((song.durationSeconds + 0.1) * kSampleRate));
    if (frameCount > static_cast<std::size_t>(kSampleRate) * 1200) {
        throw std::runtime_error("rendered audio is too large");
    }
    std::vector<double> mix(frameCount * 2, 0.0);
    for (const auto& note : song.notes) {
        if (note.key > 127 || note.velocity == 0 || note.startSeconds < 0.0) continue;
        const auto start = static_cast<std::size_t>(note.startSeconds * kSampleRate);
        if (start >= frameCount) continue;
        const double frequency = 440.0 * std::pow(2.0, (static_cast<int>(note.key) - 69) / 12.0);
        const double gain = (note.velocity / 127.0) * (note.velocity / 127.0) * 0.13;
        const double pan = std::clamp(note.pan / 127.0, 0.0, 1.0);
        const double leftGain = std::sqrt(1.0 - pan) * gain;
        const double rightGain = std::sqrt(pan) * gain;
        const auto duration = std::max(0.015, note.durationSeconds);
        const auto end = std::min(frameCount, static_cast<std::size_t>(
            (note.startSeconds + duration + 0.22) * kSampleRate));
        for (auto frame = start; frame < end; ++frame) {
            const double elapsed = static_cast<double>(frame - start) / kSampleRate;
            if (note.channel == 9 && elapsed > duration) continue;
            const double phase = 2.0 * kPi * frequency * elapsed;
            const double tone = waveform(phase, note.instrument, elapsed);
            const double env = envelope(elapsed, duration, note.instrument);
            const double sample = tone * env;
            mix[frame * 2] += sample * leftGain;
            mix[frame * 2 + 1] += sample * rightGain;
        }
    }
    wave.stereoSamples.resize(mix.size());
    for (std::size_t i = 0; i < mix.size(); ++i) {
        const double limited = std::tanh(mix[i] * 1.5);
        wave.stereoSamples[i] = static_cast<std::int16_t>(
            std::clamp(limited * 32767.0, -32768.0, 32767.0));
    }
    return wave;
}

std::vector<std::uint8_t> Wave::toBytes() const {
    if (stereoSamples.size() > (std::numeric_limits<std::uint32_t>::max() - 36) / 2) {
        throw std::runtime_error("WAV file is too large");
    }
    const auto dataSize = static_cast<std::uint32_t>(stereoSamples.size() * 2);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(static_cast<std::size_t>(dataSize) + 44);
    bytes.insert(bytes.end(), {'R', 'I', 'F', 'F'});
    put32(bytes, dataSize + 36);
    bytes.insert(bytes.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(bytes, 16);
    put16(bytes, 1);
    put16(bytes, 2);
    put32(bytes, sampleRate);
    put32(bytes, sampleRate * 4);
    put16(bytes, 4);
    put16(bytes, 16);
    bytes.insert(bytes.end(), {'d', 'a', 't', 'a'});
    put32(bytes, dataSize);
    for (const auto sample : stereoSamples) put16(bytes, static_cast<std::uint16_t>(sample));
    return bytes;
}

} // namespace mld
