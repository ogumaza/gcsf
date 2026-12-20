// SPDX-License-Identifier: MIT

// The length analysis of a game's sounds (LengthAnalyzer): the library's set, the sound's set, and the analysis of the
// profile's sound library.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "ntdlib/flipper/z2_params.h"
#include "ntdlib/jaudio/wave_system.h"
#include "xsflib/byte_ranges.h"
#include "xsflib/psf/psf.h"
#include "xsflib/rip/length.h"

#include "gcsf/player.h"
#include "rip/analysis.h"
#include "rip/drive_streams.h"
#include "rip/rip.h"
#include "rip/sound_libraries.h"

namespace gcsf::rip
{

struct LengthAnalyzer::Impl
{
    LoadedSet library;
    GameProfile profile;
};

namespace
{

// Whether the sound that `player` has loaded stops the emulated machine with an error before the sound makes a sound,
// once the sound has started. Plays the sound again from its start until the machine stops, the sound makes a sound,
// or the analysis's limit passes. The emulation runs the same way each time.
bool StopsBeforeSound(Player& player)
{
    if (!player.Start())
    {
        return false;
    }

    std::vector<int16_t> block(2 * kLengthRules.block_frames);
    for (uint64_t frames = 0; frames < kLengthRules.limit_ms * kLengthRules.sample_rate / 1000;
         frames += kLengthRules.block_frames)
    {
        const std::size_t rendered = player.Render(block.data(), kLengthRules.block_frames);
        for (std::size_t i = 0; i < rendered; i++)
        {
            if (xsflib::rip::Audible(std::span<const int16_t>(&block[2 * i], 2)))
            {
                return false;
            }
        }

        if (rendered != kLengthRules.block_frames)
        {
            return player.GetState() == Player::State::kError;
        }
    }

    return false;
}

// Measures sound `id` of `library` while `player` plays it, by the analysis of the profile's sound library, up to
// `limit`. `found` and `lookups_sound` are as in LengthAnalyzer::Play. Returns nullopt when the analysis fails.
std::optional<Timing> Measure(Player& player, const GameProfile& profile, const LoadedSet& library, uint32_t id,
                              std::set<jaudio::WaveUse>* found, bool lookups_sound, xsflib::rip::Limit limit)
{
    switch (profile.library)
    {
    case SoundLibrary::kMusyX:
        return MeasureMusyXSound(player, profile, library, id, limit);
    case SoundLibrary::kRed:
        return MeasureRedSound(player, profile, id, limit);
    case SoundLibrary::kNintendo64:
        return MeasureN64Sound(player, profile, id, limit);
    case SoundLibrary::kHal:
        return MeasureHalEffect(player);
    case SoundLibrary::kSyn:
        return MeasureSynSong(player, profile, limit);
    case SoundLibrary::kJAudio2:
    case SoundLibrary::kJAudio1:
    case SoundLibrary::kJac:
        break;
    }

    return MeasureJAudioSound(player, profile, id, found, lookups_sound, limit);
}

} // namespace

LengthAnalyzer::LengthAnalyzer(const std::vector<uint8_t>& library, const GameProfile& profile)
    : impl_(std::make_unique<Impl>())
{
    impl_->library = LibrarySet(library);
    impl_->profile = profile;
}

LengthAnalyzer::~LengthAnalyzer() = default;

std::optional<Timing> LengthAnalyzer::Analyze(uint32_t id, const FileChunk* file, const std::vector<uint32_t>* waves,
                                              std::vector<jaudio::WaveUse>* played, Stop* stop,
                                              const xsflib::psf::Variables* ports,
                                              const ntdlib::flipper::z2::PieceState* state,
                                              xsflib::rip::Limit limit) const
{
    std::set<jaudio::WaveUse> found;
    std::optional<Timing> timing = Play(id, file, waves, played ? &found : nullptr, false, stop, ports, state, limit);
    if (played)
    {
        played->assign(found.begin(), found.end());
    }

    return timing;
}

std::optional<Timing> LengthAnalyzer::AnalyzeStream(uint32_t id, const FileChunk& pack, xsflib::ByteRanges& reads,
                                                    Stop* stop) const
{
    return Play(id, &pack, nullptr, nullptr, false, stop, nullptr, nullptr, xsflib::rip::Limit::kDefault, &reads);
}

std::optional<Timing> LengthAnalyzer::AnalyzeDriveStream(uint32_t id, std::span<const FileChunk> files,
                                                         Stop* stop) const
{
    Player player;
    if (!player.Load(DriveStreamSet(impl_->library, id, files)))
    {
        return std::nullopt;
    }

    std::vector<std::string> paths;
    for (const FileChunk& file : files)
    {
        paths.push_back(file.path);
    }

    return MeasureDriveStream(player, paths, stop);
}

std::optional<std::vector<jaudio::WaveUse>> LengthAnalyzer::FindWaves(
    uint32_t id, const FileChunk* file, const xsflib::psf::Variables* ports,
    const ntdlib::flipper::z2::PieceState* state) const
{
    // A sound that stops before it makes a sound has no waves to find.
    std::set<jaudio::WaveUse> found;
    Stop stop;
    if (!Play(id, file, nullptr, &found, true, &stop, ports, state, xsflib::rip::Limit::kDefault) ||
        !stop.error.empty())
    {
        return std::nullopt;
    }

    return std::vector<jaudio::WaveUse>(found.begin(), found.end());
}

std::optional<std::vector<uint32_t>> LengthAnalyzer::FindWaveGroups(
    uint32_t id, const FileChunk* file, const std::vector<jaudio::WaveSystem>& systems, std::size_t* group_count,
    const xsflib::psf::Variables* ports, const ntdlib::flipper::z2::PieceState* state, bool* searched) const
{
    std::optional<std::vector<uint32_t>> groups = GameWaveGroups(impl_->profile, id);
    if (searched)
    {
        *searched = !groups;
    }

    if (!groups)
    {
        const std::optional<std::vector<jaudio::WaveUse>> waves = FindWaves(id, file, ports, state);
        if (!waves)
        {
            return std::nullopt;
        }

        groups = jaudio::WaveGroups(systems, *waves);
    }

    if (group_count)
    {
        *group_count = groups->size();
    }

    if (groups->size() > DriverBlock::kMaxWaves)
    {
        groups->resize(DriverBlock::kMaxWaves);
    }

    return groups;
}

std::optional<Timing> LengthAnalyzer::Play(uint32_t id, const FileChunk* file, const std::vector<uint32_t>* waves,
                                           std::set<jaudio::WaveUse>* found, bool lookups_sound, Stop* stop,
                                           const xsflib::psf::Variables* ports,
                                           const ntdlib::flipper::z2::PieceState* state, xsflib::rip::Limit limit,
                                           xsflib::ByteRanges* reads) const
{
    Player player;
    if (!player.Load(SoundSet(impl_->library, id, file, waves, ports, state)))
    {
        return std::nullopt;
    }

    // The reads of `file` on the disc that the player builds from the set.
    if (reads && file)
    {
        const std::size_t size = file->data.size();
        player.WatchDiscReads(
            [&player, reads, file, size](uint64_t offset, std::size_t bytes)
            {
                if (const std::optional<uint64_t> origin = player.DiscFileOffset(file->path))
                {
                    xsflib::AddFileRead(*reads, static_cast<uint32_t>(offset), static_cast<uint32_t>(bytes),
                                        static_cast<uint32_t>(*origin), static_cast<uint32_t>(size));
                }
            });
    }

    // The timing of a sound that stops before it makes a sound, with the error and whether it was the refusal.
    const auto silent = [stop](const std::string& error, bool refused)
    {
        if (stop)
        {
            *stop = Stop{error, refused};
        }

        return Timing{.length_ms = 0, .fade_ms = 0, .silent = true};
    };

    // An effect that MusyX refuses to start makes no sound. Any other failed start fails the analysis.
    if (!player.Start())
    {
        if (!LibraryRefused(player.DriverStatus(), impl_->profile))
        {
            return std::nullopt;
        }

        return silent(player.Error(), true);
    }

    const std::optional<Timing> timing =
        Measure(player, impl_->profile, impl_->library, id, found, lookups_sound, limit);
    if (timing || player.GetState() != Player::State::kError)
    {
        return timing;
    }

    // The machine stopped while the sound played.
    const std::string error = player.Error();
    if (!StopsBeforeSound(player))
    {
        return std::nullopt;
    }

    return silent(error, false);
}

} // namespace gcsf::rip
