// SPDX-License-Identifier: MIT

// gcsfrip: builds GCSF sets (.gcsflib + .minigcsf files) from GameCube games.
//
// usage: gcsfrip [options] <input> [<input> ...]
//   <input>          a GameCube disc image (ISO, NKit ISO, RVZ, WIA, GCZ, CISO or WDF) or an extracted disc
//   -o, --output DIR the folder for the rips (default: a folder next to each input, named after the input with "_gcsf"
//                    added)
//   --list           only list the game's sounds and whether it has a driver profile
//   --only REGEX     rip only the sounds whose label matches (ECMAScript regex)
//   --bgm            rip only the music: the sounds of the sound table's BGM section, and the effects that a game
//                    plays as music (GameProfile::music_effects)
//   --no-length      skip length analysis (no length or fade tags, and no sound is found to be silent)
//   --sound-files DIR
//                    take the sound files from another release of the game in DIR, and play them with the input's
//                    code (rip::UseSoundFiles)
//   --jobs N         the number of length analyses run in parallel (default: the number of CPU threads, at most 8 in
//                    a 32-bit build)
//   --game NAME      game tag (default: the title in the disc header, or else the name of the image or folder)
//   --artist NAME, --year YEAR, --copyright TEXT, --by NAME (gcsfby)
//   --version        print the version
//
// A set plays the game's code in game mode. A game therefore requires a driver profile (src/rip/profiles.cpp). Sounds
// that make no sound are listed and skipped. The files of the sequence archive that no sound plays are ripped too,
// after the sound table's sounds. The inputs are ripped one after another. An input that fails doesn't stop the rest.
// Files dropped on the program become inputs.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ntdlib/disc/game.h"
#include "ntdlib/jaudio/wave_system.h"
#include "xsflib/binary.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/cli/length_analysis.h"
#include "xsflib/cli/rip.h"
#include "xsflib/files.h"
#include "xsflib/psf/psf.h"
#include "xsflib/rip/file_names.h"
#include "xsflib/rip/length_tags.h"
#include "xsflib/rip/tool.h"

#include "gcsf/format.h"
#include "rip/rip.h"
#include "rip/streams.h"

using namespace gcsf;
namespace fs = std::filesystem;

namespace
{

constexpr char kUsage[] =
    "usage: gcsfrip [options] <input> [<input> ...]\n"
    "\n"
    "Rips each input into a .gcsflib and a .minigcsf per sound. The output folder is next to the\n"
    "input and has the input's name with \"_gcsf\" added. An input is a GameCube disc image (ISO,\n"
    "NKit, RVZ, WIA, GCZ, CISO or WDF) or an extracted disc. A game requires a driver profile.\n"
    "You can also drop files on the program. Sounds that make no sound are listed and skipped.\n"
    "Sequences that no sound of the game plays are ripped as music too. Streams are left out,\n"
    "except the music of Geist's cutscenes and menu.\n"
    "\n"
    "options:\n"
    "  -o, --output DIR     put the rips in DIR\n"
    "  --list               only list a game's sounds and whether it has a driver profile\n"
    "  --only REGEX         rip only the sounds whose label matches\n"
    "  --bgm                rip only the music: the sounds in the sound table's BGM section, and\n"
    "                       the effects that a game plays as music\n"
    "  --no-length          skip length analysis and omit length and fade tags. The analysis also\n"
    "                       finds the sounds that make no sound.\n"
    "  --sound-files DIR    play another release's sound files with the input's code. DIR holds\n"
    "                       that release's files: an extracted disc, a title's folder, or only\n"
    "                       the sound files. Twilight Princess's Wii and Wii U releases work.\n"
    "                       So does The Wind Waker HD.\n"
    "  --jobs N             the number of length analyses that run at once (default: the number\n"
    "                       of CPU threads, and at most 8 in a 32-bit build)\n"
    "  --game NAME, --artist NAME, --year YEAR, --copyright TEXT, --by NAME\n"
    "                       tags (the game defaults to the title in the disc header, or else to\n"
    "                       the input's name)\n"
    "  --version            show the version\n"
    "  -h, --help           show this help\n";

// GCSF's rip tool has the options that every rip tool has (xsflib/cli/rip.h), and --sound-files.
struct Options : xsflib::cli::RipOptions
{
    std::string sound_files; // the folder given with --sound-files, or empty
};

// One sound to rip: its number in the file names (SoundNumbers), its sound ID, its label, and its length once
// analysed. A sequence that no sound plays has its file's name and the start-up archive in which the sound plays it.
struct Job
{
    uint32_t index;
    uint32_t sound_id;
    std::string label;
    std::optional<rip::Timing> timing;
    rip::Stop stop; // the emulation's error, for a sound that the library refuses or that stops the machine first
    std::string file_name;
    std::optional<FileChunk> archive;
    std::vector<uint32_t> waves;  // the waves that the driver loads, for a profile whose driver NamesWaves
    xsflib::psf::Variables ports; // the ports that the driver sets (rip::Sound::ports)
    ntdlib::flipper::z2::PieceState piece_state; // the state that the driver gives a piece (rip::Sound::piece_state)
    bool music = false; // music (rip::Sound::music): its length analysis runs to the long limit

