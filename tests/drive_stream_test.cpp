// SPDX-License-Identifier: MIT

// Tests the disc drive's audio streaming (DiscInterface: commands 0xE1, 0xE2 and 0xE4) on a made-up disc, and the
// stream's path through the audio interface into the system's output (System::MixAudio) with the command sequence of
// the SDK's DVD and AI libraries. docs/gcsf.md ("The emulated system") describes the commands and the volume law.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ntdlib/disc/header.h"
#include "ntdlib/flipper/audio_interface.h"
#include "ntdlib/flipper/file_disc.h"
#include "ntdlib/wave/adpcm.h"
#include "xsflib/bytes.h"
#include "xsflib/testing/check.h"

#include "gc/di.h"
#include "gc/memory.h"
#include "gc/system.h"

namespace
{

using gcsf::MainMemory;
using gcsf::gc::DiscInterface;
using gcsf::gc::System;
using ntdlib::flipper::FileDisc;
using ntdlib::flipper::StereoFrame;
using ntdlib::wave::kDtkFrameBytes;
using ntdlib::wave::kDtkFrameSamples;
using xsflib::testing::Check;

// The disc interface's registers, from 0x0C006000: DISR, the command registers, DICR and DIIMMBUF.
constexpr uint32_t kDiStatus = 0x00;
constexpr uint32_t kDiCommand = 0x08;
constexpr uint32_t kDiControl = 0x1c;
constexpr uint32_t kDiImmediate = 0x20;

// DISR's interrupt flags: an error, and a transfer's end.
constexpr uint32_t kErrorInterrupt = 1u << 2;
constexpr uint32_t kTransferInterrupt = 1u << 4;

// The physical addresses of the hardware that the system test writes.
constexpr uint32_t kDiscInterface = 0x0c006000;
constexpr uint32_t kAiControl = 0x0c006c00;
constexpr uint32_t kAiVolume = 0x0c006c04;
constexpr uint32_t kAiInterruptTiming = 0x0c006c0c;
constexpr uint32_t kPiCauses = 0x0c003000;

// AICR's bits: PSTAT, AISFR (the stream at 48 kHz), AIINTMSK, AIINT, SCRESET and AIDFR (the DMA at 32 kHz). The PI's
// cause bit of the audio interface.
constexpr uint32_t kPlay = 1u << 0;
constexpr uint32_t kStream48k = 1u << 1;
constexpr uint32_t kAiInterruptMask = 1u << 2;
constexpr uint32_t kAiInterrupt = 1u << 3;
constexpr uint32_t kResetCounter = 1u << 5;
constexpr uint32_t kDma32k = 1u << 6;
constexpr uint32_t kCauseAi = 1u << 5;

// The drive's commands and errors. The SDK sends the stream's start in 4-byte units.
constexpr uint32_t kPlayStream = 0xe1000000;
constexpr uint32_t kCancelStream = 0xe1010000;
constexpr uint32_t kStreamPlaying = 0xe2000000;
constexpr uint32_t kStreamAddress = 0xe2010000;
constexpr uint32_t kStreamStart = 0xe2020000;
constexpr uint32_t kStreamLength = 0xe2030000;
constexpr uint32_t kStreamingOn = 0xe4010000;
constexpr uint32_t kStreamingOff = 0xe4000000;
constexpr uint32_t kRequestError = 0xe0000000;
constexpr uint32_t kAudioBufferNotSet = 0x052001;
constexpr uint32_t kInvalidAudioCommand = 0x052401;

// The SDK's buffer size in 0xE4.
constexpr uint32_t kBufferSize = 0x0a;

// The drive answers a command after 20,000 CPU cycles.
constexpr uint64_t kCommandCycles = 20'000;

// The byte of the disc's header that turns streaming on at boot.
constexpr std::size_t kStreamingHeaderByte = 8;

// A FileDisc puts its first file at the first 32 KiB boundary after its file system table.
constexpr uint32_t kFirstFile = 0x8000;

// The SDK starts a stream only on a 32 KiB boundary. A FileDisc puts each *.adp file on the next one.
constexpr uint32_t kStreamAlignment = 0x8000;

// The system test's entry point, a branch to itself.
constexpr uint32_t kEntry = 0x80003100;
constexpr uint32_t kBranchToSelf = 0x48000000;

// A made-up DTK stream of `frames` frames of pseudo-random bytes. Any bytes decode.
std::vector<uint8_t> MadeUpStream(std::size_t frames, uint32_t seed)
{
    std::vector<uint8_t> stream(frames * kDtkFrameBytes);
    uint32_t state = seed;
    for (uint8_t& byte : stream)
    {
        state = state * 1'103'515'245u + 12'345u;
        byte = static_cast<uint8_t>(state >> 24);
    }

    return stream;
}

// The frames that the audio interface takes from `stream` at AIVR's `volume` on both channels: DecodeDtk's frames,
// each sample as trunc(sample * volume / 256). A volume of 256 gives the samples unchanged.
std::vector<StereoFrame> Expected(const std::vector<uint8_t>& stream, int32_t volume)
{
    const std::vector<int16_t> samples = ntdlib::wave::DecodeDtk(stream);
    std::vector<StereoFrame> frames;
    for (std::size_t i = 0; i + 1 < samples.size(); i += 2)
    {
        frames.push_back(
            {static_cast<int16_t>(samples[i] * volume / 256), static_cast<int16_t>(samples[i + 1] * volume / 256)});
    }

    return frames;
}

// A disc with `streaming` in byte 8 of its header and `files` after its file system table. The first file is at
// kFirstFile.
FileDisc MadeUpDisc(uint8_t streaming, const ntdlib::flipper::PathFiles& files)
{
    std::vector<uint8_t> header(ntdlib::disc::kHeaderSize, 0);
    xsflib::StoreBe32(header.data() + ntdlib::disc::kGameCubeMagicOffset, ntdlib::disc::kGameCubeMagic);
    header[kStreamingHeaderByte] = streaming;

    return FileDisc(std::move(header), files, 1);
}

// The disc interface alone, with the time that the test moves on.
class Drive
{
public:
    Drive(FileDisc& disc, MainMemory& memory) : di_(disc, memory)
    {
        di_.Boot();
    }

