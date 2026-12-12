// SPDX-License-Identifier: MIT

// The catalogue of a MusyX game's sounds for driver/musyx.c (docs/gcsf.md, "MusyX catalogue"). The ripper gathers each
// sound's song and groups from the game's files. The library holds them as files that the driver reads. The length
// analysis reads how a song's tracks loop from its file.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ntdlib/disc/game.h"
#include "ntdlib/musyx/catalogue.h"

#include "rip/rip.h"

namespace gcsf::rip
{

struct MusyXCatalogue
{
    // MusyX's four files for one or more groups: the project, the pool, the sample directory and the samples.
    using FileSet = ntdlib::musyx::FileSet;

    // A group that a sound pushes: its MusyX group ID and the file set that holds it.
    struct Group
    {
        uint16_t id = 0;
        uint16_t set = 0;
    };

    // A word that the driver writes into the game's memory before it sets up the aux effects.
    struct Write
    {
        uint32_t address = 0;
        uint32_t value = 0;
    };

    // A MIDI controller that the driver sets on an effect once the effect starts: through sndFXCtrl, or with `fine`
    // through sndFXCtrl14. That one takes a 14-bit value, such as the pitch wheel's. driver/musyx_song_controls.c also
    // sets a song's controllers, through sndSeqCntrl, on the song's MIDI channel `channel`.
    struct Control
    {
        uint8_t controller = 0;
        bool fine = false;
        uint16_t value = 0;
        uint8_t channel = 0;
    };

    // A stream is a stream of a level's cutscenes (see rip/streams.h), and a drive stream the drive's audio streams
    // that a level's script plays (see rip/drive_streams.h). driver/musyx_studios.c plays both.
    enum class Kind : uint8_t
    {
        kSong = 0,
        kEffect = 1,
        kStream = 2,
        kDriveStream = 3,
    };

    // A sound: its label, what MusyX plays, the groups that it pushes first, its words, and its controllers.
    // The rip lists a song as music, and an effect whose `music` is set. The game plays such an effect as its music. A
    // song whose `sound_effect` is set isn't music: the game plays it as a sound effect.
    struct Entry
    {
        std::string label;
        Kind kind = Kind::kSong;
        uint8_t volume = kDefaultVolume;
        uint8_t pan = kDefaultPan;
        uint8_t studio = 0;
        uint16_t id = 0;         // MusyX's song ID or effect ID, or the low half of a stream's ID
        uint16_t song_group = 0; // a song's group for sndSeqPlayEx, or the high half of a stream's ID
        uint16_t song = kNoSong; // the song's file in `songs`, a stream's SLT table in `tables`, or a drive stream's
                                 // program in `programs`
        std::vector<Group> groups;
        std::vector<Write> writes;
        std::vector<Control> controls;
        bool music = false;
        bool sound_effect = false;
        std::optional<PackStream> pack_stream; // a stream's place in its pack (Sound::pack_stream)
        std::vector<std::string> drive_files;  // a drive stream's ADP files (Sound::drive_files)
    };

    // The volume and the pan that leave a sound at MusyX's defaults, and a song number that means no song.
    static constexpr uint8_t kDefaultVolume = 0xff;
    static constexpr uint8_t kDefaultPan = 0xff;
    static constexpr uint16_t kNoSong = 0xffff;

    std::vector<FileSet> sets;
    std::vector<std::vector<uint8_t>> songs;
    std::vector<std::vector<uint8_t>> tables;   // the levels' SLT tables that the streams' entries name
    std::vector<std::vector<uint8_t>> programs; // the drive streams' programs that their entries name
    std::vector<Entry> entries;

    // What the reader of the game's files leaves out of the sounds' settings (ntdlib's Catalogue::warnings).
    std::vector<std::string> warnings;
};

// The catalogue of the game's sounds, from its files as the profile's `musyx_files` says. Throws xsflib::FormatError if
// a file is missing or damaged.
MusyXCatalogue GatherMusyX(const disc::GameFiles& game, const GameProfile& profile);

// The catalogue's path in the library.
inline constexpr char kMusyXCatalogue[] = "MusyX/sounds.bin";

// The catalogue's file, at kMusyXCatalogue in the library. The driver reads a sound's entry from it.
std::vector<uint8_t> CatalogueFile(const MusyXCatalogue& catalogue);

// What the length analysis reads of a sound in the catalogue's file: its kind, and the number of its song's file
// (MusyXPath).
struct CatalogueSound
{
    MusyXCatalogue::Kind kind = MusyXCatalogue::Kind::kSong;
    uint16_t song = MusyXCatalogue::kNoSong;
};

// Sound `number` of a catalogue's file (CatalogueFile), or nothing if the file has no such sound.
std::optional<CatalogueSound> ReadCatalogueSound(std::span<const uint8_t> file, uint32_t number);

// The file sets and the songs of a catalogue that some sounds use, by their numbers in `sets` and `songs`.
struct MusyXFilesInUse
{
    std::vector<bool> sets;
    std::vector<bool> songs;
};

// The file sets and the songs that the sounds numbered in `sounds` use: the sets of their groups and their songs'
// files. The driver reads no other set or song for them. A number outside the catalogue uses none.
MusyXFilesInUse FilesInUse(const MusyXCatalogue& catalogue, std::span<const uint32_t> sounds);

// The path of a file set's file, a song's file, an SLT table or a drive stream's program in the library: "MusyX/", the
// number, and the extension (".proj", ".pool", ".sdir", ".samp", ".sng", ".slt" or ".dtk").
std::string MusyXPath(uint32_t number, const char* extension);

// How the tracks of a MusyX song loop. A song whose info word, at 0x10 in its SNG file, has bit 31 set puts each of its
// 64 tracks in one of 16 sections. The word at 0x54 gives the offset of the table of the tracks' sections. Each section
// has a loop point and loops apart from the others. Any other song keeps every track in section 0. A section loops when
// one of its tracks ends in a loop entry: a region whose pattern is 0xFFFE. The defaults keep every track in section 0,
// and section 0 loops.
struct MusyXSections
{
    static constexpr std::size_t kTracks = 64;
    static constexpr std::size_t kSections = 16;

    std::array<uint8_t, kTracks> of_track = {}; // each track's section
    uint16_t looping = 1;                       // a bit for each section that loops
};

// The sections of the song in `song`, an SNG file. A track whose regions run past the end of the file, or whose section
// is 16 or more, doesn't loop.
MusyXSections SectionsOf(std::span<const uint8_t> song);

} // namespace gcsf::rip
