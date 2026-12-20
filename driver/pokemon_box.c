// SPDX-License-Identifier: MIT

/*
 * GCSF guest driver for Pokémon Box: Ruby and Sapphire. The game plays Standard MIDI Files through the SDK's MIDI
 * sequencer (SEQ) and synthesizer (SYN) on AX. The game's sound manager loads each song's samples into ARAM, starts a
 * song's sequence with its wavetable, and loops it on controllers 25 and 26. The game's code is C++ on JSystem. The
 * driver is compiled for Gekko and stored in the game's .gcsflib. The player boots the game's start-up code: the OS
 * initialisation and the static constructors. The rip patches the game's main to branch here.
 *
 * The driver calls the game's functions to do what the game's main does for sound, without its graphics. The profile
 * in `driver_params` gives their addresses. The ripper fills in the profile. The driver starts the video interface
 * first. Its retraces pace the driver as they pace the game's frames. The steps that follow:
 *   2. what JSystem's framework sets up first: OSInit, DVDInit, the root heap and the system heap. The driver writes
 *      the two heaps to the framework's variables, which the sound code reads;
 *   3. the ARAM manager, the main thread's JKRThread, and the game's loader: a JKRTask thread that runs the loads;
 *   4. a video manager with only its render mode, and the game's system object, with only its process manager. The
 *      sound system and the sound manager add themselves to the process manager. The driver runs the manager's frame
 *      process once a frame, as the game's main loop does, and leaves out the rest of the game's frame;
 *   5. the sound system: AX, the synthesizer, the sequencer, the aux effects and the sound archives. The loader mounts
 *      the archives. The driver waits until the sound system reports them loaded, then ends the loading mode of the
 *      process manager, as the game's main does;
 *   6. the sound manager. It queues the load of each song's samples into ARAM. The driver waits for the song's;
 *   7. the song, by its number in the song table, through the function that the game's scenes call.
 * The sequence plays from the AX callback, which also runs the sound manager. A step that fails stops the driver with
 * its number in the status word (step 1 is the driver's check of its parameter block). `driver_params.status` reports
 * the driver's progress to the player (see docs/gcsf.md).
 *
 * Build with `driver/build.py pokemon_box` (clang). The result is committed as src/rip/driver_pokemon_box_blob.h.
 * Building GCSF itself requires no PowerPC toolchain.
 */

#include "driver.h"

struct Params {
    u32 magic;
    u32 version;
    u32 status;   /* written by the driver */
    u32 sound_id; /* the song's number in the song table; patched by each .minigcsf */
    u32 sound;    /* the song's slot in the sound manager while it plays, then 0 (written by the driver) */
    /* the game profile: the sizes that the game's main gives */
    u32 frame_retraces;   /* video retraces in a frame of the game */
    u32 max_heaps;        /* the root heap's maximum of standard heaps */
    u32 system_heap_size;
    u32 aram_audio_size;  /* ARAM for audio */
    u32 aram_graph_size;  /* ARAM for graphics */
    u32 aram_priorities;  /* the ARAM manager's three thread priorities, a byte each, from bit 16 down */
    u32 thread_size;      /* a JKRThread, for the main thread's */
    u32 system_size;      /* the game's system object */
    u32 process_size;     /* the process manager */
    u32 video_size;       /* JUTVideo */
    /* the game profile: the addresses of the game's functions and variables */
    u32 os_init;             /* void OSInit(void) */
    u32 dvd_init;            /* void DVDInit(void) */
    u32 vi_init;             /* void VIInit(void) */
    u32 vi_wait_for_retrace; /* void VIWaitForRetrace(void) */
    u32 get_current_thread;  /* OSThread* OSGetCurrentThread(void) */
    u32 create_root_heap;    /* JKRExpHeap* JKRExpHeap::createRoot(int max_heaps, bool) */
    u32 create_exp_heap;     /* JKRExpHeap* JKRExpHeap::create(u32 size, JKRHeap* parent, bool) */
    u32 become_current_heap; /* JKRHeap* JKRHeap::becomeCurrentHeap(JKRHeap*) */
    u32 root_heap;           /* the framework's variable of the root heap */
    u32 system_heap;         /* the framework's variable of the system heap */
    u32 create_aram;         /* JKRAram* JKRAram::create(u32 audio, u32 graph, s32, s32, s32) */
    u32 alloc;               /* void* operator new(u32 size) from the current heap */
    u32 thread_ctor;         /* JKRThread::JKRThread(OSThread*, int message_count) */
    u32 main_thread;         /* the framework's variable of the main thread's JKRThread */
    u32 create_loader;       /* the game's loader and its JKRTask */
    u32 video_manager;       /* JUTVideo's variable of its manager */
    u32 render_mode;         /* the framework's variable of the render mode */
    u32 system;              /* the variable of the game's system object */
    u32 process_offset;      /* the process manager in the system object */
    u32 process_ctor;        /* the process manager's constructor: (manager) */
    u32 process_calc;        /* the process manager's frame process, a slot of its vtable */
    u32 process_loading;     /* the process manager's byte of the loading mode */
    u32 create_sound_system; /* the sound system's creation */
    u32 sound_system;        /* the variable of the sound system */
    u32 load_slot;           /* the slot of the loadable objects' vtable that starts the load: (object, bool async) */
    u32 loaded_slot;         /* the slot that reports the load done: bool (object) */
    u32 create_manager;      /* the sound manager's creation */
    u32 manager;             /* the variable of the sound manager */
    u32 samples_offset;      /* the manager's records of the songs' samples: a vector of pointers */
    u32 samples_address;     /* a record's ARAM address of the samples, 0 until they're loaded */
    u32 slots_offset;        /* the manager's slots: a vector of pointers to a slot's pointer and its fader */
    u32 slot_playing;        /* a slot's byte that is set while its sequence plays */
    u32 play;                /* bool (u32 song): the function through which the scenes play a song */
};