    // A stream of a level's pack (rip::Sound::pack_stream), and the bytes of the pack that its .minigcsf keeps
    // (TrimStreamPacks). An error of the check of those bytes fails the rip.
    std::optional<rip::PackStream> stream;
    xsflib::ByteRanges kept;
    std::string stream_error;

    // The drive's audio streams of a level's script: the paths on the disc of its ADP files (rip::Sound::drive_files).
    // Its .minigcsf contains them whole.
    std::vector<std::string> drive_files;

    // The seconds that the search for the sound's waves took, or infinity if no search played the sound
    // (FindWaveGroups). The length analysis starts the sounds whose search took longest first.
    double search_seconds = std::numeric_limits<double>::infinity();
};

// The number of each of the game's sounds in the file names: its place in the list without the sounds that share the
// number before them (rip::Sound::shares_number). A port effect's variant takes its effect's number, and a singing
// state takes its piece's. The sequences that no sound plays come next.
std::vector<uint32_t> SoundNumbers(const std::vector<rip::Sound>& sounds)
{
    std::vector<uint32_t> numbers;
    uint32_t next = 0;
    for (const rip::Sound& sound : sounds)
    {
        numbers.push_back(!sound.shares_number || numbers.empty() ? next++ : numbers.back());
    }

    return numbers;
}

// A game's library, and the start-up archive's wave systems for a game that loads its wave groups as its scenes require
// them (rip::FindsWaves). The library then holds the archives of the jobs' wave groups. Other games have no systems.
struct GameLibrary
{
    std::vector<uint8_t> bytes;
    std::vector<jaudio::WaveSystem> systems;
};

// The files on the disc that the jobs' .minigcsf files contain, by their paths on the disc: the packs of the streams
// (rip::Sound::pack_stream) and the ADP files of the drive's audio streams (rip::Sound::drive_files).
using Packs = std::map<std::string, std::vector<uint8_t>>;

// A game's ID for messages, with \xNN for each byte outside printable ASCII. The NDDEMO disc's ID holds a NUL.
std::string PrintableId(std::string_view id)
{
    std::string text;
    for (const char c : id)
    {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 0x20 && byte < 0x7f)
        {
            text += c;
            continue;
        }

        char escape[8];
        std::snprintf(escape, sizeof(escape), "\\x%02x", static_cast<unsigned>(byte));
        text += escape;
    }

    return text;
}

