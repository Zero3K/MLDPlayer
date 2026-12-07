#include "mld_player.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxMldSize = 64 * 1024 * 1024;
constexpr std::uint64_t kMaxArchiveBytes = 256ULL * 1024ULL * 1024ULL;

std::vector<std::uint8_t> readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("could not open " + path.string());
    const auto size = input.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > kMaxMldSize) {
        throw std::runtime_error("MLD file is larger than 64 MiB");
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!bytes.empty()) {
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(size));
    }
    if (!input) throw std::runtime_error("could not read " + path.string());
    return bytes;
}

bool endsWithInsensitive(const std::wstring& text, const std::wstring& suffix) {
    if (text.size() < suffix.size()) return false;
    return std::equal(suffix.rbegin(), suffix.rend(), text.rbegin(),
        [](wchar_t a, wchar_t b) {
            return std::towlower(a) == std::towlower(b);
        });
}

#ifdef _WIN32
std::wstring quotePowerShell(const std::wstring& path) {
    std::wstring quoted = L"'";
    for (const auto ch : path) {
        quoted += ch;
        if (ch == L'\'') quoted += L'\'';
    }
    quoted += L'\'';
    return quoted;
}

std::wstring base64Utf16(const std::wstring& text) {
    static constexpr wchar_t alphabet[] =
        L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* input = reinterpret_cast<const unsigned char*>(text.data());
    const auto length = text.size() * sizeof(wchar_t);
    std::wstring result;
    for (std::size_t i = 0; i < length; i += 3) {
        const unsigned int a = input[i];
        const unsigned int b = i + 1 < length ? input[i + 1] : 0;
        const unsigned int c = i + 2 < length ? input[i + 2] : 0;
        result += alphabet[a >> 2];
        result += alphabet[((a & 3) << 4) | (b >> 4)];
        result += i + 1 < length ? alphabet[((b & 15) << 2) | (c >> 6)] : L'=';
        result += i + 2 < length ? alphabet[c & 63] : L'=';
    }
    return result;
}

void extractZip(const fs::path& zip, const fs::path& destination) {
    const auto safeZip = quotePowerShell(zip.wstring());
    const auto safeDestination = quotePowerShell(destination.wstring());
    const std::wstring script =
        L"Add-Type -AssemblyName System.IO.Compression.FileSystem; "
        L"$z=[IO.Compression.ZipFile]::OpenRead(" + safeZip + L"); "
        L"try { if ($z.Entries.Count -gt 1000 -or "
        L"(($z.Entries | Measure-Object Length -Sum).Sum -gt " +
        std::to_wstring(kMaxArchiveBytes) + L")) { throw 'Archive limit exceeded' } "
        L"[IO.Compression.ZipFile]::ExtractToDirectory(" + safeZip + L"," +
        safeDestination + L") } finally { $z.Dispose() }";
    std::wstring command = L"powershell.exe -NoProfile -NonInteractive -EncodedCommand " +
                           base64Utf16(script);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        throw std::runtime_error("could not start PowerShell to extract the ZIP");
    }
    CloseHandle(process.hThread);
    const auto waitResult = WaitForSingleObject(process.hProcess, 120000);
    DWORD exitCode = 1;
    if (waitResult == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    if (waitResult != WAIT_OBJECT_0 || exitCode != 0) {
        throw std::runtime_error("could not extract the ZIP archive");
    }
}
#endif

std::vector<fs::path> findSongs(const fs::path& path, fs::path& temporaryDirectory) {
    if (fs::is_regular_file(path)) {
        if (endsWithInsensitive(path.wstring(), L".mld")) return {path};
#ifdef _WIN32
        if (endsWithInsensitive(path.wstring(), L".zip")) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            temporaryDirectory = fs::temp_directory_path() /
                (L"MLDPlayer-" + std::to_wstring(stamp));
            fs::create_directory(temporaryDirectory);
            extractZip(path, temporaryDirectory);
        } else
#endif
        {
            throw std::runtime_error("choose an .mld file, a folder, or (on Windows) a .zip archive");
        }
    } else if (!fs::is_directory(path)) {
        throw std::runtime_error("input path does not exist");
    }

    const fs::path folder = temporaryDirectory.empty() ? path : temporaryDirectory;
    std::vector<fs::path> songs;
    for (const auto& entry : fs::recursive_directory_iterator(folder)) {
        if (entry.is_regular_file() && endsWithInsensitive(entry.path().wstring(), L".mld")) {
            songs.push_back(entry.path());
            if (songs.size() > 1000) throw std::runtime_error("too many MLD files");
        }
    }
    std::sort(songs.begin(), songs.end());
    if (songs.empty()) throw std::runtime_error("no .mld files found");
    return songs;
}

std::size_t chooseSong(const std::vector<fs::path>& songs) {
    if (songs.size() == 1) return 0;
    std::wcout << L"Songs found:\n";
    for (std::size_t i = 0; i < songs.size(); ++i) {
        std::wcout << L"  " << (i + 1) << L". " << songs[i].filename().wstring() << L'\n';
    }
    std::wcout << L"Choose a song number: ";
    std::wstring line;
    std::getline(std::wcin, line);
    try {
        const auto choice = std::stoull(line);
        if (choice >= 1 && choice <= songs.size()) return static_cast<std::size_t>(choice - 1);
    } catch (...) {
    }
    throw std::runtime_error("invalid song selection");
}

void playWave(const mld::Song& song, const mld::Wave& wave) {
    const auto bytes = wave.toBytes();
#ifdef _WIN32
    if (song.loopsForeverFromStart) {
        if (!PlaySoundW(reinterpret_cast<LPCWSTR>(bytes.data()), nullptr,
                        SND_MEMORY | SND_ASYNC | SND_LOOP)) {
            throw std::runtime_error("Windows audio playback failed");
        }
        std::wcout << L"Playing loop; press Enter to stop.\n";
        std::wstring line;
        std::getline(std::wcin, line);
        PlaySoundW(nullptr, nullptr, 0);
    } else if (!PlaySoundW(reinterpret_cast<LPCWSTR>(bytes.data()), nullptr,
                           SND_MEMORY | SND_SYNC)) {
        throw std::runtime_error("Windows audio playback failed");
    }
#else
    (void)song;
    const fs::path output = fs::current_path() / "mldplayer-output.wav";
    std::ofstream file(output, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file) throw std::runtime_error("could not write rendered WAV file");
    std::cout << "Wrote " << output.string() << '\n';
#endif
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: mldplayer <song.mld | folder | songs.zip>\n";
        return 2;
    }

    fs::path temporaryDirectory;
    try {
        const fs::path input = fs::u8path(argv[1]);
        const auto songs = findSongs(input, temporaryDirectory);
        const auto selected = chooseSong(songs);
        const auto song = mld::parse(readFile(songs[selected]));
        std::wcout << L"Rendering: " << songs[selected].filename().wstring() << L'\n';
#ifdef _WIN32
        const auto wave = mld::render(song, song.loopsForeverFromStart);
#else
        const auto wave = mld::render(song);
#endif
        playWave(song, wave);
        if (!temporaryDirectory.empty()) fs::remove_all(temporaryDirectory);
    } catch (const std::exception& error) {
        if (!temporaryDirectory.empty()) {
            std::error_code ignored;
            fs::remove_all(temporaryDirectory, ignored);
        }
        std::cerr << "MLDPlayer: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
