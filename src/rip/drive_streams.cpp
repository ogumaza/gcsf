// SPDX-License-Identifier: MIT

// The drive's audio streams that a level's script plays (see drive_streams.h).

#include "rip/drive_streams.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/disc/game.h"
#include "ntdlib/first_sample.h"
#include "ntdlib/musyx/geist_levels.h"
#include "xsflib/binary.h"
#include "xsflib/rip/length.h"

#include "gcsf/format.h"
#include "rip/analysis.h"

namespace gcsf::rip
{
namespace
{

namespace musyx = ntdlib::musyx;
using Kind = musyx::StreamCall::Kind;

// The driver's file of a program (play_drive_stream in driver/musyx.c): the number of steps and the start's case, then
// the steps of four words, then the tracks' paths, each ended by a zero. Every value is big-endian.
constexpr uint32_t kHeaderSize = 8, kStepSize = 16;

// A step's message for a timer.
constexpr uint32_t kTimerStep = 0;

// A step of a program, before the file gives the paths their offsets: its case, its call, and for a removal the
// number of the step that added the track.
struct Step
{
    uint32_t event = 0;
    const musyx::StreamCall* call = nullptr;
    uint32_t added = 0;
};

// The calls of the script, by the cases that contain them, each in the order of the code.
using Cases = std::map<uint32_t, std::vector<const musyx::StreamCall*>>;

// Whether `call` is a call of the drive's audio streams.
bool CallsTracks(const musyx::StreamCall& call)
{
    return musyx::GeistSoundMessage(call.kind).has_value();
}

// Whether the case of `event` calls the tracks, itself or through the cases of its timers. `seen` keeps the cases
// already asked. Those count as calling none.
bool CaseCallsTracks(const Cases& cases, uint32_t event, std::set<uint32_t>& seen)
{
    const auto found = cases.find(event);
    if (found == cases.end() || !seen.insert(event).second)
    {
        return false;
    }

    for (const musyx::StreamCall* call : found->second)
    {
        if (CallsTracks(*call) ||
            (call->kind == Kind::kCreateTimer && call->event && CaseCallsTracks(cases, *call->event, seen)))
        {
            return true;
        }
    }

    return false;
}

// The calls of a case that a program runs: its calls of the tracks, and its timers whose cases call the tracks.
std::vector<const musyx::StreamCall*> ProgramCalls(const Cases& cases,
                                                   const std::vector<const musyx::StreamCall*>& calls)
{
    std::vector<const musyx::StreamCall*> kept;
    for (const musyx::StreamCall* call : calls)
    {
        std::set<uint32_t> seen;
        if (CallsTracks(*call) ||
            (call->kind == Kind::kCreateTimer && call->event && CaseCallsTracks(cases, *call->event, seen)))
        {
            kept.push_back(call);
        }
    }

    return kept;
}

// The event that `call` sends, if a case of the script answers it: a track's end or a timer.
std::optional<uint32_t> EventOf(const Cases& cases, const musyx::StreamCall& call)
{
    const bool sends = call.kind == Kind::kAddAudioStream || call.kind == Kind::kCreateTimer;
    if (!sends || !call.event || *call.event == 0 || !cases.contains(*call.event))
    {
        return std::nullopt;
    }

    return call.event;
}

// The program that starts with `start`, the calls of the start's case `start_event`: those calls, then the cases of
// the events that they and the later cases send, in turn. A removal names the step that added its track. A removal of
// a track that the program doesn't add is left out.
DriveStreamProgram BuildProgram(const Cases& cases, uint32_t start_event,
                                const std::vector<const musyx::StreamCall*>& start)
{
    std::vector<Step> steps;
    std::vector<std::pair<uint32_t, std::vector<const musyx::StreamCall*>>> queue = {{start_event, start}};
    for (std::size_t c = 0; c < queue.size(); c++)
    {
        const uint32_t event = queue[c].first;
        const std::vector<const musyx::StreamCall*> calls = queue[c].second;
        for (const musyx::StreamCall* call : calls)
        {
            Step step{.event = event, .call = call};
            if (call->kind == Kind::kRemoveAudioStream)
            {
                const auto added = std::find_if(
                    steps.begin(), steps.end(), [call](const Step& s)
                    { return s.call->kind == Kind::kAddAudioStream && s.call->path && s.call->path == call->path; });
                if (added == steps.end())
                {
                    continue;
                }

                step.added = static_cast<uint32_t>(added - steps.begin());
            }

            steps.push_back(step);
            if (const std::optional<uint32_t> next = EventOf(cases, *call))
            {
                queue.emplace_back(*next, ProgramCalls(cases, cases.at(*next)));
            }
        }
    }

    DriveStreamProgram program;
    std::vector<uint8_t>& file = program.file;
    file.resize(kHeaderSize + steps.size() * kStepSize);
    xsflib::StoreBe32(&file[0], static_cast<uint32_t>(steps.size()));
    xsflib::StoreBe32(&file[4], start_event);
    for (std::size_t i = 0; i < steps.size(); i++)
    {
        const Step& step = steps[i];
        const musyx::StreamCall& call = *step.call;
        uint32_t message = kTimerStep, argument = 0;
        if (call.kind == Kind::kCreateTimer)
        {
            argument = call.milliseconds.value_or(0);
        }
        else
        {
            message = *musyx::GeistSoundMessage(call.kind);
        }

        if (call.kind == Kind::kAddAudioStream)
        {
            const std::string path = call.path.value_or("");
            argument = static_cast<uint32_t>(file.size());
            file.insert(file.end(), path.begin(), path.end());
            file.push_back(0);
            program.tracks.push_back(path);
        }
        else if (call.kind == Kind::kRemoveAudioStream)
        {
            argument = step.added;
        }

        uint8_t* at = &file[kHeaderSize + i * kStepSize];
        xsflib::StoreBe32(at, step.event);
        xsflib::StoreBe32(at + 4, message);
        xsflib::StoreBe32(at + 8, argument);
        xsflib::StoreBe32(at + 12, call.event.value_or(0));
    }

    file.resize((file.size() + 3) & ~std::size_t{3});
    program.label = program.tracks.empty() ? std::string() : musyx::GeistTrackName(program.tracks.front());

    return program;
}

} // namespace

std::vector<DriveStreamProgram> DriveStreamPrograms(std::span<const musyx::StreamCall> calls)
{
    Cases cases;
    for (const musyx::StreamCall& call : calls)
    {
        if (call.message)
        {
            cases[*call.message].push_back(&call);
        }
    }

    // The cases that an event of the script reaches.
    std::set<uint32_t> reached;
    for (const musyx::StreamCall& call : calls)
    {
        if (const std::optional<uint32_t> event = EventOf(cases, call))
        {
            reached.insert(*event);
        }
    }

    std::vector<DriveStreamProgram> programs;
    std::set<uint32_t> started;
    for (const musyx::StreamCall& call : calls)
    {
        if (call.kind != Kind::kAddAudioStream || !call.message || reached.contains(*call.message) ||
            !started.insert(*call.message).second)
        {
            continue;
        }

        const uint32_t start_event = *call.message;
        const std::vector<const musyx::StreamCall*> start = ProgramCalls(cases, cases.at(start_event));
        programs.push_back(BuildProgram(cases, start_event, start));

        // A case of the program that removes a track of the start gives the loop that remains.
        for (const auto& [event, case_calls] : cases)
        {
            if (event == start_event || !reached.contains(event))
            {
                continue;
            }

            for (const musyx::StreamCall* removal : case_calls)
            {
                const auto removed =
                    std::find_if(start.begin(), start.end(), [removal](const musyx::StreamCall* c)
                                 { return c->kind == Kind::kAddAudioStream && c->path && c->path == removal->path; });
                if (removal->kind != Kind::kRemoveAudioStream || removed == start.end())
                {
                    continue;
                }

                std::vector<const musyx::StreamCall*> rest;
                for (const musyx::StreamCall* c : start)
                {
                    if (c == *removed)
                    {
                        continue;
                    }

                    if (c->kind == Kind::kPlayStreamingAudio)
                    {
                        for (const musyx::StreamCall* other : case_calls)
                        {
                            if (other != removal && CallsTracks(*other))
                            {
                                rest.push_back(other);
                            }
                        }
                    }

                    rest.push_back(c);
                }

                DriveStreamProgram loop = BuildProgram(cases, start_event, rest);
                if (!loop.tracks.empty() && loop.label != programs.back().label)
                {
                    programs.push_back(std::move(loop));
                }
            }
        }
    }

    return programs;
}

std::vector<DriveStream> GatherDriveStreams(const disc::GameFiles& game, const GameProfile& profile,
                                            std::vector<std::string>& warnings)
{
    std::vector<DriveStream> streams;
    for (const std::string& script : musyx::GeistLevelScripts(game, profile.musyx_levels))
    {
        const std::vector<musyx::StreamCall> calls = musyx::ReadStreamCalls(disc::ReadGameFile(game, script), script);
        for (DriveStreamProgram& program : DriveStreamPrograms(calls))
        {
            DriveStream stream;
            for (const std::string& track : program.tracks)
            {
                const std::optional<std::string> file = musyx::GeistTrackFile(game, track);
                if (!file)
                {
                    warnings.push_back("the disc doesn't have the file of the track " + track + " that " + script +
                                       " plays. The sound " + program.label + " is left out.");
                    stream.files.clear();
                    break;
                }

                if (std::find(stream.files.begin(), stream.files.end(), *file) == stream.files.end())
                {
                    stream.files.push_back(*file);
                }
            }

            if (!stream.files.empty())
            {
                stream.program = std::move(program);
                streams.push_back(std::move(stream));
            }
        }
    }

    return streams;
}

std::optional<Timing> MeasureDriveStream(Player& player, std::span<const std::string> files, Stop* stop)
{
    // The frame of the output at which each file starts, and the last offset that the drive read.
    std::vector<std::vector<uint64_t>> starts(files.size());
    uint64_t frame = 0;
    std::optional<uint64_t> last_read;
    player.WatchDiscReads(
        [&](uint64_t offset, std::size_t)
        {
            for (std::size_t f = 0; f < files.size(); f++)
            {
                if (player.DiscFileOffset(files[f]) == offset && last_read != offset)
                {
                    starts[f].push_back(frame);
                }
            }

            last_read = offset;
        });

    const auto failed = [&player, stop]() -> std::optional<Timing>
    {
        if (stop)
        {
            *stop = Stop{player.Error(), false};
        }

        return std::nullopt;
    };

    if (!player.Start())
    {
        return failed();
    }

    const auto rate = static_cast<uint64_t>(player.SampleRate());
    const uint64_t limit = static_cast<uint64_t>(kLengthRules.limit_ms) * rate / 1000;
    std::optional<uint64_t> first_sample;
    std::vector<int16_t> block(2 * kLengthRules.block_frames);
    while (frame < limit)
    {
        const std::size_t rendered = player.Render(block.data(), kLengthRules.block_frames);
        if (!first_sample)
        {
            // FirstSampleMs at 1 ms a frame gives the frame of the first sample in the block.
            if (const std::optional<double> at = ntdlib::FirstSampleMs(std::span(block.data(), 2 * rendered), 1.0))
            {
                first_sample = frame + static_cast<uint64_t>(*at);
            }
        }

        if (rendered != kLengthRules.block_frames)
        {
            return failed();
        }

        frame += rendered;
        for (const std::vector<uint64_t>& file_starts : starts)
        {
            if (file_starts.size() < 2)
            {
                continue;
            }

            const double frame_ms = 1000.0 / static_cast<double>(rate);
            const uint64_t pass = file_starts[1] - file_starts[0];
            Timing timing = xsflib::rip::PassesAt(file_starts[0] + xsflib::rip::kLengthLoops * pass, pass, frame_ms,
                                                  static_cast<double>(kLengthRules.loop_fade_ms));
            if (first_sample)
            {
                timing.first_sample_ms = static_cast<long long>(static_cast<double>(*first_sample) * frame_ms + 0.5);
            }

            return timing;
        }
    }

    return std::nullopt;
}

} // namespace gcsf::rip
