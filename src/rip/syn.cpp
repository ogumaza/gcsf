// SPDX-License-Identifier: MIT

// The ripper's parts for games that play their music through the SDK's MIDI sequencer: the songs and the length
// analysis of a song.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/dol.h"
#include "ntdlib/syn/game.h"
#include "xsflib/binary.h"

#include "gcsf/format.h"
#include "gcsf/player.h"
#include "rip/analysis.h"
#include "rip/rip.h"
#include "rip/sound_libraries.h"

namespace gcsf::rip
{
namespace
{

// A song of the SDK's MIDI sequencer (see MeasuredSound). It plays while the driver's handle holds the song's slot in
// the game's sound manager. The driver clears the handle once the sound manager has seen the sequence stop. The CPU
// reaches the profile's `syn_loop` each time a track goes back to the start of its loop.
class SynSong : public MeasuredSound
{
public:
    SynSong(Player& player, const GameProfile& profile)
        : MeasuredSound(player),
          watch_(player.System()->Cpu(), {profile.syn_loop}, [this](uint32_t) { looped_ = true; })
    {
    }

private:
    bool Playing() override
    {
        return Word(DriverBlock::kAddress + DriverBlock::kHandleOffset) != 0;
    }

    bool Looped() override
    {
        return std::exchange(looped_, false);
    }

    bool looped_ = false;
    ScopedWatch watch_; // the song's loop
};

// The song table and the files of the game of `profile` in ntdlib. Throws xsflib::FormatError if ntdlib knows none.
const ntdlib::syn::Game& KnownGame(const GameProfile& profile)
{
    const ntdlib::syn::Game* known = ntdlib::syn::GameOf(profile.dol_sha1);
    if (!known)
    {
        throw xsflib::FormatError(std::string("no song table is known for ") + profile.name);
    }

    return *known;
}

} // namespace

std::vector<Sound> SynSongs(const disc::GameFiles& game, const GameProfile& profile)
{
    const ntdlib::Dol dol = ntdlib::Dol::ParseMain(game.dol);
    const std::vector<ntdlib::syn::Song> songs = ntdlib::syn::Songs(dol, KnownGame(profile));
    std::vector<Sound> sounds;
    for (uint32_t i = 0; i < songs.size(); i++)
    {
        sounds.push_back({i, songs[i].Label(), true});
    }

    return sounds;
}

std::optional<std::string> AddSynFiles(ProgramBuilder& program, const disc::GameFiles& game, const GameProfile& profile)
{
    const ntdlib::syn::Game& known = KnownGame(profile);
    std::vector<uint8_t> archive;
    std::vector<uint8_t> aram_archive;
    if (std::optional<std::string> error = AddDiscFile(program, game, std::string(known.archive), archive))
    {
        return error;
    }

    if (std::optional<std::string> error = AddDiscFile(program, game, std::string(known.aram_archive), aram_archive))
    {
        return error;
    }

    // The sound manager reads a song's samples from the disc's root where the ARAM archive doesn't contain them. Songs
    // can share a file of samples.
    std::vector<uint8_t> decoded;
    const auto in_aram = ntdlib::syn::ArchiveFiles(aram_archive, decoded);
    std::vector<std::string> paths;
    for (const ntdlib::syn::Song& song : ntdlib::syn::Songs(ntdlib::Dol::ParseMain(game.dol), known))
    {
        if (!in_aram.contains(song.samples) && std::ranges::find(paths, song.samples) == paths.end())
        {
            paths.push_back(song.samples);
        }
    }

    return AddDiscFiles(program, game, paths);
}

std::optional<Timing> MeasureSynSong(Player& player, const GameProfile& profile, xsflib::rip::Limit limit)
{
    SynSong song(player, profile);
    return MeasureSound(song, limit);
}

} // namespace gcsf::rip
