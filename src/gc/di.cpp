// SPDX-License-Identifier: MIT

#include "gc/di.h"

#include <algorithm>
#include <array>
#include <cstdint>

#include "gc/memory.h"

namespace gcsf::gc
{
namespace
{

// DISR's bits. Writing 1 to an interrupt flag clears it. The masks take the value written.
constexpr uint32_t kBreak = 1u << 0;
constexpr uint32_t kErrorMask = 1u << 1;
constexpr uint32_t kErrorInterrupt = 1u << 2;
constexpr uint32_t kTransferMask = 1u << 3;
constexpr uint32_t kTransferInterrupt = 1u << 4;
constexpr uint32_t kBreakMask = 1u << 5;
constexpr uint32_t kBreakInterrupt = 1u << 6;
constexpr uint32_t kStatusMasks = kErrorMask | kTransferMask | kBreakMask;
constexpr uint32_t kStatusFlags = kErrorInterrupt | kTransferInterrupt | kBreakInterrupt;

// DICVR's bits. Bit 0 is the cover's state, 0 when it's closed. The emulated cover stays closed.
constexpr uint32_t kCoverMask = 1u << 1;
constexpr uint32_t kCoverInterrupt = 1u << 2;

// DICR's start bit. It reads 1 until the command completes.
constexpr uint32_t kStart = 1u << 0;

// The registers' offsets from 0x0C006000.
constexpr uint32_t kStatusRegister = 0x00;
constexpr uint32_t kCoverRegister = 0x04;
constexpr uint32_t kCommandRegisters = 0x08;
constexpr uint32_t kDmaAddressRegister = 0x14;
constexpr uint32_t kDmaLengthRegister = 0x18;
constexpr uint32_t kControlRegister = 0x1c;
constexpr uint32_t kImmediateRegister = 0x20;

// The drive's commands, by the top byte of the first command register.
constexpr uint32_t kInquiry = 0x12;
constexpr uint32_t kRead = 0xa8;
constexpr uint32_t kSeek = 0xab;
constexpr uint32_t kRequestError = 0xe0;
constexpr uint32_t kAudioStream = 0xe1;
constexpr uint32_t kAudioStatus = 0xe2;
constexpr uint32_t kStopMotor = 0xe3;
constexpr uint32_t kAudioBufferConfig = 0xe4;

// A read whose first command word ends in 0x40 reads the disc's ID: the first 32 bytes of the disc.
constexpr uint32_t kReadDiscId = 0x40;
constexpr uint32_t kDiscIdSize = 0x20;

// The errors that RequestError reports: an unknown command, a read past the disc's end, an audio command while
// streaming is off, and an audio command with an unknown subcommand.
constexpr uint32_t kInvalidCommand = 0x052000;
constexpr uint32_t kBlockOutOfRange = 0x052100;
constexpr uint32_t kAudioBufferNotSet = 0x052001;
constexpr uint32_t kInvalidAudioCommand = 0x052401;

// The audio commands' subcommands, in bits 16-23 of the first command word. 0xE1: play (start a stream, queue the next,
// or stop at the end where the length is 0) and cancel. 0xE2: whether a stream plays, the address of its next frame,
// its start and its length.
constexpr uint32_t kStreamPlay = 0;
constexpr uint32_t kStreamCancel = 1;
constexpr uint32_t kStatusPlaying = 0;
constexpr uint32_t kStatusAddress = 1;
constexpr uint32_t kStatusStart = 2;
constexpr uint32_t kStatusLength = 3;

// 0xE4's bit 16 turns streaming on.
constexpr uint32_t kStreamEnable = 1u << 16;

// The byte of the disc's header that turns streaming on.
constexpr uint64_t kStreamingHeaderByte = 8;

// The drive answers every command this many CPU cycles after it starts.
constexpr uint64_t kCommandCycles = 20'000;

// What an Inquiry returns: the drive's revision, device code and release date, then padding.
constexpr std::array<uint8_t, 0x20> kDriveInfo = {0x00, 0x02, 0x00, 0x00, 0x20, 0x02, 0x04, 0x02};

} // namespace

DiscInterface::DiscInterface(Disc& disc, MainMemory& memory) : disc_(disc), memory_(memory)
{
}

uint32_t DiscInterface::Read(uint32_t offset) const
{
    switch (offset)
    {
    case kStatusRegister:
        return status_;
    case kCoverRegister:
        return cover_;
    case kCommandRegisters:
    case kCommandRegisters + 4:
    case kCommandRegisters + 8:
        return command_[(offset - kCommandRegisters) / 4];
    case kDmaAddressRegister:
        return dma_address_;
    case kDmaLengthRegister:
        return dma_length_;
    case kControlRegister:
        return control_;
    case kImmediateRegister:
        return immediate_;
    default:
        return 0;
    }
}

void DiscInterface::Write(uint32_t offset, uint32_t value, uint64_t now)
{
    switch (offset)
    {
    case kStatusRegister:
        status_ = (status_ & kStatusFlags & ~value) | (value & kStatusMasks);

        // A break stops the command in progress. The command then ends with the break's interrupt.
        if ((value & kBreak) && done_ != kNoCommand)
        {
            done_ = kNoCommand;
            control_ &= ~kStart;
            status_ |= kBreakInterrupt;
        }
        break;

    case kCoverRegister:
        cover_ = (cover_ & kCoverInterrupt & ~value) | (value & kCoverMask);
        break;

    case kCommandRegisters:
    case kCommandRegisters + 4:
    case kCommandRegisters + 8:
        command_[(offset - kCommandRegisters) / 4] = value;
        break;

    case kDmaAddressRegister:
        dma_address_ = value & 0x03ffffe0;
        break;

    case kDmaLengthRegister:
        dma_length_ = value & ~0x1fu;
        break;

    case kControlRegister:
        if ((value & kStart) && done_ == kNoCommand)
        {
            control_ = value & 7;
            Start(now);
        }
        break;

    case kImmediateRegister:
        immediate_ = value;
        break;

    default:
        break;
    }
}

bool DiscInterface::InterruptPending() const
{
    return ((status_ & kErrorInterrupt) && (status_ & kErrorMask)) ||
           ((status_ & kTransferInterrupt) && (status_ & kTransferMask)) ||
           ((status_ & kBreakInterrupt) && (status_ & kBreakMask)) ||
           ((cover_ & kCoverInterrupt) && (cover_ & kCoverMask));
}

void DiscInterface::Advance(uint64_t now)
{
    if (now >= done_)
    {
        Complete();
    }
}

void DiscInterface::Boot()
{
    uint8_t streaming = 0;
    stream_enabled_ = disc_.Read(kStreamingHeaderByte, &streaming, 1) && streaming != 0;
}

void DiscInterface::Start(uint64_t now)
{
    done_ = now + kCommandCycles;
}

void DiscInterface::Complete()
{
    // The command's work happens as it completes: a read's data arrives, and an immediate result is set.
    bool ok = true;
    switch (command_[0] >> 24)
    {
    case kRead:
        if ((command_[0] & 0xff) == kReadDiscId)
        {
            ok = ReadIntoMemory(0, kDiscIdSize);
        }
        else
        {
            ok = ReadIntoMemory(uint64_t{command_[1]} << 2, dma_length_);
        }

        if (!ok)
        {
            error_ = kBlockOutOfRange;
        }
        break;

    case kInquiry:
        if (uint8_t* to = memory_.At(dma_address_, kDriveInfo.size()))
        {
            std::copy(kDriveInfo.begin(), kDriveInfo.end(), to);
        }

        dma_address_ += static_cast<uint32_t>(kDriveInfo.size());
        dma_length_ = 0;
        break;

    case kRequestError:
        immediate_ = error_;
        error_ = 0;
        break;

    case kAudioStream:
        error_ = AudioStream();
        ok = error_ == 0;
        break;

    case kAudioStatus:
        error_ = AudioStatus();
        ok = error_ == 0;
        break;

    case kAudioBufferConfig:
        stream_enabled_ = (command_[0] & kStreamEnable) != 0;
        break;

    case kSeek:
    case kStopMotor:
        break;

    default:
        error_ = kInvalidCommand;
        ok = false;
        break;
    }

    status_ |= ok ? kTransferInterrupt : kErrorInterrupt;
    control_ &= ~kStart;
    done_ = kNoCommand;
}

uint32_t DiscInterface::AudioStream()
{
    const uint32_t subcommand = (command_[0] >> 16) & 0xff;
    if (subcommand == kStreamCancel)
    {
        streaming_ = false;
        return 0;
    }

    if (subcommand != kStreamPlay)
    {
        return kInvalidAudioCommand;
    }

    if (!stream_enabled_)
    {
        return kAudioBufferNotSet;
    }

    // The SDK sends the start in 4-byte units and the length in bytes. A stream that plays queues the new one for its
    // end. A length of 0 queues none: the stream stops at its end.
    const uint64_t start = uint64_t{command_[1]} << 2;
    const uint32_t length = command_[2];
    if (streaming_)
    {
        next_start_ = start;
        next_length_ = length;
    }
    else if (length != 0)
    {
        StartStream(start, length);
    }

    return 0;
}

uint32_t DiscInterface::AudioStatus()
{
    switch ((command_[0] >> 16) & 0xff)
    {
    case kStatusPlaying:
        immediate_ = streaming_ ? 1 : 0;
        return 0;
    case kStatusAddress:
        immediate_ = static_cast<uint32_t>(stream_address_ >> 2);
        return 0;
    case kStatusStart:
        immediate_ = static_cast<uint32_t>(stream_start_ >> 2);
        return 0;
    case kStatusLength:
        immediate_ = stream_length_;
        return 0;
    default:
        return kInvalidAudioCommand;
    }
}

void DiscInterface::StartStream(uint64_t start, uint32_t length)
{
    streaming_ = true;
    stream_start_ = start;
    stream_length_ = length;
    stream_address_ = start;
    next_start_ = start;
    next_length_ = length;
    decoder_ = {};
    frame_sample_ = ntdlib::wave::kDtkFrameSamples;
}

bool DiscInterface::NextFrame()
{
    if (stream_address_ + ntdlib::wave::kDtkFrameBytes > stream_start_ + stream_length_)
    {
        if (next_length_ == 0)
        {
            streaming_ = false;
            return false;
        }

        StartStream(next_start_, next_length_);
    }

    std::array<uint8_t, ntdlib::wave::kDtkFrameBytes> bytes{};
    if (!disc_.Read(stream_address_, bytes.data(), bytes.size()))
    {
        streaming_ = false;
        return false;
    }

    frame_ = ntdlib::wave::DecodeDtkFrame(bytes, decoder_);
    stream_address_ += ntdlib::wave::kDtkFrameBytes;
    frame_sample_ = 0;

    return true;
}

ntdlib::flipper::StereoFrame DiscInterface::NextStreamFrame()
{
    if (!streaming_ || (frame_sample_ == ntdlib::wave::kDtkFrameSamples && !NextFrame()))
    {
        return {};
    }

    const ntdlib::flipper::StereoFrame frame{frame_.left[frame_sample_], frame_.right[frame_sample_]};
    ++frame_sample_;

    return frame;
}

bool DiscInterface::ReadIntoMemory(uint64_t offset, uint32_t length)
{
    // The data goes to main memory at the DMA address. The registers end with the end address and a length of 0.
    uint8_t* to = memory_.At(dma_address_, length);
    if (to == nullptr || !disc_.Read(offset, to, length))
    {
        return false;
    }

    dma_address_ += length;
    dma_length_ = 0;

    return true;
}

} // namespace gcsf::gc
