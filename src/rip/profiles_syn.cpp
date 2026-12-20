// SPDX-License-Identifier: MIT

// The driver profile of Pokémon Box: Ruby and Sapphire, which plays its music through the SDK's MIDI sequencer and
// synthesizer (see GameProfile in rip/rip.h). The comment of the profile says what the game's code does for sound.

#include "rip/profiles.h"
#include "rip/rip.h"

namespace gcsf::rip
{

// Pokémon Box: Ruby and Sapphire (USA, disc version 1). The game plays 13 songs, Standard MIDI Files with their
// wavetables, through the SDK's MIDI sequencer and synthesizer (SEQ and SYN, built Apr 17 2003) on AX. Its code is C++
// on JSystem. The game's main (0x8000ADF8) sets up JSystem's framework, the loader (a JKRTask) and the system object,
// then creates the sound system (0x80014724). The sound system sets up AX, the mixer, the synthesizer, the sequencer
// and the aux effects, and registers its AX callback. Its load, which the loader runs, mounts se_ram.arc (the MIDI
// files, the wavetables and the effects' table) and se_aram.arc (two songs' samples and the effects' samples). Once
// the sound system has loaded, main creates the sound manager (0x80015C24). The manager queues the load of each song's
// samples into ARAM: from se_aram.arc, or from a file at the disc's root. A scene plays a song through 0x800185CC with
// its number in the song table (0x8016B7F0). The play sets the song's aux effects, starts the sequence and moves the
// song's fader to the song's level (see ntdlib's syn::Game). The manager runs from the AX callback and removes a
// sequence once it has stopped. The game's callback for controllers 25 and 26 (0x80016EE0) loops a track. Controller
// 26 takes the track back at 0x80016FD0. The parameters follow driver/pokemon_box.c's Params from frame_retraces.
//
// The sound settings' flag at +0x44 (0x80018F5C) replaces the first region's LFO words of a song's wavetable when
// it's 1. Only the settings' constructor (0x80018FFC) writes it, with 0. The effects play from the table in se_ram.arc
// with their samples in ARAM. No sequence plays them, and the rip leaves them out. ntdlib's syn::Game names the sound
// files (AddSynFiles).
const GameProfile kPokemonBoxUsa = {
    .name = "Pokémon Box: Ruby and Sapphire",
    .game_id = "GPXE01",
    .dol_sha1 = "99275f11bc36f1e5c9034d317bb2fdceddd2a301",
    .main = 0x8000adf8,
    .driver = Driver::kPokemonBox,
    .library = SoundLibrary::kSyn,
    .params =
        {
            1,          // frame_retraces: the game's frame
            1,          // max_heaps: main's (0x80005954)
            0x340000,   // system_heap_size: main's
            0x20,       // aram_audio_size: main's
            0xffffffff, // aram_graph_size: main's, the rest of ARAM
            0x080706,   // aram_priorities: the framework's
            0x7c,       // thread_size: the framework's JKRThread
            0x20,       // system_size: the part of the system object up to its process manager
            0x18,       // process_size: main's
            0x58,       // video_size: JUTVideo::createManager's (0x800D2154)
            0x80127db4, // os_init: OSInit
            0x80134508, // dvd_init: DVDInit
            0x801378cc, // vi_init: VIInit
            0x80137d7c, // vi_wait_for_retrace: VIWaitForRetrace
            0x8012d324, // get_current_thread: OSGetCurrentThread
            0x800bd750, // create_root_heap: JKRExpHeap::createRoot
            0x800bd7d0, // create_exp_heap: JKRExpHeap::create
            0x800bcc74, // become_current_heap: JKRHeap::becomeCurrentHeap
            0x8022b0f0, // root_heap: the framework's root heap
            0x8022b0f4, // system_heap: the framework's system heap
            0x800c0704, // create_aram: JKRAram::create
            0x800bd4d0, // alloc: operator new
            0x800bfd88, // thread_ctor: JKRThread::JKRThread
            0x8022b0f8, // main_thread: the framework's main thread
            0x8000b18c, // create_loader: the loader
            0x8022b448, // video_manager: JUTVideo's manager
            0x8022a254, // render_mode: the framework's render mode (JFWSystem::init, 0x80089110)
            0x8022ae60, // system: the system object
            0x18,       // process_offset: its process manager
            0x80007b64, // process_ctor: the process manager's constructor
            0x10,       // process_calc: the frame process in the process manager's vtable
            0x14,       // process_loading: the process manager's loading mode
            0x80014724, // create_sound_system
            0x8022aef0, // sound_system
            0x0c,       // load_slot: the load in a loadable object's vtable (0x80008C5C)
            0x14,       // loaded_slot: the check of the load (0x80008CB4)
            0x80015c24, // create_manager: the sound manager
            0x8022af00, // manager
            0x24,       // samples_offset: the records of the songs' samples (0x80017038)
            0x08,       // samples_address: a record's ARAM address (0x80015BAC)
            0x10,       // slots_offset: the manager's slots (0x80016220)
            0x3e64,     // slot_playing: a slot's flag while its sequence plays (0x80016944, 0x80015DC4)
            0x800185cc, // play: the scenes' play of a song
        },
    .syn_loop = 0x80016fd0,
};

} // namespace gcsf::rip
