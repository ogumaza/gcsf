// SPDX-License-Identifier: MIT

#include "rip/musyx_catalogue.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/disc/game.h"
#include "ntdlib/musyx/catalogue.h"
#include "xsflib/binary.h"
#include "xsflib/bytes.h"

#include "gcsf/format.h"
#include "rip/drive_streams.h"
#include "rip/rip.h"
#include "rip/sound_libraries.h"
#include "rip/streams.h"

namespace gcsf::rip
{
namespace
{

using ntdlib::musyx::CatalogueLayout;
using ntdlib::musyx::ChorusSettings;
using ntdlib::musyx::ReverbSettings;

// The block of studio 0's aux effect `bus` (0 for aux A, 1 for aux B) in the game's memory: the one that the profile's
// `params` give driver/musyx.c, or 0 for none.
uint32_t AuxBlock(const GameProfile& profile, uint32_t bus)
{
    const uint32_t index = kMusyXAuxBlocks + bus;
    return index < profile.params.size() ? profile.params[index] : 0;
}

// The words that give the reverb in `block` the settings `reverb`. SND_AUX_REVERBSTD holds them from 0x140: the
// coloration, the mix, the time, the damping and the pre-delay, as floats. SND_AUX_REVERBHI holds them from 0x1C8, and
// the crosstalk after them. A reverb without a block or without settings gets no words.
void AddReverb(std::vector<MusyXCatalogue::Write>& writes, uint32_t block, const std::optional<ReverbSettings>& reverb)
{
    constexpr uint32_t kStandardSettings = 0x140, kHighSettings = 0x1c8;
    if (block == 0 || !reverb)
    {
        return;
    }

    const float settings[] = {reverb->coloration, reverb->mix,       reverb->time,
                              reverb->damping,    reverb->pre_delay, reverb->crosstalk};
    const uint32_t at = block + (reverb->standard ? kStandardSettings : kHighSettings);
    const std::size_t count = std::size(settings) - (reverb->standard ? 1 : 0);
    for (std::size_t i = 0; i < count; i++)
    {
        writes.push_back({at + static_cast<uint32_t>(i) * 4, std::bit_cast<uint32_t>(settings[i])});
    }
}

// The words that give the chorus in `block` the settings `chorus`. SND_AUX_CHORUS holds them from 0x90: the base delay,
// the variation and the period, as words. A chorus without a block or without settings gets no words.
void AddChorus(std::vector<MusyXCatalogue::Write>& writes, uint32_t block, const std::optional<ChorusSettings>& chorus)
{
    constexpr uint32_t kChorusSettings = 0x90;
    if (block == 0 || !chorus)
    {
        return;
    }

    for (uint32_t i = 0; i < chorus->size(); i++)
    {
        writes.push_back({block + kChorusSettings + i * 4, (*chorus)[i]});
    }
}

// The address of driver/musyx.c's parameter `index` in the driver's block (see kMusyXAuxCallbacks). A sound's words can
// change the parameter there.
uint32_t MusyXParameter(uint32_t index)
{
    return DriverBlock::kAddress + DriverBlock::kProfileOffset + index * 4;
}

// The module of `catalogue` that plays `sound`, or nullptr for a game whose catalogue has no modules.
const ntdlib::musyx::Module* ModuleOf(const ntdlib::musyx::Catalogue& catalogue, const ntdlib::musyx::Sound& sound)
{
    return sound.module < catalogue.modules.size() ? &catalogue.modules[sound.module] : nullptr;
}

// The words that make the driver set every group's volume to `volume` after the start-up's sndVolume(127, 0, 0xFF)
// (driver/musyx.c's group_volume). The start-ups of Nintendo Puzzle Collection's menu and Dr. Mario make such a call.
MusyXCatalogue::Write PuzzleGroupVolume(uint8_t volume)
{
    return {MusyXParameter(kMusyXGroupVolume), volume};
}

// The words that make the driver call sndMasterVolume(volume, 0, music, fx) through the profile's sndMasterVolume.
// Yoshi's Cookie's start-up makes such calls for the levels of its options.
std::vector<MusyXCatalogue::Write> PuzzleMasterVolume(uint8_t volume, bool music, bool fx)
{
    return {{MusyXParameter(kMusyXMasterVolume + 1), volume},
            {MusyXParameter(kMusyXMasterVolume + 2), music ? 1u : 0u},
            {MusyXParameter(kMusyXMasterVolume + 3), fx ? 1u : 0u}};
}

// The words that set up studio 0's aux effects as a module of Nintendo Puzzle Collection does (ntdlib::musyx::Module).
// The profile's `params` give aux A MusyX's high-quality reverb and aux B MusyX's chorus. The words write the settings
// of `reverb` into aux A's block, and the settings of `chorus` into aux B's block. A standard reverb on aux A takes the
// callback and the preparation in the profile's `standard_reverb`. Without a chorus, aux B has no effect. The words for
// a standard reverb and for no chorus change the driver's parameters (kMusyXAuxCallbacks).
std::vector<MusyXCatalogue::Write> PuzzleAuxWrites(const GameProfile& profile,
                                                   const std::optional<ReverbSettings>& reverb,
                                                   const std::optional<ChorusSettings>& chorus)
{
    std::vector<MusyXCatalogue::Write> writes;
    AddReverb(writes, AuxBlock(profile, 0), reverb);
    if (reverb && reverb->standard)
    {
        writes.push_back({MusyXParameter(kMusyXAuxCallbacks), profile.standard_reverb[0]});
        writes.push_back({MusyXParameter(kMusyXAuxPreparations), profile.standard_reverb[1]});
    }

    if (chorus)
    {
        AddChorus(writes, AuxBlock(profile, 1), chorus);
    }
    else
    {
        writes.push_back({MusyXParameter(kMusyXAuxCallbacks + 1), 0});
        writes.push_back({MusyXParameter(kMusyXAuxPreparations + 1), 0});
    }

    return writes;
}

// The layout of the catalogue of a game whose profile gives `files`, or nothing for a game without a catalogue.
std::optional<CatalogueLayout> LayoutOf(MusyXFiles files)
{
    switch (files)
    {
    case MusyXFiles::kRetro:
        return CatalogueLayout::kRetro;
    case MusyXFiles::kTales:
        return CatalogueLayout::kTales;
    case MusyXFiles::kStarFox:
        return CatalogueLayout::kStarFox;
    case MusyXFiles::kRogue:
        return CatalogueLayout::kRogueLeader;
    case MusyXFiles::kColosseum:
        return CatalogueLayout::kColosseum;
    case MusyXFiles::kResidentEvil:
        return CatalogueLayout::kResidentEvilZero;
    case MusyXFiles::kResidentEvilSnd:
        return CatalogueLayout::kResidentEvil;
    case MusyXFiles::kPaperMario:
        return CatalogueLayout::kPaperMario;
    case MusyXFiles::kPokemonChannel:
        return CatalogueLayout::kPokemonChannel;
    case MusyXFiles::kRebelStrike:
        return CatalogueLayout::kRebelStrike;
    case MusyXFiles::kPuzzleCollection:
        return CatalogueLayout::kPuzzleCollection;
    case MusyXFiles::kNdDemo:
        return CatalogueLayout::kNdDemo;
    case MusyXFiles::kGeist:
        return CatalogueLayout::kGeist;
    case MusyXFiles::kNone:
        break;
    }

    return std::nullopt;
}

// The places of the game's tables that the catalogue reads, from the profile.
ntdlib::musyx::CatalogueTables TablesOf(const GameProfile& profile)
{
    return {.songs = profile.musyx_songs,
            .song_count = profile.musyx_song_count,
            .effects = profile.musyx_effects,
            .effect_count = profile.musyx_effect_count,
            .embedded_dol = profile.embedded_dol,
            .song_reverbs = profile.song_reverbs,
            .file_table = profile.musyx_file_table,
            .file_count = profile.musyx_file_count,
            .reverb_presets = profile.musyx_reverb_presets,
            .viewer_names = profile.viewer_names,
            .viewer_effects = profile.viewer_effects,
            .levels = profile.musyx_levels,
            .song_volumes = profile.musyx_song_volumes};
}

// The words that `sound` of `catalogue` plays with in a game whose sounds share one set-up of the aux effects: the
// settings of aux B's chorus, the profile's `musyx_writes`, then the settings of aux A's reverb and of aux B's. Aux A
// takes the reverb that the catalogue gives the sound (ntdlib::musyx::AuxReverb). The settings go into the blocks of
// the aux effects in the profile's `params`. An effect adds the profile's `musyx_effect_writes`. A song whose fade-in
// differs from the profile's sets the driver's song_fade_in.
std::vector<MusyXCatalogue::Write> CatalogueWrites(const GameProfile& profile,
                                                   const ntdlib::musyx::Catalogue& catalogue,
                                                   const ntdlib::musyx::Sound& sound)
{
    const ntdlib::musyx::Module* module = ModuleOf(catalogue, sound);
    std::vector<MusyXCatalogue::Write> writes;
    AddChorus(writes, AuxBlock(profile, 1), module ? module->chorus : std::nullopt);
    for (const auto& [address, value] : profile.musyx_writes)
    {
        writes.push_back({address, value});
    }

    AddReverb(writes, AuxBlock(profile, 0), ntdlib::musyx::AuxReverb(catalogue, sound));
    AddReverb(writes, AuxBlock(profile, 1), module ? module->aux_b_reverb : std::nullopt);
    if (sound.kind == ntdlib::musyx::SoundKind::kEffect)
    {
        for (const auto& [address, value] : profile.musyx_effect_writes)
        {
            writes.push_back({address, value});
        }
    }

    const uint32_t fade_in = kMusyXSongFadeIn < profile.params.size() ? profile.params[kMusyXSongFadeIn] : 0;
    if (sound.kind == ntdlib::musyx::SoundKind::kSong && sound.fade_in_ms != fade_in)
    {
        writes.push_back({MusyXParameter(kMusyXSongFadeIn), sound.fade_in_ms});
    }

    return writes;
}

// The words that `sound` of Nintendo Puzzle Collection plays with: the set-up of the aux effects of its module
// `module`, then the module's limits of MusyX's voices, then the volume that the module gives every group and the
// master volume that it gives the sound's kind. Aux A takes the reverb that the catalogue gives the sound
// (ntdlib::musyx::AuxReverb). The words write the limits into MusyX's state, at the profile's `musyx_voice_limits`.
std::vector<MusyXCatalogue::Write> PuzzleWrites(const GameProfile& profile, const ntdlib::musyx::Catalogue& catalogue,
                                                const ntdlib::musyx::Module& module, const ntdlib::musyx::Sound& sound)
{
    std::vector<MusyXCatalogue::Write> writes =
        PuzzleAuxWrites(profile, ntdlib::musyx::AuxReverb(catalogue, sound), module.chorus);
    if (module.voices)
    {
        const uint32_t limits = profile.params.at(kMusyXVoices) << 24 | module.voices->music << 16 |
                                module.voices->effects << 8 | profile.params.at(kMusyXStudioCount);
        writes.push_back({profile.musyx_voice_limits, limits});
    }

    if (sound.group_volume)
    {
        writes.push_back(PuzzleGroupVolume(*sound.group_volume));
    }

    if (sound.master_volume)
    {
        const bool song = sound.kind == ntdlib::musyx::SoundKind::kSong;
        const std::vector<MusyXCatalogue::Write> master = PuzzleMasterVolume(*sound.master_volume, song, !song);
        writes.insert(writes.end(), master.begin(), master.end());
    }

    return writes;
}

// The catalogue's entry of `sound` in the profile's game, with the words `writes`. A sound without a volume or a pan
// takes MusyX's. The sound plays on the studio that the profile gives its kind.
MusyXCatalogue::Entry EntryOf(const GameProfile& profile, ntdlib::musyx::Sound sound,
                              std::vector<MusyXCatalogue::Write> writes)
{
    MusyXCatalogue::Entry entry;
    entry.label = std::move(sound.name);
    const bool effect = sound.kind == ntdlib::musyx::SoundKind::kEffect;
    entry.kind = effect ? MusyXCatalogue::Kind::kEffect : MusyXCatalogue::Kind::kSong;
    entry.volume = sound.volume.value_or(MusyXCatalogue::kDefaultVolume);
    entry.pan = sound.pan.value_or(MusyXCatalogue::kDefaultPan);
    entry.studio = effect ? profile.musyx_effect_studio : profile.musyx_song_studio;
    entry.id = sound.id;
    entry.song_group = sound.song_group;
    entry.song = sound.song == ntdlib::musyx::kNoSong ? MusyXCatalogue::kNoSong : static_cast<uint16_t>(sound.song);
    for (const ntdlib::musyx::PushedGroup& group : sound.groups)
    {
        entry.groups.push_back({.id = group.id, .set = static_cast<uint16_t>(group.set)});
    }

    entry.writes = std::move(writes);
    for (const ntdlib::musyx::Control& control : sound.controls)
    {
        entry.controls.push_back({.controller = control.controller,
                                  .fine = control.fine,
                                  .value = static_cast<uint16_t>(control.value),
                                  .channel = control.channel});
    }

    entry.music = sound.music;
    entry.sound_effect = sound.sound_effect;

    return entry;
}

// Adds the streams of the game's levels to `catalogue` (GameProfile::musyx_level_streams): the streams that play before
// the first effect, the others at the end. Each stream's entry gives its ID in its halves, its SLT table in `song` and
// the profile's words for streams.
void AddLevelStreams(MusyXCatalogue& catalogue, const disc::GameFiles& game, const GameProfile& profile)
{
    LevelStreams streams = GatherLevelStreams(game, profile);
    std::vector<MusyXCatalogue::Write> writes;
    for (const auto& [address, value] : profile.musyx_stream_writes)
    {
        writes.push_back({address, value});
    }

    std::vector<MusyXCatalogue::Entry> played, unplayed;
    for (LevelStream& stream : streams.streams)
    {
        MusyXCatalogue::Entry entry;
        entry.label = std::move(stream.label);
        entry.kind = MusyXCatalogue::Kind::kStream;
        entry.id = static_cast<uint16_t>(stream.id);
        entry.song_group = static_cast<uint16_t>(stream.id >> 16);
        entry.song = static_cast<uint16_t>(stream.table);
        entry.writes = writes;
        entry.music = true;
        const bool plays = stream.place.played;
        entry.pack_stream = std::move(stream.place);
        (plays ? played : unplayed).push_back(std::move(entry));
    }

    const auto first_effect =
        std::find_if(catalogue.entries.begin(), catalogue.entries.end(),
                     [](const MusyXCatalogue::Entry& e) { return e.kind == MusyXCatalogue::Kind::kEffect; });
    catalogue.entries.insert(first_effect, std::make_move_iterator(played.begin()),
                             std::make_move_iterator(played.end()));
    catalogue.entries.insert(catalogue.entries.end(), std::make_move_iterator(unplayed.begin()),
                             std::make_move_iterator(unplayed.end()));
    catalogue.tables = std::move(streams.tables);
    catalogue.warnings.insert(catalogue.warnings.end(), streams.warnings.begin(), streams.warnings.end());
}

// Adds the drive's audio streams that the levels' scripts play to `catalogue` (GameProfile::musyx_drive_streams),
// after the songs. Each one's entry names its program in `song`. A drive stream is music.
void AddDriveStreams(MusyXCatalogue& catalogue, const disc::GameFiles& game, const GameProfile& profile)
{
    std::vector<MusyXCatalogue::Entry> entries;
    for (DriveStream& stream : GatherDriveStreams(game, profile, catalogue.warnings))
    {
        MusyXCatalogue::Entry entry;
        entry.label = std::move(stream.program.label);
        entry.kind = MusyXCatalogue::Kind::kDriveStream;
        entry.song = static_cast<uint16_t>(catalogue.programs.size());
        entry.music = true;
        entry.drive_files = std::move(stream.files);
        catalogue.programs.push_back(std::move(stream.program.file));
        entries.push_back(std::move(entry));
    }

    const auto first_other =
        std::find_if(catalogue.entries.begin(), catalogue.entries.end(),
                     [](const MusyXCatalogue::Entry& e) { return e.kind != MusyXCatalogue::Kind::kSong; });
    catalogue.entries.insert(first_other, std::make_move_iterator(entries.begin()),
                             std::make_move_iterator(entries.end()));
}

} // namespace

MusyXCatalogue GatherMusyX(const disc::GameFiles& game, const GameProfile& profile)
{
    const std::optional<CatalogueLayout> layout = LayoutOf(profile.musyx_files);
    if (!layout)
    {
        throw xsflib::FormatError(std::string(profile.name) + " has no catalogue of MusyX sounds");
    }

    ntdlib::musyx::Catalogue read = ntdlib::musyx::ReadCatalogue(*layout, game, TablesOf(profile));
    MusyXCatalogue catalogue;
    catalogue.sets = std::move(read.sets);
    catalogue.songs = std::move(read.songs);
    catalogue.warnings = std::move(read.warnings);
    for (ntdlib::musyx::Sound& sound : read.sounds)
    {
        std::vector<MusyXCatalogue::Write> writes =
            *layout == CatalogueLayout::kPuzzleCollection
                ? PuzzleWrites(profile, read, read.modules.at(sound.module), sound)
                : CatalogueWrites(profile, read, sound);
        catalogue.entries.push_back(EntryOf(profile, std::move(sound), std::move(writes)));
    }

    if (profile.musyx_level_streams)
    {
        AddLevelStreams(catalogue, game, profile);
    }

    if (profile.musyx_drive_streams)
    {
        AddDriveStreams(catalogue, game, profile);
    }

    return catalogue;
}

namespace
{

// The catalogue's file (docs/gcsf.md, "MusyX catalogue"). Its header holds eight words: the magic, the version, then
// the number and the offset of the sounds' entries, of the group entries and of the words. A group entry holds the
// group's ID and the number of its file set, a half each. A word holds an address and a value. Every value is
// big-endian.
constexpr uint32_t kCatalogueMagic = 0x47434d58; // 'GCMX'
constexpr uint32_t kCatalogueVersion = 1;
constexpr uint32_t kHeaderSize = 32, kSoundSize = 20, kGroupSize = 4, kWriteSize = 8;
constexpr uint32_t kHeaderMagic = 0, kHeaderVersion = 4, kHeaderSounds = 8, kHeaderSoundsAt = 12, kHeaderGroups = 16,
                   kHeaderGroupsAt = 20, kHeaderWrites = 24, kHeaderWritesAt = 28;

// The fields of a sound's entry: its kind, its volume, its pan and its studio in a byte each, then halves. The halves
// give MusyX's ID, the song's group, the song's file, the first group entry, the number of group entries, the first
// word, the number of words and the number of controller settings.
constexpr uint32_t kSoundKind = 0, kSoundVolume = 1, kSoundPan = 2, kSoundStudio = 3, kSoundId = 4, kSoundSongGroup = 6,
                   kSoundSong = 8, kSoundFirstGroup = 10, kSoundGroups = 12, kSoundFirstWrite = 14, kSoundWrites = 16,
                   kSoundControls = 18;

} // namespace

std::vector<uint8_t> CatalogueFile(const MusyXCatalogue& catalogue)
{
    std::size_t groups = 0, writes = 0;
    for (const MusyXCatalogue::Entry& entry : catalogue.entries)
    {
        groups += entry.groups.size();
        writes += entry.writes.size() + entry.controls.size();
    }

    if (groups > 0xffff || writes > 0xffff)
    {
        throw xsflib::FormatError("the catalogue of MusyX sounds has too many entries");
    }

    constexpr uint32_t kSoundsAt = kHeaderSize;
    const uint32_t groups_at = kSoundsAt + static_cast<uint32_t>(catalogue.entries.size()) * kSoundSize;
    const uint32_t writes_at = groups_at + static_cast<uint32_t>(groups) * kGroupSize;
    std::vector<uint8_t> file(writes_at + writes * kWriteSize);
    uint8_t* p = file.data();
    xsflib::StoreBe32(p + kHeaderMagic, kCatalogueMagic);
    xsflib::StoreBe32(p + kHeaderVersion, kCatalogueVersion);
    xsflib::StoreBe32(p + kHeaderSounds, static_cast<uint32_t>(catalogue.entries.size()));
    xsflib::StoreBe32(p + kHeaderSoundsAt, kSoundsAt);
    xsflib::StoreBe32(p + kHeaderGroups, static_cast<uint32_t>(groups));
    xsflib::StoreBe32(p + kHeaderGroupsAt, groups_at);
    xsflib::StoreBe32(p + kHeaderWrites, static_cast<uint32_t>(writes));
    xsflib::StoreBe32(p + kHeaderWritesAt, writes_at);

    uint32_t group = 0, write = 0;
    for (std::size_t i = 0; i < catalogue.entries.size(); i++)
    {
        const MusyXCatalogue::Entry& entry = catalogue.entries[i];
        uint8_t* sound = p + kSoundsAt + i * kSoundSize;
        sound[kSoundKind] = static_cast<uint8_t>(entry.kind);
        sound[kSoundVolume] = entry.volume;
        sound[kSoundPan] = entry.pan;
        sound[kSoundStudio] = entry.studio;
        xsflib::StoreBe16(sound + kSoundId, entry.id);
        xsflib::StoreBe16(sound + kSoundSongGroup, entry.song_group);
        xsflib::StoreBe16(sound + kSoundSong, entry.song);
        xsflib::StoreBe16(sound + kSoundFirstGroup, static_cast<uint16_t>(group));
        xsflib::StoreBe16(sound + kSoundGroups, static_cast<uint16_t>(entry.groups.size()));
        xsflib::StoreBe16(sound + kSoundFirstWrite, static_cast<uint16_t>(write));
        xsflib::StoreBe16(sound + kSoundWrites, static_cast<uint16_t>(entry.writes.size()));
        xsflib::StoreBe16(sound + kSoundControls, static_cast<uint16_t>(entry.controls.size()));
        for (const MusyXCatalogue::Group& g : entry.groups)
        {
            xsflib::StoreBe16(p + groups_at + group * kGroupSize, g.id);
            xsflib::StoreBe16(p + groups_at + group * kGroupSize + 2, g.set);
            group++;
        }

        for (const MusyXCatalogue::Write& w : entry.writes)
        {
            xsflib::StoreBe32(p + writes_at + write * kWriteSize, w.address);
            xsflib::StoreBe32(p + writes_at + write * kWriteSize + 4, w.value);
            write++;
        }

        // The controllers follow the words. Bit 8 of the first value picks sndFXCtrl14. Bits 16 to 23 give a song's
        // MIDI channel.
        for (const MusyXCatalogue::Control& c : entry.controls)
        {
            xsflib::StoreBe32(p + writes_at + write * kWriteSize,
                              c.controller | (c.fine ? 0x100u : 0u) | static_cast<uint32_t>(c.channel) << 16);
            xsflib::StoreBe32(p + writes_at + write * kWriteSize + 4, c.value);
            write++;
        }
    }

    return file;
}

std::optional<CatalogueSound> ReadCatalogueSound(std::span<const uint8_t> file, uint32_t number)
{
    if (file.size() < kHeaderSoundsAt + 4 || number >= xsflib::LoadBe32(file.data() + kHeaderSounds))
    {
        return std::nullopt;
    }

    const uint64_t at = uint64_t{xsflib::LoadBe32(file.data() + kHeaderSoundsAt)} + uint64_t{number} * kSoundSize;
    if (at + kSoundSize > file.size())
    {
        return std::nullopt;
    }

    const uint8_t* sound = file.data() + at;
    return CatalogueSound{.kind = static_cast<MusyXCatalogue::Kind>(sound[kSoundKind]),
                          .song = xsflib::LoadBe16(sound + kSoundSong)};
}

MusyXFilesInUse FilesInUse(const MusyXCatalogue& catalogue, std::span<const uint32_t> sounds)
{
    MusyXFilesInUse use{.sets = std::vector<bool>(catalogue.sets.size()),
                        .songs = std::vector<bool>(catalogue.songs.size())};
    for (const uint32_t number : sounds)
    {
        if (number >= catalogue.entries.size())
        {
            continue;
        }

        const MusyXCatalogue::Entry& entry = catalogue.entries[number];
        for (const MusyXCatalogue::Group& group : entry.groups)
        {
            if (group.set < use.sets.size())
            {
                use.sets[group.set] = true;
            }
        }

        // An entry without a song contains kNoSong. That number is past the last song. A stream's entry names its
        // table, and a drive stream's its program.
        const bool song = entry.kind == MusyXCatalogue::Kind::kSong || entry.kind == MusyXCatalogue::Kind::kEffect;
        if (song && entry.song < use.songs.size())
        {
            use.songs[entry.song] = true;
        }
    }

    return use;
}

std::string MusyXPath(uint32_t number, const char* extension)
{
    return "MusyX/" + std::to_string(number) + extension;
}

MusyXSections SectionsOf(std::span<const uint8_t> song)
{
    constexpr std::size_t kInfo = 0x10, kSectionTable = 0x54, kEntry = 12, kPattern = 8;
    constexpr uint32_t kSectioned = 0x80000000;
    constexpr uint16_t kEnd = 0xffff, kLoop = 0xfffe;
    const auto bytes = [&song](std::size_t offset, std::size_t size) -> const uint8_t*
    {
        return offset <= song.size() && size <= song.size() - offset ? song.data() + offset : nullptr;
    };

    // The tracks' sections, and the table of the tracks.
    MusyXSections sections;
    sections.looping = 0;
    const uint8_t* header = bytes(0, kInfo + 4);
    if (header == nullptr)
    {
        return sections;
    }

    if (xsflib::LoadBe32(header + kInfo) & kSectioned)
    {
        const uint8_t* offset = bytes(kSectionTable, 4);
        const uint8_t* table = offset != nullptr ? bytes(xsflib::LoadBe32(offset), MusyXSections::kTracks) : nullptr;
        if (table != nullptr)
        {
            std::copy_n(table, MusyXSections::kTracks, sections.of_track.begin());
        }
    }

    const uint8_t* tracks = bytes(xsflib::LoadBe32(header), MusyXSections::kTracks * 4);
    if (tracks == nullptr)
    {
        return sections;
    }

    // A track's regions end with an end entry or a loop entry.
    for (std::size_t k = 0; k < MusyXSections::kTracks; k++)
    {
        const uint32_t first = xsflib::LoadBe32(tracks + 4 * k);
        const uint8_t section = sections.of_track[k];
        if (first == 0 || section >= MusyXSections::kSections)
        {
            continue;
        }

        for (std::size_t at = first; const uint8_t* entry = bytes(at, kEntry); at += kEntry)
        {
            const uint16_t pattern = xsflib::LoadBe16(entry + kPattern);
            if (pattern == kLoop)
            {
                sections.looping |= static_cast<uint16_t>(1u << section);
            }

            if (pattern == kLoop || pattern == kEnd)
            {
                break;
            }
        }
    }

    return sections;
}

} // namespace gcsf::rip