// Prints the game's sounds, one per line, with their IDs and whether each is music or a stream, then the sequences
// that no sound plays. A stream that plays as music shows as a stream: a rip leaves it out. A stream of a level's pack
// is music. Its line names the other places that contain the same stream, and says if nothing plays it. Only a game
// with a driver profile gets here: the profile names the archive that lists the sounds.
void PrintSounds(const disc::GameFiles& game, const std::vector<rip::Sound>& sounds,
                 const std::vector<rip::UnplayedSequence>& unplayed)
{
    std::printf("%s (%s), driver profile found\n", game.Title().c_str(), PrintableId(game.GameId()).c_str());
    const std::vector<uint32_t> numbers = SoundNumbers(sounds);
    for (std::size_t i = 0; i < sounds.size(); i++)
    {
        const char* kind = sounds[i].stream ? "stream" : sounds[i].music ? "music" : "";
        std::string notes;
        if (const std::optional<rip::PackStream>& place = sounds[i].pack_stream)
        {
            for (std::size_t c = 0; c < place->copies.size(); c++)
            {
                notes += (c == 0 ? "  (also " : ", ") + place->copies[c] + (c + 1 == place->copies.size() ? ")" : "");
            }

            notes += place->played ? "" : "  (nothing plays it)";
        }

        for (std::size_t f = 0; f < sounds[i].drive_files.size(); f++)
        {
            notes += (f == 0 ? "  (the drive streams " : ", ") + sounds[i].drive_files[f] +
                     (f + 1 == sounds[i].drive_files.size() ? ")" : "");
        }

        std::printf("%04u  %08X  %-6s  %s%s\n", static_cast<unsigned>(numbers[i]), static_cast<unsigned>(sounds[i].id),
                    kind, sounds[i].label.c_str(), notes.c_str());
    }

    const std::size_t first_unplayed = numbers.empty() ? 0 : numbers.back() + 1;
    for (std::size_t i = 0; i < unplayed.size(); i++)
    {
        std::printf("%04zu  unplayed  music   %s (%s)\n", first_unplayed + i, unplayed[i].sound.name.c_str(),
                    unplayed[i].file_name.c_str());
    }
}

// For a game that loads its wave groups as its scenes require them: the groups that the driver loads for each sound
// (rip::LengthAnalyzer::FindWaveGroups). `library` holds no wave archive.
void FindWaveGroups(std::vector<Job>& jobs, const std::vector<uint8_t>& library, const rip::GameProfile& profile,
                    const std::vector<jaudio::WaveSystem>& systems, unsigned threads)
{
    // xsflib's AnalyzeLengths runs the search on its threads. The search sets no job's timing. `find` therefore
    // returns false for every job. For a job that returned true without a timing, AnalyzeLengths would warn that the
    // length analysis failed.
    const rip::LengthAnalyzer analyzer(library, profile);
    const auto find = [&](Job& job)
    {
        const auto start = std::chrono::steady_clock::now();
        std::size_t group_count = 0;
        bool searched = false;
        std::optional<std::vector<uint32_t>> groups =
            analyzer.FindWaveGroups(job.sound_id, job.archive ? &*job.archive : nullptr, systems, &group_count,
                                    &job.ports, &job.piece_state, &searched);
        if (searched)
        {
            job.search_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }

        if (!groups)
        {
            std::fprintf(stderr, "warning: the waves of %s can't be found; it plays without them\n", job.label.c_str());
            return false;
        }

        if (group_count > groups->size())
        {
            std::fprintf(stderr, "warning: %s plays waves from %zu groups; it loads the first %zu\n", job.label.c_str(),
                         group_count, groups->size());
        }

        job.waves = std::move(*groups);

        return false;
    };
    xsflib::cli::AnalyzeLengths(jobs, threads, find,
                                {.out_of_memory = "out of memory while finding the sounds' waves; try fewer --jobs",
                                 .progress_every = 50,
                                 .progress = "found the waves of"});
}

// The wave archives that hold the jobs' wave groups.
std::vector<std::string> JobArchives(const std::vector<jaudio::WaveSystem>& systems, const std::vector<Job>& jobs)
{
    std::vector<uint32_t> groups;
    for (const Job& job : jobs)
    {
        groups.insert(groups.end(), job.waves.begin(), job.waves.end());
    }

    return jaudio::GroupArchives(systems, groups);
}

