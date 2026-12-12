// SPDX-License-Identifier: MIT

// The disc interface at physical 0x0C006000: the registers through which the SDK's DVD library drives the disc drive.
// The library writes a command into the three command registers, the destination and length of the data into the DMA
// registers, and starts the transfer through the control register. The drive answers with an interrupt. The emulated
// drive reads a Disc. It answers every command after a fixed delay and moves a read's data at that time.
//
// The drive also streams audio (DTK) to the audio interface: commands 0xE1 (start a stream, queue the next, stop at the
// end, cancel), 0xE2 (the stream's status, address, start and length) and 0xE4 (streaming on or off). The interface
// takes the stream's samples one at a time (NextStreamFrame) as its sample counter counts. docs/gcsf.md ("The emulated
// system") describes the commands.

#pragma once

#include <cstddef>
#include <cstdint>

#include "ntdlib/flipper/audio_interface.h"
#include "ntdlib/flipper/disc.h"
#include "ntdlib/wave/adpcm.h"

#include "gc/memory.h"

namespace gcsf::gc
{

using ntdlib::flipper::Disc;

// The interface's registers and the command in progress. A snapshot of the system copies them (see
// DiscInterface::Save).
class DiscInterfaceState
{
protected:
    // The value of done_ while no command is in progress.
    static constexpr uint64_t kNoCommand = UINT64_MAX;

    uint32_t status_ = 0;   // DISR: the interrupt flags and their masks
    uint32_t cover_ = 0;    // DICVR: the cover's state, and its interrupt flag and mask
    uint32_t command_[3]{}; // DICMDBUF0-2
    uint32_t dma_address_ = 0;
    uint32_t dma_length_ = 0;
    uint32_t control_ = 0; // DICR
    uint32_t immediate_ = 0;
    uint32_t error_ = 0;         // what the next RequestError reports
    uint64_t done_ = kNoCommand; // the CPU cycle at which the command in progress completes

    // The audio streaming: whether it's on (Boot and 0xE4), whether a stream plays, the stream's start and length in
    // bytes, the byte of its next frame, and the stream that starts at its end: the same stream again, another, or none
    // (a length of 0). decoder_ contains the decoder's state, frame_ the decoded frame and frame_sample_ the index of
    // the frame's next sample.
    bool stream_enabled_ = false;
    bool streaming_ = false;
    uint64_t stream_start_ = 0;
    uint32_t stream_length_ = 0;
    uint64_t stream_address_ = 0;
    uint64_t next_start_ = 0;
    uint32_t next_length_ = 0;
    ntdlib::wave::DtkState decoder_;
    ntdlib::wave::DtkFrameSamples frame_;
    std::size_t frame_sample_ = ntdlib::wave::kDtkFrameSamples;
};

class DiscInterface final : public ntdlib::flipper::AudioStreamSource, private DiscInterfaceState
{
public:
    using Snapshot = DiscInterfaceState;

    DiscInterface(Disc& disc, MainMemory& memory);

    // A 32-bit register at `offset` from 0x0C006000. `now` is the CPU's cycle count.
    uint32_t Read(uint32_t offset) const;
    void Write(uint32_t offset, uint32_t value, uint64_t now);

    // Whether an enabled interrupt is pending: the DI line to the processor interface.
    bool InterruptPending() const;

    // The CPU cycle of the command's completion, and the completion once it's due.
    uint64_t NextEvent() const
    {
        return done_;
    }

    void Advance(uint64_t now);

    // Sets the state that the boot leaves before the game starts: audio streaming on when byte 8 of the disc's header
    // is set. The SDK sends 0xE4 with that byte only after it resets the drive. The boot before the game sets it.
    void Boot();

    Snapshot Save() const
    {
        return *this;
    }

    void Restore(const Snapshot& snapshot)
    {
        DiscInterfaceState::operator=(snapshot);
    }

    // The stream's next stereo frame, or zeros while the drive streams nothing. The audio interface takes one each time
    // its sample counter counts.
    ntdlib::flipper::StereoFrame NextStreamFrame() override;

private:
    void Start(uint64_t now);
    void Complete();
    bool ReadIntoMemory(uint64_t offset, uint32_t length);

    // The audio commands. Each returns the error that the command ends with, or 0.
    uint32_t AudioStream();
    uint32_t AudioStatus();

    // Starts the stream of `length` bytes at byte `start`. The stream plays again at its end unless another is queued.
    void StartStream(uint64_t start, uint32_t length);

    // Decodes the stream's next frame into frame_, starting the queued stream at the stream's end. Returns false, and
    // stops the stream, where the stream ends with no stream queued or the disc can't be read.
    bool NextFrame();

    Disc& disc_;
    MainMemory& memory_;
};

} // namespace gcsf::gc
