#include "mld_player.hpp"
#include "g726.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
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
    bool resource = false;
    std::uint8_t resourceIndex = 0;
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

std::uint8_t psmInstrument(std::uint8_t program, std::uint8_t bank) {
    if (bank > 1) return static_cast<std::uint8_t>((program & 0x3f) | ((bank & 1) << 6));
    constexpr std::array<std::uint8_t, 6> mapping{{0, 9, 16, 24, 13, 74}};
    return program < mapping.size() ? mapping[program] : 0;
}

std::optional<AudioClip> decodeAdat(const std::vector<std::uint8_t>& bytes,
                                    std::size_t offset, std::size_t length) {
    if (length < 13 || be16(bytes, offset) < 11) return std::nullopt;
    const auto selectorLength = be16(bytes, offset);
    const auto selectorEnd = offset + 2 + selectorLength;
    const auto end = offset + length;
    if (selectorEnd > end) return std::nullopt;
    if (bytes[offset + 2] != 0x81) return std::nullopt;

    int rate = 0;
    int bits = 0;
    int channels = 0;
    auto subchunk = offset + 4;
    while (subchunk + 6 <= selectorEnd) {
        const auto subLength = be16(bytes, subchunk + 4);
        const auto payload = subchunk + 6;
        if (subLength > selectorEnd - payload) return std::nullopt;
        if (std::memcmp(bytes.data() + subchunk, "adpm", 4) == 0 && subLength >= 3) {
            rate = bytes[payload] * 1000;
            bits = bytes[payload + 1];
            channels = bytes[payload + 2] & 7;
        }
        subchunk = payload + subLength;
    }
    if (subchunk != selectorEnd || rate != 8000 || bits != 4 || channels != 1) {
        return std::nullopt;
    }
    const auto encodedSize = end - selectorEnd;
    if (encodedSize == 0 || encodedSize > 8 * 1024 * 1024) return std::nullopt;
    std::vector<std::uint8_t> encoded(bytes.begin() + selectorEnd, bytes.begin() + end);
    const auto source = decodeG7264(encoded);
    AudioClip clip;
    const auto outputSize = static_cast<std::size_t>(
        (static_cast<std::uint64_t>(source.size()) * kSampleRate) / rate);
    if (outputSize > static_cast<std::size_t>(kSampleRate) * 1200) return std::nullopt;
    clip.monoSamples.resize(outputSize);
    for (std::size_t i = 0; i < outputSize; ++i) {
        const double sourcePosition = static_cast<double>(i) * rate / kSampleRate;
        const auto left = std::min(static_cast<std::size_t>(sourcePosition), source.size() - 1);
        const auto right = std::min(left + 1, source.size() - 1);
        const double fraction = sourcePosition - left;
        clip.monoSamples[i] = static_cast<std::int16_t>(
            source[left] * (1.0 - fraction) + source[right] * fraction);
    }
    return clip;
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

double leadWave(double phase, double frequency, bool square) {
    double output = 0.0;
    double weight = 0.0;
    for (int harmonic = 1; harmonic <= 15 && harmonic * frequency < kSampleRate / 2.0;
         ++harmonic) {
        if (square && harmonic % 2 == 0) continue;
        const double amplitude = 1.0 / harmonic;
        output += amplitude * std::sin(phase * harmonic);
        weight += amplitude;
    }
    return weight > 0.0 ? output / weight : 0.0;
}

double instrumentWave(double phase, double frequency, std::uint8_t instrument, double elapsed) {
    switch (instrument) {
    case 38: return 0.65 * std::sin(phase) +
                    0.35 * leadWave(phase, frequency, false) * std::exp(-elapsed * 5.0);
    case 80: return leadWave(phase, frequency, true);
    case 81: return leadWave(phase, frequency, false);
    case 87: return 0.6 * leadWave(phase, frequency, false) + 0.4 * std::sin(phase * 0.5);
    case 90: return 0.6 * std::sin(phase) +
                    0.4 * leadWave(phase, frequency, true);
    default: return waveform(phase, instrument, elapsed);
    }
}

double percussionWave(std::uint8_t key, double elapsed, std::uint32_t& random,
                      double& previousNoise) {
    random ^= random << 13;
    random ^= random >> 17;
    random ^= random << 5;
    const double noise = static_cast<double>(random) / 2147483648.0 - 1.0;
    const double highNoise = (noise - previousNoise) * 0.5;
    previousNoise = noise;
    if (key == 35 || key == 36) {
        const double phase = 2.0 * kPi * (55.0 * elapsed + 35.0 * (1.0 - std::exp(-elapsed * 30.0)) / 30.0);
        return 0.85 * std::sin(phase) * std::exp(-elapsed * 14.0) +
               0.15 * noise * std::exp(-elapsed * 80.0);
    }
    if (key == 38 || key == 40) {
        return (0.65 * noise + 0.35 * std::sin(2.0 * kPi * 180.0 * elapsed)) *
               std::exp(-elapsed * 16.0);
    }
    if (key == 42 || key == 44 || key == 46) {
        return highNoise * std::exp(-elapsed * (key == 46 ? 12.0 : 38.0));
    }
    return highNoise * std::exp(-elapsed * 12.0);
}

double instrumentLevel(const Note& note) {
    if (note.percussion) return 1.15;
    // The stems show a restrained bass bed beneath louder drums and other parts.
    if (note.instrument == 38 || note.instrument == 87) return 0.62;
    if (note.instrument == 80 || note.instrument == 81 ||
        note.instrument == 90) return 0.86;
    return 1.0;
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
    std::uint8_t activeResourceCount = 0;
    bool ainfSeen = false;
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
        } else if (tag == "ainf" && length >= 1 && activeResourceCount == 0) {
            activeResourceCount = bytes[cursor] & 0x3f;
            ainfSeen = true;
        }
        cursor += length;
    }
    std::vector<int> activeResourceToClip(activeResourceCount, -1);

    std::vector<Event> events;
    std::size_t eventOrder = 0;
    std::size_t adatIndex = 0;
    std::uint8_t track = 0;
    cursor = infoEnd;
    while (cursor < bytes.size()) {
        if (cursor + 8 > bytes.size()) throw std::runtime_error("truncated MLD track header");
        const std::string tag(reinterpret_cast<const char*>(bytes.data() + cursor), 4);
        const auto length = be32(bytes, cursor + 4);
        cursor += 8;
        if (length > bytes.size() - cursor) throw std::runtime_error("invalid MLD track length");
        const auto trackEnd = cursor + length;
        if (tag == "ainf") {
            if (!ainfSeen && length >= 1) {
                activeResourceCount = bytes[cursor] & 0x3f;
                activeResourceToClip.assign(activeResourceCount, -1);
                ainfSeen = true;
            }
        } else if (tag == "adat") {
            if (adatIndex < activeResourceCount) {
                const auto clip = decodeAdat(bytes, cursor, length);
                if (clip) {
                    activeResourceToClip[adatIndex] = static_cast<int>(song.audioClips.size());
                    song.audioClips.push_back(*clip);
                }
            }
            ++adatIndex;
        } else if (tag == "trac") {
            if (track >= 16) throw std::runtime_error("MLD has too many tracks");
            std::uint64_t tick = 0;
            while (cursor < trackEnd) {
                if (trackEnd - cursor < 2) throw std::runtime_error("truncated MLD event");
                const auto delta = bytes[cursor++];
                const auto status = bytes[cursor++];
                tick += delta;
                if (tick > kMaxTicks) throw std::runtime_error("MLD duration exceeds 20 minutes");

                if (status == 0x7f) {
                    if (cursor >= trackEnd) throw std::runtime_error("truncated MLD resource event");
                    const auto command = bytes[cursor++];
                    if (command < 0x80) {
                        const auto size = static_cast<std::size_t>(1 + extendedBytes);
                        if (size > trackEnd - cursor) throw std::runtime_error("truncated MLD resource event");
                        if (command == 0 && size >= 1) {
                            Event event;
                            event.tick = tick;
                            event.order = eventOrder++;
                            event.track = track;
                            event.command = command;
                            event.resource = true;
                            event.channel = static_cast<std::uint8_t>(
                                track * 4 + (bytes[cursor] >> 6));
                            event.resourceIndex = bytes[cursor] & 0x3f;
                            event.value = size >= 2 ? bytes[cursor + 1] & 0x3f : 63;
                            events.push_back(event);
                        }
                        cursor += size;
                    } else if (command < 0xf0) {
                        if (cursor >= trackEnd) throw std::runtime_error("truncated MLD resource event");
                        if (command == 0x80 || command == 0x81) {
                            Event event;
                            event.tick = tick;
                            event.order = eventOrder++;
                            event.track = track;
                            event.command = command;
                            event.resource = true;
                            event.channel = static_cast<std::uint8_t>(
                                track * 4 + (bytes[cursor] >> 6));
                            event.value = bytes[cursor] & 0x3f;
                            events.push_back(event);
                        }
                        ++cursor;
                    } else {
                        if (trackEnd - cursor < 2) throw std::runtime_error("truncated MLD resource event");
                        const auto size = be16(bytes, cursor);
                        cursor += 2;
                        if (size > trackEnd - cursor) throw std::runtime_error("invalid MLD resource event length");
                        cursor += size;
                    }
                    continue;
                }

                if (status != 0xff && (status & 0x3f) == 0x3f) {
                    const auto size = static_cast<std::size_t>(1 + extendedBytes);
                    if (size > trackEnd - cursor) throw std::runtime_error("truncated MLD envelope event");
                    cursor += size;
                    continue;
                }

                if (status != 0xff) {
                    const auto needed = static_cast<std::size_t>(1 + noteExtraBytes);
                    if (needed > trackEnd - cursor) throw std::runtime_error("truncated MLD note");
                    Event event;
                    event.tick = tick;
                    event.order = eventOrder++;
                    event.track = track;
                    event.note = true;
                    event.channel = static_cast<std::uint8_t>(track * 4 + (status >> 6));
                    event.key = status & 0x3f;
                    event.gate = bytes[cursor++];
                    event.velocity = 126;
                    if (noteExtraBytes) {
                        const auto attr = bytes[cursor++];
                        const int octave[] = {0, 12, -24, -12};
                        event.velocity = static_cast<std::uint8_t>(
                            std::clamp<int>(((attr >> 2) & 0x3f) * 2, 1, 127));
                        event.key = static_cast<std::uint8_t>(event.key + octave[attr & 3] + 45);
                    } else {
                        event.key = static_cast<std::uint8_t>(event.key + 45);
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
                    } else if (command == 0xdc) {
                        const auto extendedDelta = static_cast<std::uint64_t>(event.value) * 256;
                        if (extendedDelta > kMaxTicks - tick) {
                            throw std::runtime_error("MLD duration exceeds 20 minutes");
                        }
                        tick += extendedDelta;
                    } else if (command >= 0xe0 && command <= 0xea) {
                        event.channel = static_cast<std::uint8_t>(track * 4 + (event.value >> 6));
                        event.value &= 0x3f;
                        events.push_back(event);
                    } else if ((command >= 0xc0 && command <= 0xce) ||
                               command == 0xbc || command == 0xbf ||
                               command == 0xb0 || command == 0xbd ||
                               command == 0xba || command == 0xdd) {
                        if (command == 0xba) {
                            event.channel = (event.value >> 3) & 0x0f;
                            event.value &= 7;
                        }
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
        if (tag == "trac") ++track;
        cursor = trackEnd;
    }
    if (track != trackCount) throw std::runtime_error("MLD track count does not match its header");

    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.track != b.track) return a.track < b.track;
        return a.order < b.order;
    });

    std::array<std::uint64_t, 4> loopStarts{};
    std::array<bool, 4> hasLoopStart{};
    std::uint64_t loopEndTick = 0;
    for (const auto& event : events) {
        if (event.track != 0 || event.note || event.resource || event.command != 0xdd) continue;
        const auto slot = (event.value >> 6) & 3;
        const auto operation = event.value & 3;
        if (operation == 0) {
            loopStarts[slot] = event.tick;
            hasLoopStart[slot] = true;
        } else if (operation == 1 && hasLoopStart[slot] &&
                   ((event.value >> 2) & 0x0f) == 0 &&
                   loopStarts[slot] == 0 && event.tick > loopStarts[slot]) {
            song.loopsForeverFromStart = true;
            if (loopEndTick == 0 || event.tick < loopEndTick) loopEndTick = event.tick;
        }
    }

    std::vector<TempoPoint> tempos{{0, 125, 48}};
    std::uint32_t tempo = 125;
    std::uint32_t timebase = 48;
    for (const auto& event : events) {
        if (event.note || event.track != 0) continue;
        if ((event.command >= 0xc0 && event.command <= 0xc6) ||
            (event.command >= 0xc8 && event.command <= 0xce)) {
            const auto timebaseIndex = event.command & 0x0f;
            const auto newTimebase = timebaseFor(static_cast<std::uint8_t>(timebaseIndex));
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
    if (song.loopsForeverFromStart) song.loopEndSeconds = secondsAt(loopEndTick, tempos);

    std::array<std::uint8_t, 64> instruments{};
    std::array<std::uint8_t, 64> pans{};
    pans.fill(64);
    std::array<std::uint8_t, 64> banks{};
    std::array<std::uint8_t, 64> modes{};
    std::array<std::uint8_t, 64> channelVolumes{};
    std::array<std::uint8_t, 64> sampledLevels{};
    std::array<std::uint8_t, 64> sampledPans{};
    sampledLevels.fill(126);
    sampledPans.fill(64);
    channelVolumes.fill(126);
    std::uint8_t masterVolume = 100;
    double lastEventTime = 0.0;
    for (const auto& event : events) {
        if (event.resource) {
            const auto time = secondsAt(event.tick, tempos);
            if (event.command == 0) {
                if (event.resourceIndex < activeResourceToClip.size() &&
                    activeResourceToClip[event.resourceIndex] >= 0) {
                    SampledVoice voice;
                    voice.startSeconds = time;
                    voice.channel = event.channel;
                    voice.clip = static_cast<std::uint8_t>(
                        activeResourceToClip[event.resourceIndex]);
                    voice.level = static_cast<std::uint8_t>(
                        sampledLevels[event.channel] * (2 * event.value) / 126);
                    voice.pan = sampledPans[event.channel];
                    song.sampledVoices.push_back(voice);
                    const auto& clip = song.audioClips[voice.clip];
                    song.durationSeconds = std::max(song.durationSeconds,
                        time + static_cast<double>(clip.monoSamples.size()) / kSampleRate + 0.1);
                }
            } else if (event.command == 0x80) {
                sampledLevels[event.channel] = static_cast<std::uint8_t>(2 * event.value);
            } else if (event.command == 0x81) {
                sampledPans[event.channel] = static_cast<std::uint8_t>(2 * event.value);
            }
            continue;
        }
        if (event.note) {
            Note note;
            note.channel = event.channel;
            note.percussion = modes[event.channel] == 1 || event.channel == 9;
            note.key = static_cast<std::uint8_t>(
                std::clamp<int>(event.key + (note.percussion ? -10 : 0), 0, 127));
            note.velocity = event.velocity;
            note.instrument = psmInstrument(instruments[event.channel],
                                            banks[event.channel]);
            note.pan = pans[event.channel];
            note.volume = static_cast<std::uint8_t>(channelVolumes[event.channel] *
                                                masterVolume / 127);
            note.startSeconds = secondsAt(event.tick, tempos);
            const auto endTick = event.tick + event.gate;
            note.durationSeconds = std::max(0.015, secondsAt(endTick, tempos) - note.startSeconds);
            song.durationSeconds = std::max(song.durationSeconds, note.startSeconds + note.durationSeconds + 0.25);
            song.notes.push_back(note);
            lastEventTime = std::max(lastEventTime, note.startSeconds + note.durationSeconds);
        } else if (event.command == 0xe0) {
            instruments[event.channel] = event.value & 0x3f;
        } else if (event.command == 0xe1) {
            banks[event.channel] = event.value;
        } else if (event.command == 0xe3) {
            pans[event.channel] = static_cast<std::uint8_t>(
                std::clamp<int>((event.value * 127 + 31) / 63, 0, 127));
        } else if (event.command == 0xe2) {
            channelVolumes[event.channel] = static_cast<std::uint8_t>(2 * event.value);
        } else if (event.command == 0xea) {
            song.modulationChanges.push_back({
                secondsAt(event.tick, tempos), event.channel, event.value
            });
        } else if (event.command == 0xb0) {
            masterVolume = event.value;
        } else if (event.command == 0xbd) {
            const auto adjusted = static_cast<int>(masterVolume) +
                                  static_cast<int>(event.value) - 0x40;
            masterVolume = static_cast<std::uint8_t>(std::clamp(adjusted, 0, 127));
        } else if (event.command == 0xba) {
            modes[event.channel] = event.value;
        }
    }
    if (song.title.empty()) song.title = "Untitled MLD";
    song.durationSeconds = std::max(song.durationSeconds, lastEventTime + 0.25);
    return song;
}

Wave render(const Song& song, bool loop) {
    if (song.durationSeconds < 0.0 || song.durationSeconds > 1200.0) {
        throw std::runtime_error("song duration is outside the supported range");
    }
    if (loop && (!song.loopsForeverFromStart ||
                 !(song.loopEndSeconds > 0.0 && song.loopEndSeconds <= 1200.0))) {
        throw std::runtime_error("song does not have a supported loop");
    }
    Wave wave;
    const auto frameCount = loop
        ? std::max<std::size_t>(1, static_cast<std::size_t>(std::round(song.loopEndSeconds * kSampleRate)))
        : static_cast<std::size_t>(std::ceil((song.durationSeconds + 0.1) * kSampleRate));
    if (frameCount > static_cast<std::size_t>(kSampleRate) * 1200) {
        throw std::runtime_error("rendered audio is too large");
    }
    std::vector<double> mix(frameCount * 2, 0.0);
    std::array<std::vector<ModulationChange>, 64> modulationByChannel;
    for (const auto& change : song.modulationChanges) {
        if (change.channel < modulationByChannel.size()) {
            modulationByChannel[change.channel].push_back(change);
        }
    }
    const std::vector<ModulationChange> noModulation;
    for (const auto& note : song.notes) {
        if (note.key > 127 || note.velocity == 0 || note.startSeconds < 0.0) continue;
        const auto start = static_cast<std::size_t>(note.startSeconds * kSampleRate);
        if (start >= frameCount) continue;
        const double frequency = 440.0 * std::pow(2.0, (static_cast<int>(note.key) - 69) / 12.0);
        const double gain = (note.velocity / 127.0) * (note.velocity / 127.0) *
                            (note.volume / 127.0) * 0.13 * instrumentLevel(note);
        const double pan = std::clamp(note.pan / 127.0, 0.0, 1.0);
        const double leftGain = std::sqrt(1.0 - pan) * gain;
        const double rightGain = std::sqrt(pan) * gain;
        const auto duration = std::max(0.015, note.durationSeconds);
        std::uint32_t random = 0x9e3779b9u ^
            (static_cast<std::uint32_t>(start) * 0x85ebca6bu) ^
            (static_cast<std::uint32_t>(note.channel) * 0xc2b2ae35u) ^ note.key;
        if (random == 0) random = 0x9e3779b9u;
        double previousNoise = 0.0;
        const auto& channelModulation = note.channel < modulationByChannel.size()
            ? modulationByChannel[note.channel]
            : noModulation;
        auto modulation = std::upper_bound(
            channelModulation.begin(), channelModulation.end(), note.startSeconds,
            [](double time, const ModulationChange& change) {
                return time < change.timeSeconds;
            });
        std::uint8_t modulationDepth = modulation == channelModulation.begin()
            ? 0
            : std::prev(modulation)->depth;
        double phase = 0.0;
        bool phaseIntegrated = false;
        const auto noteEnd = static_cast<std::size_t>(
            (note.startSeconds + duration + 0.22) * kSampleRate);
        const auto end = loop ? noteEnd : std::min(frameCount, noteEnd);
        for (auto frame = start; frame < end; ++frame) {
            const double elapsed = static_cast<double>(frame - start) / kSampleRate;
            const double time = static_cast<double>(frame) / kSampleRate;
            while (modulation != channelModulation.end() &&
                   modulation->timeSeconds <= time) {
                modulationDepth = modulation->depth;
                ++modulation;
            }
            if (modulationDepth != 0 || phaseIntegrated) {
                if (modulationDepth != 0) {
                    const double vibratoCents = 30.0 * modulationDepth / 63.0 *
                        std::sin(2.0 * kPi * 5.2 * elapsed);
                    if (!phaseIntegrated) {
                        phase = 2.0 * kPi * frequency * elapsed;
                        phaseIntegrated = true;
                    } else {
                        phase += 2.0 * kPi * frequency *
                                 std::pow(2.0, vibratoCents / 1200.0) / kSampleRate;
                    }
                } else {
                    phase += 2.0 * kPi * frequency / kSampleRate;
                }
            } else {
                phase = 2.0 * kPi * frequency * elapsed;
            }
            const double tone = note.percussion
                ? percussionWave(note.key, elapsed, random, previousNoise)
                : instrumentWave(phase, frequency, note.instrument, elapsed);
            const double env = note.percussion ? 1.0 : envelope(elapsed, duration, note.instrument);
            const double sample = tone * env;
            const auto target = loop ? frame % frameCount : frame;
            mix[target * 2] += sample * leftGain;
            mix[target * 2 + 1] += sample * rightGain;
        }
    }
    for (const auto& voice : song.sampledVoices) {
        if (voice.clip >= song.audioClips.size() || voice.startSeconds < 0.0) continue;
        const auto& clip = song.audioClips[voice.clip];
        const auto start = static_cast<std::size_t>(voice.startSeconds * kSampleRate);
        if (start >= frameCount || clip.monoSamples.empty()) continue;
        const auto clipEnd = start + clip.monoSamples.size();
        const auto end = loop ? clipEnd : std::min(frameCount, clipEnd);
        const double gain = (voice.level / 126.0) * 0.48;
        const double pan = std::clamp(voice.pan / 127.0, 0.0, 1.0);
        const double leftGain = std::sqrt(1.0 - pan) * gain;
        const double rightGain = std::sqrt(pan) * gain;
        for (auto frame = start; frame < end; ++frame) {
            const auto sample = clip.monoSamples[frame - start] / 32768.0;
            const auto target = loop ? frame % frameCount : frame;
            mix[target * 2] += sample * leftGain;
            mix[target * 2 + 1] += sample * rightGain;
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