// Takes the wave groups whose archives `game` can't read out of the jobs' lists. The sounds then play without those
// waves. Another release may not have every archive that its start-up archive names: Twilight Princess HD has
// no HomeMenu_0.aw.
void DropMissingWaveArchives(const disc::GameFiles& game, const rip::GameProfile& profile,
                             const std::vector<jaudio::WaveSystem>& systems, std::vector<Job>& jobs)
{
    for (const std::string& name : JobArchives(systems, jobs))
    {
        std::vector<uint8_t> bytes;
        if (game.read_file(profile.wave_folder + name, bytes))
        {
            continue;
        }

        std::size_t sounds = 0;
        for (Job& job : jobs)
        {
            const auto in_archive = [&](uint32_t entry)
            {
                const std::vector<std::string> archive = jaudio::GroupArchives(systems, std::span(&entry, 1));
                return !archive.empty() && archive.front() == name;
            };
            sounds += std::erase_if(job.waves, in_archive) ? 1 : 0;
        }

        std::fprintf(stderr, "warning: can't read %s%s; %zu %s without its waves\n", profile.wave_folder, name.c_str(),
                     sounds, sounds == 1 ? "sound plays" : "sounds play");
    }
}

// Loads the game in `input`, opens the program of a TGC on its disc, and finds the game's driver profile. A profile can
// rip a program from a TGC. The program then takes the disc's place. Returns the profile, or nullptr after an error
// message.
const rip::GameProfile* OpenGame(const std::string& input, disc::GameFiles& game)
{
    if (auto err = disc::LoadGame(input, game, rip::kDiscOptions))
    {
        std::fprintf(stderr, "error: %s: %s\n", input.c_str(), err->c_str());
        return nullptr;
    }

    if (auto err = rip::OpenProgram(game))
    {
        std::fprintf(stderr, "error: %s: %s\n", input.c_str(), err->c_str());
        return nullptr;
    }

    const rip::GameProfile* profile = rip::FindProfile(game);
    if (!profile)
    {
        std::fprintf(stderr,
                     "error: %s (%s) has no driver profile. GCSF rips games in game mode. Game mode requires a "
                     "profile for the game's code. Supported:",
                     game.Title().c_str(), PrintableId(game.GameId()).c_str());
        const char* separator = " ";
        for (const rip::GameProfile& known : rip::KnownProfiles())
        {
            std::fprintf(stderr, "%s%s (%s)", separator, known.name, PrintableId(known.game_id).c_str());
            separator = ", ";
        }

        std::fprintf(stderr, "\n");
    }

    return profile;
}

// Makes `game` read its sound files as the rip plays them: a start-up archive from the archive that packs it, then
// another release's sound files if --sound-files gives them. Returns false after an error message.
bool OpenSoundFiles(disc::GameFiles& game, const rip::GameProfile& profile, const Options& o)
{
    rip::UnpackSoundArchive(game, profile);
    if (o.sound_files.empty())
    {
        return true;
    }

    // The sound files are found by the start-up archive's name.
    if (!rip::HasStartUpArchive(profile))
    {
        std::fprintf(stderr, "error: --sound-files doesn't work with %s\n", profile.name);
        return false;
    }

    std::string error;
    const std::optional<fs::path> folder =
        rip::UseSoundFiles(game, profile, xsflib::rip::InputPath(o.sound_files), &error);
    if (!folder)
    {
        std::fprintf(stderr, "error: --sound-files: %s\n", error.c_str());
        return false;
    }

    std::fprintf(stderr, "note: the sound files come from %s\n", xsflib::Utf8(*folder).c_str());

    return true;
}

// The jobs of the sounds that --only and --bgm pick, then of the sequences that no sound plays. Those are music.
// Streamed sounds (Sound::stream) are left out. The streams of a level's pack (Sound::pack_stream) are ripped. A
// sequence's job takes its copy of the start-up archive from `unplayed`.
std::vector<Job> PickJobs(const std::vector<rip::Sound>& sounds, std::vector<rip::UnplayedSequence>& unplayed,
                          const rip::GameProfile& profile, const Options& o)
{
    std::vector<Job> jobs;
    std::size_t streams = 0;
    const std::vector<uint32_t> numbers = SoundNumbers(sounds);
    for (std::size_t i = 0; i < sounds.size(); i++)
    {
        if (std::regex_search(sounds[i].label, o.only) && (!o.bgm || sounds[i].music))
        {
            if (sounds[i].stream)
            {
                streams++;
                continue;
            }

            jobs.push_back({.index = numbers[i],
                            .sound_id = sounds[i].id,
                            .label = sounds[i].label,
                            .ports = sounds[i].ports,
                            .piece_state = sounds[i].piece_state,
                            .music = sounds[i].music,
                            .stream = sounds[i].pack_stream,
                            .drive_files = sounds[i].drive_files});
        }
    }

    if (streams)
    {
        std::fprintf(stderr, "note: %zu %s left out: GCSF doesn't rip streams\n", streams,
                     streams == 1 ? "stream" : "streams");
    }

    const uint32_t first_unplayed = numbers.empty() ? 0 : numbers.back() + 1;
    for (std::size_t i = 0; i < unplayed.size(); i++)
    {
        rip::UnplayedSequence& u = unplayed[i];
        const rip::Sound sound = rip::SoundOf(u.sound);
        if (std::regex_search(sound.label, o.only))
        {
            jobs.push_back({.index = first_unplayed + static_cast<uint32_t>(i),
                            .sound_id = sound.id,
                            .label = sound.label,
                            .file_name = u.file_name,
                            .archive = FileChunk{profile.sound_archive, std::move(u.sound_archive)},
                            .music = sound.music});
        }
    }

    return jobs;
}

