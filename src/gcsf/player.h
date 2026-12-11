// SPDX-License-Identifier: MIT

// GCSF player core. Loads a .gcsflib/.minigcsf set and produces its audio. It runs the game's code, including its sound
// code and OS, on an emulated GameCube, with the game's DSP program on the emulated DSP. Portable C++ with no platform
// audio or UI. The CLI renderer, the foobar2000 component and the XMPlay plugin use it.

#pragma once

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

    // The rate players report, the audio interface's DMA rate rounded down: 32,028 Hz.
    static constexpr int kSampleRate = kPlayerSampleRate;

    // A rip's length tags count from the first sound: the first sample that isn't 0.
    static constexpr xsflib::player::LengthOrigin kLengthOrigin = xsflib::player::LengthOrigin::kFirstSound;

    Player();
    ~Player();

    // Loading, Start, Render, the state, the error, the tags, LengthMs, FadeMs, Volume, Save and Restore come from
    // PlayerBase.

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

    std::unique_ptr<ntdlib::flipper::FileDisc> disc_; // declared before the system that reads it
    std::unique_ptr<gc::System> system_;
    std::function<void(gc::System&)> prepare_game_;
    std::vector<int16_t> output_; // the samples that the emulation has produced, two per frame
};

} // namespace gcsf
