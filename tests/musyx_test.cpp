// SPDX-License-Identifier: MIT

// Tests of how a MusyX song's tracks loop (rip::SectionsOf), with made-up SNG files: songs without sections, songs in
// sections, and damaged songs. Then a test of the catalogue's file (rip::CatalogueFile) with an effect's controllers.
// The next test checks the file sets and the songs that some sounds of a made-up catalogue use (rip::FilesInUse). The
// last one checks the programs of the drive's audio streams of a made-up menu's script (rip::DriveStreamPrograms).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ntdlib/musyx/geist_levels.h"
#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "rip/drive_streams.h"
#include "rip/musyx_catalogue.h"

using namespace gcsf;
using xsflib::testing::Check;
using xsflib::testing::ErrorOf;

namespace
{

constexpr uint16_t kNoTrack = 0, kEnd = 0xffff, kLoop = 0xfffe;
constexpr std::size_t kHeader = 0x58, kTrackTable = kHeader, kSectionTable = kTrackTable + 64 * 4;
constexpr std::size_t kRegions = kSectionTable + 64, kEntry = 12;

// A made-up song. `last[k]` is the last entry of track k: kEnd, kLoop, or kNoTrack for a track that the song doesn't
// have. Each track has one region of pattern 0 before it. The song puts its tracks in `sections` if that isn't empty.
std::vector<uint8_t> MakeSong(const std::vector<uint16_t>& last, const std::vector<uint8_t>& sections)
{
    std::vector<uint8_t> song(kRegions + last.size() * 2 * kEntry);
    xsflib::StoreBe32(song.data(), static_cast<uint32_t>(kTrackTable));
    xsflib::StoreBe32(song.data() + 0x10, (sections.empty() ? 0 : 0x80000000u) | 120);
    xsflib::StoreBe32(song.data() + 0x54, static_cast<uint32_t>(kSectionTable));
    for (std::size_t k = 0; k < sections.size(); k++)
    {
        song[kSectionTable + k] = sections[k];
    }

    for (std::size_t k = 0; k < last.size(); k++)
    {
        if (last[k] == kNoTrack)
        {
            continue;
        }

        const std::size_t regions = kRegions + k * 2 * kEntry;
        xsflib::StoreBe32(song.data() + kTrackTable + 4 * k, static_cast<uint32_t>(regions));
        xsflib::StoreBe32(song.data() + regions + kEntry, 3072);
        xsflib::StoreBe16(song.data() + regions + kEntry + 8, last[k]);
    }

    return song;
}

void TestWithoutSections()
{
    const rip::MusyXSections looping = rip::SectionsOf(MakeSong({kNoTrack, kLoop, kEnd, kLoop}, {}));

    bool all_in_0 = true;
    for (const uint8_t section : looping.of_track)
    {
        all_in_0 = all_in_0 && section == 0;
    }

    Check(all_in_0 && looping.looping == 1, "a song without sections keeps its tracks in section 0, which loops");

    const rip::MusyXSections ends = rip::SectionsOf(MakeSong({kEnd, kNoTrack, kEnd}, {}));
    Check(ends.looping == 0, "a song whose tracks all end doesn't loop");
}

void TestSections()
{
    const rip::MusyXSections sections =
        rip::SectionsOf(MakeSong({kLoop, kEnd, kLoop, kLoop, kEnd, kLoop}, {2, 3, 15, 16, 2, 2}));

    Check(sections.of_track[0] == 2 && sections.of_track[1] == 3 && sections.of_track[2] == 15,
          "each track has the section that the table gives it");
    Check(sections.looping == (1u << 2 | 1u << 15), "a section loops when one of its tracks loops");
}

void TestDamaged()
{
    std::vector<uint8_t> cut = MakeSong({kLoop, kLoop}, {1, 4});
    cut.resize(cut.size() - kEntry);
    Check(rip::SectionsOf(cut).looping == 1u << 1, "a track whose regions run past the end of the file doesn't loop");

    const std::vector<uint8_t> kShortFile(0x10);
    Check(rip::SectionsOf(kShortFile).looping == 0, "a file shorter than a header has no loops");

    std::vector<uint8_t> no_table = MakeSong({kLoop}, {5});
    xsflib::StoreBe32(no_table.data() + 0x54, static_cast<uint32_t>(no_table.size()));
    Check(rip::SectionsOf(no_table).looping == 1, "without the table of sections, every track is in section 0");
}

// The catalogue's file (rip::CatalogueFile) for a song without controllers and an effect with a word and two
// controllers. The layout is the one in docs/gcsf.md, "MusyX catalogue": a header of 32 bytes, 20 bytes for each sound,
// 4 for each group entry and 8 for each word. An effect's controllers follow its words. Bit 8 of a controller's first
// value picks sndFXCtrl14.
void TestControllers()
{
    rip::MusyXCatalogue catalogue;
    rip::MusyXCatalogue::Entry song;
    song.id = 3;
    song.song = 0;
    song.groups = {{1, 0}};
    catalogue.entries.push_back(song);

    rip::MusyXCatalogue::Entry effect;
    effect.kind = rip::MusyXCatalogue::Kind::kEffect;
    effect.volume = 0x7f;
    effect.pan = 0x40;
    effect.id = 0x26d;
    effect.groups = {{5, 0}};
    effect.writes = {{0x803e17ec, 10}};
    effect.controls = {{.controller = 7, .value = 90}, {.controller = 0x80, .fine = true, .value = 0x2aaa}};
    catalogue.entries.push_back(effect);

    const std::vector<uint8_t> file = rip::CatalogueFile(catalogue);

    Check(file.size() == 32 + 2 * 20 + 2 * 4 + 3 * 8, "the file holds two sounds, two group entries and three words");
    if (file.size() != 32 + 2 * 20 + 2 * 4 + 3 * 8)
    {
        return;
    }

    const uint8_t* sounds = file.data() + 32;
    Check(xsflib::LoadBe16(sounds + 0x12) == 0, "a sound without controllers has 0 at 0x12");
    Check(xsflib::LoadBe32(file.data() + 0x18) == 3, "the header counts the controllers among the words");
    const uint8_t* entry = sounds + 20;
    Check(entry[0] == 1 && entry[1] == 0x7f && entry[2] == 0x40 && xsflib::LoadBe16(entry + 4) == 0x26d,
          "the effect's kind, volume, pan and ID");
    Check(xsflib::LoadBe16(entry + 0x0e) == 0 && xsflib::LoadBe16(entry + 0x10) == 1 &&
              xsflib::LoadBe16(entry + 0x12) == 2,
          "the effect's first word, its number of words and its number of controllers");
    const uint8_t* words = file.data() + xsflib::LoadBe32(file.data() + 0x1c);
    Check(xsflib::LoadBe32(words) == 0x803e17ec && xsflib::LoadBe32(words + 4) == 10, "the word comes first");
    Check(xsflib::LoadBe32(words + 8) == 7 && xsflib::LoadBe32(words + 12) == 90, "then controller 7 and its value");
    Check(xsflib::LoadBe32(words + 16) == 0x180 && xsflib::LoadBe32(words + 20) == 0x2aaa,
          "then the pitch wheel, with bit 8 for sndFXCtrl14");
}

// A song's controllers (driver/musyx_song_controls.c) give the song's MIDI channel in bits 16 to 23 of the first value.
void TestSongControllers()
{
    rip::MusyXCatalogue catalogue;
    rip::MusyXCatalogue::Entry song;
    song.id = 0x7a;
    song.song = 0;
    song.groups = {{0x100, 0}};
    song.controls = {{.controller = 7, .value = 80, .channel = 5}, {.controller = 10, .value = 64, .channel = 5}};
    catalogue.entries.push_back(song);

    const std::vector<uint8_t> file = rip::CatalogueFile(catalogue);

    Check(file.size() == 32 + 20 + 4 + 2 * 8, "the file holds one sound, one group entry and two words");
    if (file.size() != 32 + 20 + 4 + 2 * 8)
    {
        return;
    }

    const uint8_t* entry = file.data() + 32;
    Check(entry[0] == 0 && xsflib::LoadBe16(entry + 0x10) == 0 && xsflib::LoadBe16(entry + 0x12) == 2,
          "a song with two controllers and no words");
    const uint8_t* words = file.data() + xsflib::LoadBe32(file.data() + 0x1c);
    Check(xsflib::LoadBe32(words) == 0x50007 && xsflib::LoadBe32(words + 4) == 80, "CC7 on channel 5, at 80");
    Check(xsflib::LoadBe32(words + 8) == 0x5000a && xsflib::LoadBe32(words + 12) == 64, "CC10 on channel 5, at 64");
}

// A catalogue of four file sets and three songs. Sound 0 plays song 2 and has groups in sets 0 and 3. Sound 1 is an
// effect. Its group is in set 1. Sound 2 plays song 0 and has a group in set 2. Sounds 0 and 1 and a number past the
// last sound use sets 0, 1 and 3 and song 2.
void TestFilesInUse()
{
    rip::MusyXCatalogue catalogue;
    catalogue.sets.resize(4);
    catalogue.songs.resize(3);

    rip::MusyXCatalogue::Entry song;
    song.song = 2;
    song.groups = {{1, 0}, {2, 3}};
    catalogue.entries.push_back(song);

    rip::MusyXCatalogue::Entry effect;
    effect.kind = rip::MusyXCatalogue::Kind::kEffect;
    effect.groups = {{5, 1}};
    catalogue.entries.push_back(effect);

    rip::MusyXCatalogue::Entry other;
    other.song = 0;
    other.groups = {{6, 2}};
    catalogue.entries.push_back(other);

    // A drive stream's number names its program, not a song.
    rip::MusyXCatalogue::Entry drive;
    drive.kind = rip::MusyXCatalogue::Kind::kDriveStream;
    drive.song = 1;
    catalogue.entries.push_back(drive);

    const std::vector<uint32_t> kSounds = {0, 1, 3, 7};

    const rip::MusyXFilesInUse use = rip::FilesInUse(catalogue, kSounds);
    const rip::MusyXFilesInUse none = rip::FilesInUse(catalogue, {});

    Check(use.sets == std::vector<bool>{true, true, false, true}, "the sounds use the sets of their groups");
    Check(use.songs == std::vector<bool>{false, false, true}, "the sounds use their songs' files");
    Check(none.sets == std::vector<bool>(4) && none.songs == std::vector<bool>(3), "no sounds use no files");
}

// The calls of a made-up menu's script, as ReadStreamCalls gives them: the start (0x2170BB9E) preloads a stream of the
// pack, stops the tracks, removes them, adds an intro with an event and a loop without one, plays them, and starts a
// timer whose case the script doesn't have. The intro's end (0xBD6D3BC2) starts a timer. The timer's case (0x36C759A6)
// removes the intro and repeats the loop.
std::vector<ntdlib::musyx::StreamCall> MenuCalls()
{
    using Kind = ntdlib::musyx::StreamCall::Kind;
    constexpr uint32_t kStart = 0x2170BB9E, kIntroEnd = 0xBD6D3BC2, kTimer = 0x36C759A6;
    const std::string kIntro = "P:\\Music\\menuIntro.wav", kLoop = "P:\\Music\\menuLoop.wav";
    return {
        {.kind = Kind::kPreloadRta, .message = kStart, .id = 0x680E2E3A},
        {.kind = Kind::kStopStreamingAudio, .message = kStart},
        {.kind = Kind::kRemoveAllAudioStreams, .message = kStart},
        {.kind = Kind::kAddAudioStream, .message = kStart, .path = kIntro, .event = kIntroEnd},
        {.kind = Kind::kAddAudioStream, .message = kStart, .path = kLoop, .event = 0},
        {.kind = Kind::kPlayStreamingAudio, .message = kStart},
        {.kind = Kind::kCreateTimer, .message = kStart, .event = 0x23BD2B, .milliseconds = 500},
        {.kind = Kind::kCreateTimer, .message = kIntroEnd, .event = kTimer, .milliseconds = 500},
        {.kind = Kind::kRemoveAudioStream, .message = kTimer, .path = kIntro},
        {.kind = Kind::kRepeatOne, .message = kTimer},
        {.kind = Kind::kStopStreamingAudio, .message = 0xE5200BBF},
    };
}

// The first `count` words of a program's file.
std::vector<uint32_t> ProgramWords(const std::vector<uint8_t>& file, std::size_t count)
{
    std::vector<uint32_t> words;
    for (std::size_t i = 0; i < count && i * 4 + 4 <= file.size(); i++)
    {
        words.push_back(xsflib::LoadBe32(file.data() + i * 4));
    }

    return words;
}

// The text of a program's file from `at` to its first zero.
std::string TextAt(const std::vector<uint8_t>& file, std::size_t at)
{
    std::string text;
    while (at < file.size() && file[at] != 0)
    {
        text += static_cast<char>(file[at++]);
    }

    return text;
}

// The menu's programs: the intro, then the loop, with the steps and the paths that the driver reads
// (play_drive_stream in driver/musyx.c).
void TestDrivePrograms()
{
    const std::vector<ntdlib::musyx::StreamCall> calls = MenuCalls();
    const std::vector<rip::DriveStreamProgram> programs = rip::DriveStreamPrograms(calls);
    if (!Check(programs.size() == 2, "two programs"))
    {
        return;
    }

    constexpr uint32_t kStart = 0x2170BB9E, kIntroEnd = 0xBD6D3BC2, kTimer = 0x36C759A6;
    const rip::DriveStreamProgram& intro = programs[0];
    const uint32_t intro_path = 8 + 8 * 16;
    const uint32_t loop_path = intro_path + static_cast<uint32_t>(std::string("P:\\Music\\menuIntro.wav").size()) + 1;
    Check(intro.label == "menuIntro" &&
              intro.tracks == std::vector<std::string>{"P:\\Music\\menuIntro.wav", "P:\\Music\\menuLoop.wav"},
          "the intro's label and tracks");
    Check(ProgramWords(intro.file, 2 + 8 * 4) ==
              std::vector<uint32_t>{8,      kStart, kStart, 0x2407,     0,         0,      kStart, 0x2405,    0,
                                    0,      kStart, 0x2403, intro_path, kIntroEnd, kStart, 0x2403, loop_path, 0,
                                    kStart, 0x2406, 0,      0,          kIntroEnd, 0,      500,    kTimer,    kTimer,
                                    0x2404, 2,      0,      kTimer,     0x240B,    0,      0},
          "the intro's steps: the start, the intro's end, then the timer's case that removes step 2's track");
    Check(TextAt(intro.file, intro_path) == "P:\\Music\\menuIntro.wav" &&
              TextAt(intro.file, loop_path) == "P:\\Music\\menuLoop.wav" && intro.file.size() % 4 == 0,
          "the intro's paths");

    const rip::DriveStreamProgram& loop = programs[1];
    const uint32_t only_path = 8 + 5 * 16;
    Check(loop.label == "menuLoop" && loop.tracks == std::vector<std::string>{"P:\\Music\\menuLoop.wav"},
          "the loop's label and track");
    Check(ProgramWords(loop.file, 2 + 5 * 4) ==
              std::vector<uint32_t>{5,      kStart,    kStart, 0x2407, 0,      0, kStart, 0x2405, 0,      0, kStart,
                                    0x2403, only_path, 0,      kStart, 0x240B, 0, 0,      kStart, 0x2406, 0, 0},
          "the loop's steps: the start without the intro, with the repeat before the play");
    Check(TextAt(loop.file, only_path) == "P:\\Music\\menuLoop.wav", "the loop's path");

    // A script without tracks has no program.
    const std::vector<ntdlib::musyx::StreamCall> none(calls.begin(), calls.begin() + 1);
    Check(rip::DriveStreamPrograms(none).empty(), "no program without tracks");
}

} // namespace

int main()
{
    TestWithoutSections();
    TestSections();
    TestDamaged();
    TestControllers();
    TestSongControllers();
    TestFilesInUse();
    TestDrivePrograms();

    return xsflib::testing::Summary("musyx");
}