// Builds the library. A game that loads its wave groups as its scenes require them (rip::FindsWaves) first gets the
// start-up archive's wave systems. Each job then gets its wave groups, found with a library that holds no wave archive.
// A library that depends on its sounds (see rip::BuildLibrary) holds only the data that the jobs' sounds read. Returns
// nothing after an error message.
std::optional<GameLibrary> BuildGameLibrary(const disc::GameFiles& game, const rip::GameProfile& profile,
                                            const Options& o, const Tags& common,
                                            const std::vector<uint8_t>& sound_archive, std::vector<Job>& jobs)
{
    GameLibrary library;
    std::string error;
    std::optional<std::vector<std::string>> wave_archives;
    if (rip::FindsWaves(profile))
    {
        try
        {
            library.systems = rip::WaveSystems(profile, sound_archive);
        }
        catch (const xsflib::FormatError& e)
        {
            std::fprintf(stderr, "error: %s: %s\n", profile.sound_archive, e.what());
            return std::nullopt;
        }

        const std::vector<std::string> kNone;
        const std::optional<std::vector<uint8_t>> bare = rip::BuildLibrary(game, profile, common, &error, &kNone);
        if (!bare)
        {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return std::nullopt;
        }

        FindWaveGroups(jobs, *bare, profile, library.systems, o.jobs);

        // A disc holds every archive that its start-up archive names. Another release's files may not.
        if (!o.sound_files.empty())
        {
            DropMissingWaveArchives(game, profile, library.systems, jobs);
        }

        wave_archives = JobArchives(library.systems, jobs);
    }

    std::vector<uint32_t> sounds;
    for (const Job& job : jobs)
    {
        sounds.push_back(job.sound_id);
    }

    std::optional<std::vector<uint8_t>> bytes =
        rip::BuildLibrary(game, profile, common, &error, wave_archives ? &*wave_archives : nullptr, &sounds);
    if (!bytes)
    {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return std::nullopt;
    }

    library.bytes = std::move(*bytes);

    return library;
}

// Reads the packs of the jobs' streams and the ADP files of their drive streams. Returns nothing after an error
// message.
std::optional<Packs> ReadPacks(const disc::GameFiles& game, const std::vector<Job>& jobs)
{
    Packs packs;
    for (const Job& job : jobs)
    {
        std::vector<std::string> paths = job.drive_files;
        if (job.stream)
        {
            paths.push_back(job.stream->pack);
        }

        for (const std::string& path : paths)
        {
            if (packs.contains(path))
            {
                continue;
            }

            try
            {
                packs[path] = disc::ReadGameFile(game, path);
            }
            catch (const xsflib::FormatError& e)
            {
                std::fprintf(stderr, "error: %s\n", e.what());
                return std::nullopt;
            }
        }
    }

    return packs;
}

// The ADP files of a job's drive streams, whole.
std::vector<FileChunk> DriveFiles(const Job& job, const Packs& packs)
{
    std::vector<FileChunk> files;
    for (const std::string& path : job.drive_files)
    {
        files.push_back(FileChunk{path, packs.at(path)});
    }

    return files;
}

