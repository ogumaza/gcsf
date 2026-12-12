// SPDX-License-Identifier: MIT

// The streams of a game's level packs (see streams.h).

#include "rip/streams.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ntdlib/disc/game.h"
#include "ntdlib/dol.h"
#include "ntdlib/musyx/geist_levels.h"
#include "ntdlib/nspace/sdf_pack.h"
#include "xsflib/binary.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/bytes.h"
#include "xsflib/sha1.h"

namespace gcsf::rip
{
namespace
{

namespace musyx = ntdlib::musyx;
namespace nspace = ntdlib::nspace;

// The longest name of a stream that the search of main.dol takes (see StreamNames).
constexpr std::size_t kLongestName = 64;

// The SHA-1 of a stream's bytes: each channel's header, then its DSP-ADPCM bytes.
xsflib::Sha1::Digest StreamHash(const nspace::SdfStream& stream)
{
    xsflib::Sha1 sha1;
    for (uint32_t c = 0; c < nspace::kSdfChannels; c++)
    {
        const nspace::SdfChannelHeader& header = stream.headers[c];
        std::array<uint8_t, 4 + 16 * 2 + 4 * 2> fields{};
        xsflib::StoreBe32(&fields[0], header.sample_rate);
        for (std::size_t i = 0; i < header.coefs.size(); i++)
        {
            xsflib::StoreBe16(&fields[4 + i * 2], static_cast<uint16_t>(header.coefs[i]));
        }

        xsflib::StoreBe16(&fields[36], header.gain);
        xsflib::StoreBe16(&fields[38], header.pred_scale);
        xsflib::StoreBe16(&fields[40], static_cast<uint16_t>(header.hist1));
        xsflib::StoreBe16(&fields[42], static_cast<uint16_t>(header.hist2));
        sha1.Update(fields);
        sha1.Update(stream.adpcm[c]);
    }

    return sha1.Finish();
}

// The names in main.dol of the streams in `ids`, by ID: each string of printable ASCII, up to kLongestName bytes and
// ended by a zero, whose ID (SltId) is one of `ids`. The first such string of an ID gives its name.
std::map<uint32_t, std::string> StreamNames(std::span<const uint8_t> dol_file, const std::vector<uint32_t>& ids)
{
    std::map<uint32_t, std::string> names;
    const ntdlib::Dol dol = ntdlib::Dol::ParseMain(dol_file);
    for (const ntdlib::Dol::Section& section : dol.Sections())
    {
        std::size_t start = 0;
        for (std::size_t i = 0; i < section.data.size(); i++)
        {
            const uint8_t byte = section.data[i];
            if (byte >= 0x20 && byte < 0x7f)
            {
                continue;
            }

            if (byte == 0 && i > start && i - start <= kLongestName)
            {
                const std::string text(section.data.begin() + static_cast<std::ptrdiff_t>(start),
                                       section.data.begin() + static_cast<std::ptrdiff_t>(i));
                const uint32_t id = musyx::SltId(text);
                if (std::find(ids.begin(), ids.end(), id) != ids.end())
                {
                    names.emplace(id, text);
                }
            }

            start = i + 1;
        }
    }

    return names;
}

// The folder of a path on the disc: "01A_X" for "01A_X/01A_X.SDF_GC".
std::string FolderOf(const std::string& path)
{
    return path.substr(0, path.find('/'));
}

// An A stream of an SLT table as the rip finds it, in the order of the levels and of the pack's sectors.
struct Place
{
    std::string label; // "<pack's folder>-NN"
    uint32_t id = 0;
    uint32_t table = 0;
    PackStream place;
    xsflib::Sha1::Digest hash{};
};

// The A streams of `level`'s table, as places in the pack `pack`, in the order of the pack's sectors.
std::vector<Place> PlacesOf(const musyx::GeistLevelPack& level, std::span<const uint8_t> pack, uint32_t table)
{
    const nspace::SdfPack read = nspace::ReadSdfPack(pack);
    std::vector<Place> places;
    for (const musyx::SltEntry& entry : level.table.entries)
    {
        const musyx::SltDescriptor* audio = entry.Audio();
        if (!audio)
        {
            continue;
        }

        const uint32_t first_sector = entry.first_sector + audio->start;
        const auto stream =
            std::find_if(read.streams.begin(), read.streams.end(),
                         [first_sector](const nspace::SdfStream& s) { return s.first_sector == first_sector; });
        if (stream == read.streams.end())
        {
            throw xsflib::FormatError(level.script + "'s SLT table has an A stream at sector " +
                                      std::to_string(first_sector) + ", where " + level.pack + " has none");
        }

        const auto number = static_cast<std::size_t>(stream - read.streams.begin());
        char suffix[16];
        std::snprintf(suffix, sizeof(suffix), "-%02zu", number);
        const std::pair<uint32_t, uint32_t> bytes = nspace::StreamSectors(*stream);
        places.push_back({.label = FolderOf(level.pack) + suffix,
                          .id = entry.id,
                          .table = table,
                          .place = {.pack = level.pack, .first = bytes.first, .end = bytes.second},
                          .hash = StreamHash(*stream)});
    }

    std::stable_sort(places.begin(), places.end(),
                     [](const Place& a, const Place& b) { return a.place.first < b.place.first; });

    return places;
}

// The IDs that the levels' scripts play or preload.
std::vector<uint32_t> ScriptStreams(const disc::GameFiles& game, const std::vector<musyx::GeistLevelPack>& levels)
{
    std::vector<uint32_t> ids;
    for (const musyx::GeistLevelPack& level : levels)
    {
        for (const musyx::StreamCall& call :
             musyx::ReadStreamCalls(disc::ReadGameFile(game, level.script), level.script))
        {
            const bool plays =
                call.kind == musyx::StreamCall::Kind::kPlayRta || call.kind == musyx::StreamCall::Kind::kPreloadRta;
            if (plays && call.id)
            {
                ids.push_back(*call.id);
            }
        }
    }

    return ids;
}

} // namespace

LevelStreams GatherLevelStreams(const disc::GameFiles& game, const GameProfile& profile)
{
    const std::vector<musyx::GeistLevelPack> levels = musyx::GeistLevelPacks(game, profile.musyx_levels);
    LevelStreams streams;
    std::vector<Place> places;
    for (const musyx::GeistLevelPack& level : levels)
    {
        if (level.pack.empty())
        {
            streams.warnings.push_back("the disc doesn't have the pack " + level.table.pack + " that " + level.script +
                                       " names. Its streams are left out.");
            continue;
        }

        const std::vector<uint8_t> pack = disc::ReadGameFile(game, level.pack);
        std::vector<Place> found = PlacesOf(level, pack, static_cast<uint32_t>(streams.tables.size()));
        places.insert(places.end(), found.begin(), found.end());
        streams.tables.push_back(level.table.data);
    }

    std::vector<uint32_t> played = ScriptStreams(game, levels);
    played.insert(played.end(), profile.musyx_code_streams.begin(), profile.musyx_code_streams.end());

    std::vector<uint32_t> ids;
    for (const Place& place : places)
    {
        ids.push_back(place.id);
    }

    const std::map<uint32_t, std::string> names = StreamNames(game.dol, ids);

    // Each stream once, at its first place. A stream plays if any of its places does.
    std::vector<LevelStream> listed;
    std::vector<xsflib::Sha1::Digest> hashes;
    for (const Place& place : places)
    {
        const bool plays = std::find(played.begin(), played.end(), place.id) != played.end();
        const auto same = std::find(hashes.begin(), hashes.end(), place.hash);
        if (same != hashes.end())
        {
            LevelStream& first = listed[static_cast<std::size_t>(same - hashes.begin())];
            first.place.copies.push_back(place.label);
            first.place.played = first.place.played || plays;
            continue;
        }

        const auto name = names.find(place.id);
        LevelStream stream{.label = name != names.end() ? name->second : place.label,
                           .id = place.id,
                           .table = place.table,
                           .place = place.place};
        stream.place.played = plays;
        listed.push_back(std::move(stream));
        hashes.push_back(place.hash);
    }

    std::stable_partition(listed.begin(), listed.end(), [](const LevelStream& s) { return s.place.played; });
    streams.streams = std::move(listed);

    return streams;
}

xsflib::ByteRanges KeptPackBytes(std::span<const xsflib::ByteRange> reads, const PackStream& place, uint32_t size)
{
    const xsflib::FileBlocks sectors{.block = nspace::kSdfSectorBytes, .origin = 0, .size = size};
    xsflib::ByteRanges kept = xsflib::WidenedToBlocks(reads, sectors);
    xsflib::AddBlocks(kept, place.first, place.end, sectors);

    return kept;
}

} // namespace gcsf::rip