    // Sends a command and lets it complete. Returns whether it ended without an error, and DIIMMBUF.
    std::pair<bool, uint32_t> Send(uint32_t command, uint32_t word1 = 0, uint32_t word2 = 0)
    {
        di_.Write(kDiStatus, kErrorInterrupt | kTransferInterrupt, now_);
        di_.Write(kDiCommand, command, now_);
        di_.Write(kDiCommand + 4, word1, now_);
        di_.Write(kDiCommand + 8, word2, now_);
        di_.Write(kDiControl, 1, now_);
        now_ += kCommandCycles;
        di_.Advance(now_);

        return {(di_.Read(kDiStatus) & kTransferInterrupt) != 0, di_.Read(kDiImmediate)};
    }

    // The error that the last failed command left.
    uint32_t Error()
    {
        return Send(kRequestError).second;
    }

    // The stream's next `count` frames.
    std::vector<StereoFrame> Take(std::size_t count)
    {
        std::vector<StereoFrame> frames(count);
        for (StereoFrame& frame : frames)
        {
            frame = di_.NextStreamFrame();
        }

        return frames;
    }

    DiscInterface& Interface()
    {
        return di_;
    }

private:
    DiscInterface di_;
    uint64_t now_ = 0;
};

// Whether every frame of `frames` is silent.
bool Silent(const std::vector<StereoFrame>& frames)
{
    for (const StereoFrame& frame : frames)
    {
        if (frame != StereoFrame{})
        {
            return false;
        }
    }

    return true;
}

// The frames of `expected` from `first` on, `count` of them.
std::vector<StereoFrame> Part(const std::vector<StereoFrame>& expected, std::size_t first, std::size_t count)
{
    return {expected.begin() + static_cast<std::ptrdiff_t>(first),
            expected.begin() + static_cast<std::ptrdiff_t>(first + count)};
}

void CheckStreamingSwitch()
{
    // Streaming starts off where the header's byte 8 is 0. A stream command then fails with "audio buffer not set",
    // and 0xE4 turns streaming on. A header with byte 8 set leaves it on.
    const std::vector<uint8_t> stream = MadeUpStream(4, 1);
    MainMemory memory;
    FileDisc off_disc = MadeUpDisc(0, {{"a.adp", stream}});
    Drive off(off_disc, memory);

    Check(!off.Send(kPlayStream, kFirstFile >> 2, static_cast<uint32_t>(stream.size())).first, "E1 with streaming off");
    Check(off.Error() == kAudioBufferNotSet, "audio buffer not set");
    Check(off.Send(kStreamingOn | kBufferSize).first, "E4 on");
    Check(off.Send(kPlayStream, kFirstFile >> 2, static_cast<uint32_t>(stream.size())).first, "E1 after E4 on");
    Check(off.Send(kStreamPlaying).second == 1, "E2 00 while the stream plays");
    Check(off.Send(kStreamingOff).first, "E4 off");
    Check(!off.Send(kPlayStream, kFirstFile >> 2, static_cast<uint32_t>(stream.size())).first, "E1 after E4 off");

    FileDisc on_disc = MadeUpDisc(1, {{"a.adp", stream}});
    Drive on(on_disc, memory);
    Check(on.Send(kPlayStream, kFirstFile >> 2, static_cast<uint32_t>(stream.size())).first, "E1 at boot");
}

void CheckStream()
{
    // A stream plays DecodeDtk's frames. E2 gives its state. At its end it plays again.
    constexpr std::size_t kFrames = 5;
    const std::vector<uint8_t> stream = MadeUpStream(kFrames, 2);
    const std::vector<StereoFrame> expected = Expected(stream, 256);
    const auto length = static_cast<uint32_t>(stream.size());
    MainMemory memory;
    FileDisc disc = MadeUpDisc(1, {{"a.adp", stream}});
    Drive drive(disc, memory);

    Check(drive.Send(kStreamPlaying).second == 0, "nothing plays before E1");
    Check(Silent(drive.Take(3)), "silence before E1");
    Check(drive.Send(kPlayStream, kFirstFile >> 2, length).first, "E1 starts the stream");
    Check(drive.Take(1) == Part(expected, 0, 1), "the stream's first frame");
    Check(drive.Send(kStreamAddress).second == (kFirstFile + kDtkFrameBytes) >> 2, "E2 01 after a frame");
    Check(drive.Send(kStreamStart).second == kFirstFile >> 2, "E2 02");
    Check(drive.Send(kStreamLength).second == length, "E2 03");
    Check(drive.Take(expected.size() - 1) == Part(expected, 1, expected.size() - 1), "the stream's frames");
    Check(drive.Take(kDtkFrameSamples) == Part(expected, 0, kDtkFrameSamples), "the stream again from its start");
    Check(drive.Send(kStreamPlaying).second == 1, "E2 00 while it repeats");

    // A snapshot keeps the stream's place and the decoder's state.
    const DiscInterface::Snapshot snapshot = drive.Interface().Save();
    const std::vector<StereoFrame> after = drive.Take(40);
    drive.Interface().Restore(snapshot);
    Check(drive.Take(40) == after, "the stream after a restore");
}

void CheckStopQueueCancel()
{
    const std::vector<uint8_t> first = MadeUpStream(3, 3);
    const std::vector<uint8_t> second = MadeUpStream(2, 4);
    const std::vector<StereoFrame> first_frames = Expected(first, 256);
    const std::vector<StereoFrame> second_frames = Expected(second, 256);
    MainMemory memory;
    FileDisc disc = MadeUpDisc(1, {{"a.adp", first}, {"b.adp", second}});
    Drive drive(disc, memory);
    const auto second_offset = static_cast<uint32_t>(disc.FileOffset("b.adp").value_or(0));
    std::vector<uint8_t> at_second(second.size());
    Check(second_offset == kFirstFile + kStreamAlignment, "the second file on the next 32 KiB boundary");
    Check(disc.Read(second_offset, at_second.data(), at_second.size()) && at_second == second, "the second file");

    // A stream that plays queues the next one for its end. The next one then plays, decoded from zeros.
    const auto first_length = static_cast<uint32_t>(first.size());
    const auto second_length = static_cast<uint32_t>(second.size());
    Check(drive.Send(kPlayStream, kFirstFile >> 2, first_length).first, "E1 the first stream");
    Check(drive.Take(10) == Part(first_frames, 0, 10), "the first stream's start");
    Check(drive.Send(kPlayStream, second_offset >> 2, second_length).first, "E1 queues");
    Check(drive.Take(first_frames.size() - 10) == Part(first_frames, 10, first_frames.size() - 10), "the first's rest");
    Check(drive.Take(second_frames.size()) == second_frames, "the queued stream");
    Check(drive.Send(kStreamStart).second == second_offset >> 2, "E2 02 of the queued stream");

    // E1 with a length of 0 stops the stream at its end.
    Check(drive.Take(10) == Part(second_frames, 0, 10), "the queued stream again");
    Check(drive.Send(kPlayStream, 0, 0).first, "E1 stops at the end");
    Check(drive.Take(second_frames.size() - 10) == Part(second_frames, 10, second_frames.size() - 10), "the last pass");
    Check(Silent(drive.Take(kDtkFrameSamples)), "silence after the end");
    Check(drive.Send(kStreamPlaying).second == 0, "E2 00 after the end");

    // E1 01 cancels the stream at once.
    Check(drive.Send(kPlayStream, kFirstFile >> 2, first_length).first, "E1 again");
    Check(drive.Take(5) == Part(first_frames, 0, 5), "the stream starts again");
    Check(drive.Send(kCancelStream).first, "E1 01");
    Check(Silent(drive.Take(5)), "silence after a cancel");
    Check(drive.Send(kStreamPlaying).second == 0, "E2 00 after a cancel");

    // An unknown subcommand fails.
    Check(!drive.Send(kPlayStream | 0x20000).first && drive.Error() == kInvalidAudioCommand, "E1 02");
    Check(!drive.Send(kStreamPlaying | 0x40000).first && drive.Error() == kInvalidAudioCommand, "E2 04");
}

// Plays `stream` through the system as the SDK starts a stream: E1, then the volume, the counter's reset and the
// interrupt's timing, PSTAT, and E1 with a length of 0 to stop at the end. Returns the output at 48 kHz, and checks
// the interrupt at AIIT.
std::vector<StereoFrame> PlayThroughSystem(const std::vector<uint8_t>& stream, uint32_t volume)
{
    FileDisc disc = MadeUpDisc(1, {{"a.adp", stream}});
    System system(disc);
    xsflib::StoreBe32(system.Memory().At(kEntry & 0x01ffffff, 4), kBranchToSelf);
    system.Start(kEntry);
    std::vector<int16_t> samples;
    system.SetStreamMixing(true);
    system.DspRegisters().on_audio = [&](std::span<const uint8_t, 32> block)
    {
        system.MixAudio(block, samples);
    };

    const auto send = [&](uint32_t command, uint32_t word1, uint32_t word2)
    {
        system.WriteIo(kDiscInterface + kDiStatus, 4, kErrorInterrupt | kTransferInterrupt);
        system.WriteIo(kDiscInterface + kDiCommand, 4, command);
        system.WriteIo(kDiscInterface + kDiCommand + 4, 4, word1);
        system.WriteIo(kDiscInterface + kDiCommand + 8, 4, word2);
        system.WriteIo(kDiscInterface + kDiControl, 4, 1);
        system.Run(2 * kCommandCycles);
    };

    // The stream plays a second (48,000 counts) before the interrupt.
    constexpr uint32_t kInterruptCount = 48'000;
    send(kPlayStream, kFirstFile >> 2, static_cast<uint32_t>(stream.size()));
    system.WriteIo(kAiVolume, 4, volume | (volume << 8));
    system.WriteIo(kAiControl, 4, kStream48k | kDma32k | kResetCounter);
    system.WriteIo(kAiInterruptTiming, 4, kInterruptCount);
    system.WriteIo(kAiControl, 4, kStream48k | kDma32k | kAiInterruptMask | kPlay);
    send(kPlayStream, 0, 0);

    // A second at 48 kHz is 10,116 * 48,000 CPU cycles. The interrupt comes at its end.
    constexpr uint64_t kSecond = uint64_t{10'116} * kInterruptCount;
    system.Run(kSecond - 3 * kCommandCycles);
    uint32_t value = 0;
    system.ReadIo(kAiControl, 4, value);
    Check(!(value & kAiInterrupt), "no AIINT before AIIT");
    system.Run(2 * kCommandCycles);
    system.ReadIo(kAiControl, 4, value);
    Check((value & kAiInterrupt) != 0, "AIINT at AIIT");
    system.ReadIo(kPiCauses, 4, value);
    Check((value & kCauseAi) != 0, "the AI's cause at the processor interface");
    system.WriteIo(kAiControl, 4, kStream48k | kDma32k | kAiInterruptMask | kPlay | kAiInterrupt);
    system.ReadIo(kPiCauses, 4, value);
    Check(!(value & kCauseAi), "writing AIINT clears it");

    std::vector<StereoFrame> frames;
    for (std::size_t i = 0; i + 1 < samples.size(); i += 2)
    {
        frames.push_back({samples[i], samples[i + 1]});
    }

    return frames;
}

// The first frame of `frames` that isn't silent, or frames.size().
std::size_t FirstSound(const std::vector<StereoFrame>& frames)
{
    std::size_t i = 0;
    while (i < frames.size() && frames[i] == StereoFrame{})
    {
        i++;
    }

    return i;
}

void CheckSystemOutput(uint32_t volume)
{
    // The output is the stream's frames at AIVR's volume, one for one at 48 kHz, with silence before and after. The
    // DMA plays silence: its block converts to 48 kHz as silence.
    const std::vector<uint8_t> stream = MadeUpStream(1'000, 5);
    const std::vector<StereoFrame> expected = Expected(stream, static_cast<int32_t>(volume));
    const std::vector<StereoFrame> output = PlayThroughSystem(stream, volume);
    const std::string name = "volume " + std::to_string(volume) + ": ";
    const std::size_t lead = FirstSound(expected);
    const std::size_t first = FirstSound(output);

    Check(lead < expected.size() && first >= lead && first - lead + expected.size() < output.size(),
          name + "the stream's place in the output");
    if (first < lead || first - lead + expected.size() >= output.size())
    {
        return;
    }

    const std::size_t start = first - lead;
    Check(Part(output, start, expected.size()) == expected, name + "the stream's frames, one for one");
    Check(Silent(Part(output, start + expected.size(), output.size() - start - expected.size())),
          name + "silence after the stream's end");
}

} // namespace

int main()
{
    CheckStreamingSwitch();
    CheckStream();
    CheckStopQueueCancel();
    CheckSystemOutput(0xff);
    CheckSystemOutput(70);

    return xsflib::testing::Summary("drive_stream");
}