// The pack of a stream's job as its .minigcsf contains it: zeros outside the bytes that it keeps.
FileChunk StreamPack(const Job& job, const Packs& packs)
{
    return FileChunk{job.stream->pack, xsflib::KeptBytes(packs.at(job.stream->pack), job.kept)};
}

// Finds the bytes of its pack that each stream's .minigcsf keeps (rip::KeptPackBytes). The stream first plays from its
// whole pack. The bytes that the game reads, and the stream's sectors, are kept. The stream then plays again from the
// pack with zeros in place of the rest. A read outside the kept bytes fails the rip. The second play sets the stream's
// timing. The plays run on `threads` threads. Returns false after an error message.
bool TrimStreamPacks(std::vector<Job>& jobs, const GameLibrary& library, const rip::GameProfile& profile,
                     const Packs& packs, unsigned threads)
{
    const rip::LengthAnalyzer analyzer(library.bytes, profile);
    const auto trim = [&](Job& job)
    {
        if (!job.stream)
        {
            return false;
        }

        const std::vector<uint8_t>& pack = packs.at(job.stream->pack);
        xsflib::ByteRanges reads;
        if (!analyzer.AnalyzeStream(job.sound_id, FileChunk{job.stream->pack, pack}, reads, &job.stop))
        {
            job.stream_error = "the stream doesn't play";
            return false;
        }

        job.kept = rip::KeptPackBytes(reads, *job.stream, static_cast<uint32_t>(pack.size()));
        xsflib::ByteRanges trimmed_reads;
        job.timing = analyzer.AnalyzeStream(job.sound_id, StreamPack(job, packs), trimmed_reads, &job.stop);
        if (!job.timing)
        {
            job.stream_error = "the stream doesn't play from its trimmed pack";
        }

        for (const auto& [first, end] : trimmed_reads)
        {
            if (!xsflib::Covers(job.kept, first, end - first))
            {
                job.stream_error = "the game reads bytes of the trimmed pack that the first play didn't read";
                break;
            }
        }

        return false;
    };
    xsflib::cli::AnalyzeLengths(jobs, threads, trim,
                                {.out_of_memory = "out of memory while playing the streams; try fewer --jobs",
                                 .progress_every = 10,
                                 .progress = "played"});

    bool ok = true;
    for (const Job& job : jobs)
    {
        if (!job.stream_error.empty())
        {
            std::fprintf(stderr, "error: %s: %s\n", job.label.c_str(), job.stream_error.c_str());
            ok = false;
        }
    }

    return ok;
}

// Analyses the length of each job's sound, then takes the sounds that never make a sound out of the jobs. Each sound
// plays in game mode. The sounds whose wave search took longest start first. The progress line comes every 50 sounds.
// For a game whose wave groups were found, the analysis also checks that the sound's groups hold every wave that its
// notes looked up. A wave that no group holds doesn't count. The game has no samples for it either. Returns the number
// of sounds taken out.
std::size_t MeasureJobs(std::vector<Job>& jobs, const GameLibrary& library, const rip::GameProfile& profile,
                        const Packs& packs, unsigned threads)
{
    const bool names_waves = rip::NamesWaves(profile);
    const bool finds_waves = rip::FindsWaves(profile);
    const rip::LengthAnalyzer analyzer(library.bytes, profile);
    const auto analyze = [&](Job& job)
    {
        // TrimStreamPacks has played the streams.
        if (job.stream)
        {
            return true;
        }

        if (!job.drive_files.empty())
        {
            job.timing = analyzer.AnalyzeDriveStream(job.sound_id, DriveFiles(job, packs), &job.stop);
            return true;
        }

        std::vector<jaudio::WaveUse> played;
        job.timing =
            analyzer.Analyze(job.sound_id, job.archive ? &*job.archive : nullptr, names_waves ? &job.waves : nullptr,
                             finds_waves ? &played : nullptr, &job.stop, &job.ports, &job.piece_state,
                             job.music ? xsflib::rip::Limit::kLong : xsflib::rip::Limit::kDefault);
        if (const std::size_t outside = jaudio::MissingWaves(library.systems, job.waves, played))
        {
            std::fprintf(stderr, "warning: %s looked up %zu waves outside its wave groups\n", job.label.c_str(),
                         outside);
        }

        return true;
    };
    xsflib::cli::AnalysisSettings settings = {.out_of_memory = "out of memory during length analysis; try fewer --jobs",
                                              .progress_every = 50};
    for (const Job& job : jobs)
    {
        settings.costs.push_back(job.search_seconds);
    }

    xsflib::cli::AnalyzeLengths(jobs, threads, analyze, settings);

    // A sound that the sound library refuses to start is named as such. A sound that stopped the emulated machine
    // before it made a sound gives the emulation's error. xsflib's SkipSilent takes the other silent sounds out.
    const auto stopped_silent = [](const Job& job)
    {
        if (!job.timing || !job.timing->silent || job.stop.error.empty())
        {
            return false;
        }

        if (job.stop.refused)
        {
            std::fprintf(stderr, "skipped %s: the sound library refuses to start it\n", job.label.c_str());
        }
        else
        {
            std::fprintf(stderr, "skipped %s: the game's code stops before it makes a sound (%s)\n", job.label.c_str(),
                         job.stop.error.c_str());
        }

        return true;
    };
    const std::size_t stopped = std::erase_if(jobs, stopped_silent);

    return stopped + xsflib::cli::SkipSilent(jobs);
}