__attribute__((section(".params"), used)) volatile struct Params driver_params = {
    .magic = PARAMS_MAGIC,
    .version = PARAMS_VERSION,
};

#include "aram_manager.h"
#include "frames.h"
#include "jsystem_heaps.h"

/* The game's frame process: the process manager's, without the graphics and the scene. */
static void run_frame(u32 process) {
    ((fn1)virtual_function(process, driver_params.process_calc))(process);
    wait_frame();
}

/* The object that `vector` points to: the vector's begin and end words, then the pointers. Index `index` of it, or 0
   past its end. */
static u32 vector_entry(u32 vector, u32 index) {
    const u32 begin = word(vector);
    const u32 end = word(vector + 4);
    return begin + index * 4 < end ? word(begin + index * 4) : 0;
}

/* The slot of the manager that plays a sequence, or 0. */
static u32 playing_slot(u32 manager) {
    volatile struct Params* p = &driver_params;
    for (u32 i = 0;; i++) {
        const u32 entry = vector_entry(manager + p->slots_offset, i);
        if (!entry)
            return 0;
        const u32 slot = word(entry);
        if (slot && byte(slot + p->slot_playing))
            return slot;
    }
}

__attribute__((noreturn)) void driver_main(void) {
    volatile struct Params* p = &driver_params;
    if (p->magic != PARAMS_MAGIC || p->version != PARAMS_VERSION)
        fail(1);

    /* The video interface, for the retraces. */
    ((fn0)p->vi_init)();

    /* What JSystem's framework sets up first. The sound code reads the system heap from the framework's variable. */
    ((fn0)p->os_init)();
    ((fn0)p->dvd_init)();
    u32 system_heap;
    const u32 root = create_jsystem_heaps(&system_heap);
    *(volatile u32*)p->root_heap = root;
    *(volatile u32*)p->system_heap = system_heap;
    ((fn1)p->become_current_heap)(system_heap);

    /* The ARAM manager, the main thread's JKRThread and the game's loader. */
    create_aram_manager();
    const u32 thread = ((fn1)p->alloc)(p->thread_size);
    if (!thread)
        fail(3);
    ((fn3)p->thread_ctor)(thread, ((fn0)p->get_current_thread)(), 4);
    *(volatile u32*)p->main_thread = thread;
    ((fn0)p->create_loader)();

    /* A video manager with only its render mode: the process manager reads the size of the frame buffer from it. The
       rest of JUTVideo drives the video interface for the graphics. */
    const u32 video = ((fn1)p->alloc)(p->video_size);
    if (!video)
        fail(4);
    for (u32 i = 0; i < p->video_size; i += 4)
        *(volatile u32*)(video + i) = 0;
    *(volatile u32*)(video + 4) = word(p->render_mode);
    *(volatile u32*)p->video_manager = video;

    /* The system object with its process manager. Nothing else of the object is read. */
    const u32 system = ((fn1)p->alloc)(p->system_size);
    const u32 process = ((fn1)p->alloc)(p->process_size);
    if (!system || !process)
        fail(4);
    for (u32 i = 0; i < p->system_size; i += 4)
        *(volatile u32*)(system + i) = 0;
    ((fn1)p->process_ctor)(process);
    *(volatile u32*)(system + p->process_offset) = process;
    *(volatile u32*)p->system = system;

    /* The sound system, and the load of its archives by the loader. */
    ((fn0)p->create_sound_system)();
    const u32 sound_system = word(p->sound_system);
    if (!sound_system)
        fail(5);
    ((fn2)virtual_function(sound_system, p->load_slot))(sound_system, 1);
    for (u32 frames = 0; !(((fn1)virtual_function(sound_system, p->loaded_slot))(sound_system) & 0xff); frames++) {
        if (frames > SETUP_FRAMES)
            fail(5);
        run_frame(process);
    }
    *(volatile u8*)(process + p->process_loading) = 0;

    /* The sound manager, and the load of the song's samples. */
    ((fn0)p->create_manager)();
    const u32 manager = word(p->manager);
    if (!manager)
        fail(6);
    for (u32 frames = 0;; frames++) {
        const u32 record = vector_entry(manager + p->samples_offset, p->sound_id);
        if (record && word(record + p->samples_address))
            break;
        if (frames > SETUP_FRAMES)
            fail(6);
        run_frame(process);
    }

    /* The song. */
    if (!(((fn1)p->play)(p->sound_id) & 0xff))
        fail(7);
    p->sound = playing_slot(manager);
    if (!p->sound)
        fail(7);
    p->status = STATUS_PLAYING;

    for (;;) {
        run_frame(process);
        if (p->status == STATUS_PLAYING && !byte(p->sound + p->slot_playing)) {
            p->sound = 0;
            p->status = STATUS_FINISHED;
        }
    }
}

__attribute__((naked, section(".text.entry"))) void driver_entry(void) {
    __asm__ volatile("b driver_main");
}
