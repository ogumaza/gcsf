// SPDX-License-Identifier: MIT

// The streams of a game's level packs. driver/musyx_studios.c plays them (GameProfile::musyx_level_streams). Geist
// keeps the streams of each level's cutscenes in the level's pack, `<level>/<level>.SDF_GC` (ntdlib's
// nspace/sdf_pack.h). The level's OLC file contains the SLT table that lists each stream's ID and its sectors in the
// pack (ntdlib's musyx/geist_levels.h). The rip plays each stream through the game's code. A .minigcsf of a stream
// contains the pack as a FILE chunk, with zeros in place of the sectors that the stream doesn't read. The library
// contains no pack.

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "xsflib/byte_ranges.h"

#include "rip/rip.h"

namespace gcsf::rip
{

// A stream as the rip lists it: its label, the half of the song's group and the half of MusyX's ID that contain its ID
// in the catalogue (see MusyXCatalogue::Entry), its SLT table, and its place.
struct LevelStream
{
    std::string label;
    uint32_t id = 0;
    uint32_t table = 0; // in LevelStreams::tables
    PackStream place;
};

// The streams of the game's levels, the SLT tables that the driver loads for them, and the packs that the disc doesn't
// have.
struct LevelStreams
{
    std::vector<std::vector<uint8_t>> tables;
    std::vector<LevelStream> streams;
    std::vector<std::string> warnings;
};

// The streams of the game's level packs. The levels come in the order of the game's table of levels
// (GameProfile::musyx_levels), each pack's streams in the order of their sectors. Each A stream of an SLT table is
// listed once by its bytes: its channel headers and its DSP-ADPCM bytes. The first place in that order sets the
// stream's label, its ID and its pack. The other places that contain the same bytes are its copies. A stream's label is
// the name that the game's code gives its ID, if main.dol contains such a name (a string whose ID, ntdlib's SltId, is
// the stream's). Otherwise it's the pack's folder on the disc, a hyphen and the stream's place in the pack from 00,
// such as "01A_X-00". A stream plays if a level's script plays or preloads one of its places' IDs (VNSPlayRTA,
// VNSPreloadRTA), or if the game's code plays it (GameProfile::musyx_code_streams). The streams that play come first,
// then the others. A level whose pack the disc doesn't have adds a warning, and the list leaves its streams out. Throws
// xsflib::FormatError if a level's script, its table or its pack is damaged, or if a table's A stream starts at no
// stream of the pack.
LevelStreams GatherLevelStreams(const disc::GameFiles& game, const GameProfile& profile);

// The bytes of a pack that a stream's .minigcsf keeps: the bytes that the game read as the rip played the stream
// (`reads`), and the stream's sectors (`place`), each widened to the pack's whole sectors of 0x800 bytes. `size` is the
// pack's size.
xsflib::ByteRanges KeptPackBytes(std::span<const xsflib::ByteRange> reads, const PackStream& place, uint32_t size);

} // namespace gcsf::rip