// Writes the library, then one .minigcsf per job, into the output folder. An earlier rip's library there stays (see
// xsflib::rip::FileNames::LibraryIn). A stream's .minigcsf contains its pack from `packs`, and the .minigcsf of a drive
// stream contains its ADP files. `silent` sounds were left out. Returns 0, or an exit code on an error.
int WriteRip(const std::string& input, const Options& o, xsflib::cli::FileNameRegistries& registries,
             const disc::GameFiles& game, const rip::GameProfile& profile, const std::vector<uint8_t>& library,
             const std::vector<Job>& jobs, const Tags& common, std::size_t silent, const Packs& packs)
{
    const fs::path out_dir = o.out_dir.empty() ? xsflib::rip::DefaultOutputDir(input, "_gcsf") : fs::path(o.out_dir);
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (ec)
    {
        std::fprintf(stderr, "error: can't write %s\n", xsflib::Utf8(out_dir).c_str());
        return 1;
    }

    xsflib::rip::FileNames& names = xsflib::cli::NamesIn(registries, out_dir, ".gcsflib", ".minigcsf");
    std::string library_base = common.at("game");
    if (profile.library_per_disc && game.boot.size() > 6)
    {
        // The disc's number is byte 6 of its header, from 0.
        library_base += " Disc " + std::to_string(game.boot[6] + 1);
    }

    const std::optional<std::string> written = xsflib::cli::WriteLibrary(out_dir, names, library_base, library);
    if (!written)
    {
        return 1;
    }

    const std::string& lib_name = *written;

    // A sequence that no sound plays gives its file's name in gcsf_sound. A driver that NamesWaves gets the sound's
    // waves. A variant of a port effect gets its ports in gcsf_var. A piece whose tracks the game mutes as it starts it
    // gets the children to mute. A stream gets its pack.
    const bool names_waves = rip::NamesWaves(profile);
    const ProcessDescriptor descriptor = rip::LibraryDescriptor(library);
    const auto build = [&lib_name, names_waves, &packs, &descriptor](const Job& job, Tags tags)
    {
        const std::vector<uint32_t>* waves = names_waves ? &job.waves : nullptr;
        if (!job.drive_files.empty())
        {
            return rip::BuildDriveStreamMini(job.sound_id, lib_name, std::move(tags), DriveFiles(job, packs),
                                             descriptor);
        }

        if (job.stream)
        {
            const FileChunk pack = StreamPack(job, packs);
            return rip::BuildMini(job.sound_id, lib_name, std::move(tags), &pack);
        }

        if (!job.archive)
        {
            return rip::BuildMini(job.sound_id, lib_name, std::move(tags), nullptr, waves, &job.ports,
                                  &job.piece_state);
        }

        tags["gcsf_sound"] = job.file_name;

        return rip::BuildMini(job.sound_id, lib_name, std::move(tags), &*job.archive, waves, &job.ports,
                              &job.piece_state);
    };
    if (xsflib::cli::WriteMinis(out_dir, names, jobs, common, xsflib::rip::LengthFrom::kFirstSound, "gcsf_sound",
                                build) < 0)
    {
        return 1;
    }

    std::fprintf(stderr, "%zu %s written%s\n", jobs.size(), jobs.size() == 1 ? "sound" : "sounds",
                 xsflib::cli::SkippedText(0, "", silent, "").c_str());
    xsflib::rip::ReportOutput(out_dir);

    return 0;
}

