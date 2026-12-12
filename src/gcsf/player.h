// SPDX-License-Identifier: MIT

// GCSF player core. Loads a .gcsflib/.minigcsf set and produces its audio. It runs the game's code, including its sound
// code and OS, on an emulated GameCube, with the game's DSP program on the emulated DSP. Portable C++ with no platform
// audio or UI. The CLI renderer, the foobar2000 component and the XMPlay plugin use it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "xsflib/player/playback.h"
#include "xsflib/player/player.h"

#include "gcsf/format.h"

namespace ntdlib::flipper
{

class FileDisc;

} // namespace ntdlib::flipper

namespace gcsf
{
namespace gc
{

class System;

} // namespace gc

class Player : public xsflib::player::PlayerBase<Player, LoadedSet>
{
public:
    // A snapshot of the player between emulation steps, with the audio that the player has rendered but not returned
    // yet. Unchanged memory pages are shared with the snapshot taken before it. The snapshot points at this player's
    // emulation and can only be restored to this player before the next Start.
    struct SourceSnapshot;
    using Snapshot = xsflib::player::Snapshot<SourceSnapshot>;

    // The rate depends on the set (SampleRate).
    static constexpr int kSampleRate = 0;

    // A rip's length tags count from the first sound: the first sample that isn't 0.
    static constexpr xsflib::player::LengthOrigin kLengthOrigin = xsflib::player::LengthOrigin::kFirstSound;

    Player();
    ~Player();

    // Loading, Start, Render, the state, the error, the tags, LengthMs, FadeMs, Volume, Save and Restore come from
    // PlayerBase.

    // The rate that the player reports: kDriveStreamSampleRate for a set that plays the drive's audio stream, and
    // kPlayerSampleRate for any other.
    int SampleRate() const;

    // The status word of the game's driver, such as xsflib::player::kDriverPlaying, or kDriverFailed with the failed
    // step. After a failed Start, the word is the one that the driver last wrote. Before Start, it's kDriverPlaying.
    uint32_t DriverStatus() const;

    // The emulated GameCube while the player plays, for tools that follow the game, such as the ripper's length
    // analysis. Null before Start.
    gc::System* System()
    {
        return system_.get();
    }

    // A tool that watches the game's code from the start sets `prepare` before a start. Start calls it with the
    // emulated GameCube between the boot's set-up and the game's first instruction.
    void PrepareGame(std::function<void(gc::System&)> prepare)
    {
        prepare_game_ = std::move(prepare);
    }

    // A tool that follows the game's reads of the disc, such as the ripper's check of a stream's sectors, sets `watch`
    // before a start. The player then calls it with the byte offset and the size of each read of the disc.
    void WatchDiscReads(std::function<void(uint64_t offset, std::size_t size)> watch)
    {
        watch_reads_ = std::move(watch);
    }

    // The byte of the disc at which the set's file at `path` starts, or nothing before Start or for a path that no file
    // has.
    std::optional<uint64_t> DiscFileOffset(const std::string& path) const;

private:
    friend class xsflib::player::PlayerBase<Player, LoadedSet>;

    // The error for a set without a process descriptor, and the starts of the messages for a start and a step that
    // threw.
    static constexpr const char* kNotPlayable = "no process descriptor";
    static constexpr const char* kStartFailure = "emulation failed: ";
    static constexpr const char* kStepFailure = "emulation failed: ";

    static std::optional<std::string> LoadFile(const std::string& path, const FileReader& reader, Set& set)
    {
        return LoadSet(path, reader, set);
    }

    void Unload();

    bool Playable() const
    {
        return set_.descriptor.has_value();
    }

    // Boots the emulated GameCube and runs it until the sound starts (the silence before is skipped).
    bool StartSource();
    bool RunStep();

    bool Finished() const
    {
        return DriverStatus() == xsflib::player::kDriverFinished;
    }

    std::vector<int16_t>& Output()
    {
        return output_;
    }

    uint64_t EmulatedCycles() const;
    std::shared_ptr<const SourceSnapshot> SaveSource(const SourceSnapshot* previous) const;
    bool CanRestore(const SourceSnapshot* source) const;
    void RestoreSource(const SourceSnapshot& source);

    class WatchedDisc;

    std::unique_ptr<ntdlib::flipper::FileDisc> disc_; // declared before the system that reads it
    std::unique_ptr<WatchedDisc> watched_disc_;       // the disc that the system reads, through watch_reads_
    std::unique_ptr<gc::System> system_;
    std::function<void(gc::System&)> prepare_game_;
    std::function<void(uint64_t, std::size_t)> watch_reads_;
    std::vector<int16_t> output_; // the samples that the emulation has produced, two per frame
};

} // namespace gcsf
