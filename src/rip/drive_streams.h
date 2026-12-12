// SPDX-License-Identifier: MIT

// The drive's audio streams (DTK) that a level's script plays. driver/musyx_studios.c plays them
// (GameProfile::musyx_drive_streams). Geist's menu plays its music this way: the menu's script queues an intro and a
// loop, and the disc drive streams the tracks' ADP files to the audio interface (ntdlib's musyx/geist_levels.h). A rip
// sends the game's sound system the script's messages, in the order of the script's cases, through a program that the
// driver runs. A .minigcsf of such a sound contains the program's ADP files as FILE chunks, and its process descriptor
// sets kFlagDriveStream. The library contains no ADP file.

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ntdlib/musyx/geist_levels.h"

#include "gcsf/player.h"
#include "rip/rip.h"

namespace gcsf::rip
{

// A program of the drive's audio streams: its label, the driver's file of it (see play_drive_stream in
// driver/musyx.c), and the paths in the script of the tracks that it adds, in the order of its steps.
struct DriveStreamProgram
{
    std::string label;
    std::vector<uint8_t> file;
    std::vector<std::string> tracks;
};

// The programs of the calls of one level's script (ntdlib's ReadStreamCalls).
//
// A program starts at a case of the script that adds a track (VNSAddAudioStream) and that no event of the script's
// calls reaches. It runs the case's calls of the tracks, then the cases of the events that its tracks send at their
// ends and that its timers send, in turn. A timer counts only if its event's case calls the tracks. Each case runs once
// for each event. The program's label is the file name of its first track, without the extension.
//
// A case that removes a track that the start adds gives a second program: the loop that remains. It is the start
// without that track, with the case's other calls of the tracks before the first VNSPlayStreamingAudio. libdtk keeps
// the track that plays (DTKRemoveTrack refuses it). The game's calls therefore never make the loop's track the first.
// The second program is the loop as the game repeats it: the menu's loop alone, repeated without its intro.
std::vector<DriveStreamProgram> DriveStreamPrograms(std::span<const ntdlib::musyx::StreamCall> calls);

// A sound of the drive's audio streams as the rip lists it: its program, and the paths on the disc of the ADP files
// that its tracks open (ntdlib's GeistTrackFile).
struct DriveStream
{
    DriveStreamProgram program;
    std::vector<std::string> files;
};

// The drive's audio streams of the game's levels: the programs of each level's script, in the order of the levels
// (ntdlib's GeistLevelScripts), then of the script's cases. A program whose track has no file on the disc adds a
// warning, and the list leaves it out. Throws xsflib::FormatError if a script is damaged.
std::vector<DriveStream> GatherDriveStreams(const disc::GameFiles& game, const GameProfile& profile,
                                            std::vector<std::string>& warnings);

// The timing of a sound of the drive's audio streams that `player` has loaded, with `files` the paths on the disc of
// the sound's ADP files. The function starts the player. The player renders at its rate (kDriveStreamSampleRate). A
// track starts where the drive reads the first bytes of its file. The loop is the first file that starts twice: it
// starts at the file's first start, and a pass is the time between its first two starts. The timing then has two passes
// and a 7 s fade, and the first sample that isn't 0. Returns nullopt if the player stops with an error, or if no file
// starts twice within the analysis's limit (kLengthRules.limit_ms). `stop`, if given, gets the player's error.
std::optional<Timing> MeasureDriveStream(Player& player, std::span<const std::string> files, Stop* stop = nullptr);

} // namespace gcsf::rip