// Rips one game. Its output folder takes its registry of file names from `registries` (see xsflib::cli::NamesIn).
// Returns 0, or an exit code on an error.
int RipInput(const std::string& input, const Options& o, xsflib::cli::FileNameRegistries& registries)
{
    disc::GameFiles game;
    const rip::GameProfile* profile = OpenGame(input, game);
    if (!profile || !OpenSoundFiles(game, *profile, o))
    {
        return 1;
    }

    std::string error;
    std::optional<rip::GameSounds> listed = rip::ListGameSounds(game, *profile, &error);
    if (!listed)
    {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    for (const std::string& warning : listed->warnings)
    {
        std::fprintf(stderr, "warning: %s\n", warning.c_str());
    }

    if (o.list)
    {
        PrintSounds(game, listed->sounds, listed->unplayed);
        return 0;
    }

    std::vector<Job> jobs = PickJobs(listed->sounds, listed->unplayed, *profile, o);
    if (jobs.empty())
    {
        if (o.only_text.empty())
        {
            std::fputs(o.bgm ? "error: no music found (--bgm)\n" : "error: no sounds found\n", stderr);
        }
        else
        {
            std::fprintf(stderr, "error: no %s matches '%s'\n", o.bgm ? "music" : "sound", o.only_text.c_str());
        }

        return 1;
    }

    // The game tag: --game, or else the title in the disc header, or else the input's name.
    std::string game_name = o.game_name.empty() ? game.Title() : o.game_name;
    if (game_name.empty())
    {
        game_name = xsflib::rip::NameOfInput(input);
    }

    const Tags common = xsflib::cli::RipTags(o, game_name, "gcsf", "game");
    std::optional<GameLibrary> library = BuildGameLibrary(game, *profile, o, common, listed->sound_archive, jobs);
    if (!library)
    {
        return 1;
    }

    // A stream's .minigcsf contains the bytes of its pack that the game reads. The plays that find them give the
    // streams' timings too.
    const std::optional<Packs> packs = ReadPacks(game, jobs);
    if (!packs || !TrimStreamPacks(jobs, *library, *profile, *packs, o.jobs))
    {
        return 1;
    }

    if (!o.lengths)
    {
        for (Job& job : jobs)
        {
            job.timing.reset();
        }
    }

    const std::size_t silent = o.lengths ? MeasureJobs(jobs, *library, *profile, *packs, o.jobs) : 0;
    if (jobs.empty())
    {
        std::fprintf(stderr, "error: none of the selected sounds makes a sound\n");
        return 1;
    }

    // A library with zeros in place of what its sounds don't read (rip::TrimsLibrary) is built again without the
    // sounds that make no sound.
    if (silent && rip::TrimsLibrary(*profile))
    {
        library = BuildGameLibrary(game, *profile, o, common, listed->sound_archive, jobs);
        if (!library)
        {
            return 1;
        }
    }

    return WriteRip(input, o, registries, game, *profile, library->bytes, jobs, common, silent, *packs);
}

} // namespace

int main(int argc, char** argv)
{
    xsflib::cli::RipTool<Options> tool;
    tool.name = "gcsfrip";
    tool.version = GCSF_VERSION;
    tool.usage = kUsage;
    tool.modes = false;
    tool.archives = false;
    // Each analysis emulates 40 MiB of main memory and ARAM. A 32-bit build has only 2 GiB of address space. It runs at
    // most 8 analyses.
    tool.max_jobs_32bit = 8;
    tool.parse_option = [](const std::string& option, const std::function<std::string()>& next, Options& o)
    {
        if (option != "--sound-files")
        {
            return -1;
        }

        o.sound_files = next();

        return 0;
    };
    tool.rip_input = RipInput;

    return xsflib::cli::RunRipTool(tool, argc, argv);
}
