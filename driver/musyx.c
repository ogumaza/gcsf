// SPDX-License-Identifier: MIT

/*
 * GCSF guest driver for games whose sound library is MusyX. It calls MusyX's functions, not a game's layer over
 * them. The driver is compiled for Gekko and stored in the game's .gcsflib. The player boots the game's start-up code:
 * the OS initialisation and the static constructors. The rip patches the game's main to branch here.
 *
 * The driver then does what a game's start-up does for MusyX. It leaves out the graphics. The profile in
 * `driver_params` gives the addresses and MusyX's settings. The ripper fills in the profile. The driver first calls
 * the start-up functions that the game calls before its sound, such as DVDInit. Then it sets up the ARAM, its queue
 * and the audio interface. The steps that follow:
 *   2. MusyX: its memory hooks, sndInit with the game's numbers of voices and its share of ARAM, the functions that the
 *      game calls after sndInit, the output mode, and sndVolume for some games;
 *   3. the header of the rip's catalogue of sounds (see docs/gcsf.md, "MusyX catalogue");
 *   4. the sound's description in the catalogue;
 *   5. the sound's groups, words and controllers in the catalogue. Then the words that the catalogue gives the sound,
 *      such as the settings of the game's reverbs, sndVolume and sndMasterVolume for some sounds, and the aux effects
 *      of studio 0;
 *   6. the sound's groups: each group's project, pool, sample directory and samples, read from the rip's files, then
 *      pushed with sndPushGroup. Groups in a row from one set of files share the files. MusyX moves the samples to
 *      ARAM;
 *   7. the sound's kind: a song that has a file, an effect, a level's stream with MUSYX_LEVEL_STREAMS, or the drive's
 *      audio streams of a level's script with MUSYX_DRIVE_STREAMS;
 *   8. a song: its file, then sndSeqPlayEx and the song's volume, with the song's fade-in for some games. With
 *      MUSYX_SONG_CONTROLS, an OS alarm then sets the song's MIDI controllers;
 *   9. an effect: sndFXStartEx and the effect's MIDI controllers.
 * The driver's thread then sleeps for good. The sound plays from the audio and DSP interrupts. The OS's idle loop runs
 * while no thread can. A step that fails stops the driver with its number in the status word (step 1 is the driver's
 * check of its parameter block). A file of the rip that doesn't open fails as step 10 for the catalogue, 20, 30, 40 and
 * 50 for a group's project, pool, sample directory and samples, and 60 for a song. A failed allocation for the file
 * adds 1 to that step, a read that doesn't start adds 2 and a read that fails adds 3. `driver_params.status` reports
 * the driver's progress to the player (see docs/gcsf.md).
 *
 * MusyX allocates its memory through the hooks. The driver hands out the OS's arena, from the bottom up, and never
 * takes memory back. The sound's files follow MusyX's memory in the arena.
 *
 * driver/musyx_upload.c builds this file with MUSYX_UPLOAD defined. That driver is for a game whose sample file doesn't
 * fit in main memory. It pushes each group without samples in memory. MusyX then asks for the group's samples through
 * its upload callback (sndSetSampleDataUploadCallback, from MusyX 1.5.2 on), a chunk at a time. The driver reads each
 * chunk from the set's sample file. That driver's parameter block holds two more words. Its step 50 fails when the
 * sample file doesn't open. A read of a chunk that doesn't start fails as step 52, and one that fails as step 53. The
 * code that only that driver runs stays under MUSYX_UPLOAD. driver/musyx.c's blob, and with it every other game's
 * rips, then stays as it was.
 *
 * driver/musyx_song_controls.c builds this file with MUSYX_SONG_CONTROLS defined. That driver is for a game whose code
 * sets the MIDI controllers of a song's channels once the song plays, such as Resident Evil's rooms. A song's entry in
 * the catalogue can then hold controller settings too. The driver sets an OS alarm as the song starts. The alarm's
 * handler sets each controller through sndSeqCntrl, as the game's code does. That driver's parameter block holds four
 * more words. The code that only that driver runs stays under MUSYX_SONG_CONTROLS.
 *
 * driver/musyx_studios.c builds this file with MUSYX_UPLOAD and MUSYX_STUDIOS defined. That driver is for a game that
 * plays its songs and its effects on studios of their own, such as Geist. After sndInit, the driver activates studios 1
 * and 2 and feeds each into studio 0 through the game's input, as the game's set-up does. A function of the game's
 * set-up then sets the aux effects of those studios (after_init). The game's calls of sndVolume follow, in place of the
 * call of 127. Once the output mode is set, the driver gives the inputs the volumes of the game's options. A sound's
 * entry in the catalogue names its studio. That driver's parameter block contains 17 more words after the two of
 * MUSYX_UPLOAD. The code that only that driver runs stays under MUSYX_STUDIOS.
 *
 * driver/musyx_studios.c also defines MUSYX_LEVEL_STREAMS. A sound of the catalogue can then be a stream of a level's
 * cutscenes that the game reads from the disc and plays through MusyX's streams (play_stream). The driver then runs
 * the game's frames itself. That driver's parameter block contains 21 more words after those of MUSYX_STUDIOS. The code
 * that only those sounds run stays under MUSYX_LEVEL_STREAMS.
 *
 * driver/musyx_studios.c also defines MUSYX_DRIVE_STREAMS. A sound of the catalogue can then be the drive's audio
 * streams (DTK) that a level's script plays, such as Geist's menu music (play_drive_stream). The driver makes the
 * game's set-up of its sound system and sends the sound system the script's messages. libdtk and the disc drive play
 * the tracks. That driver's parameter block contains 5 more words after those of MUSYX_LEVEL_STREAMS. The code that
 * only those sounds run stays under MUSYX_DRIVE_STREAMS.
 *
 * Build with `driver/build.py musyx`, `driver/build.py musyx_upload`, `driver/build.py musyx_song_controls` and
 * `driver/build.py musyx_studios` (clang). The results are committed as src/rip/driver_musyx_blob.h,
 * src/rip/driver_musyx_upload_blob.h, src/rip/driver_musyx_song_controls_blob.h and
 * src/rip/driver_musyx_studios_blob.h. Building GCSF itself requires no PowerPC toolchain.
 */

#include "driver.h"

#define STARTUP_CALLS 4u
#define AFTER_INIT_CALLS 2u

/* The catalogue's header: its magic, its version, the number of sounds and where they start, the number of group
 * entries and where they start, the number of words to write and where they start. All values are big-endian. A
 * sound's settings of its MIDI controllers follow its words, in the same form. */
#define CATALOGUE_MAGIC 0x47434d58u /* 'GCMX' */
#define CATALOGUE_VERSION 1u
#define CATALOGUE_HEADER_SIZE 32u
#define SOUND_SIZE 20u
#define GROUP_SIZE 4u
#define WRITE_SIZE 8u

/* A sound's kind in the catalogue. */
#define KIND_SONG 0u
#define KIND_EFFECT 1u
#ifdef MUSYX_LEVEL_STREAMS
#define KIND_STREAM 2u
#endif
#ifdef MUSYX_DRIVE_STREAMS
#define KIND_DRIVE_STREAM 3u
#endif

/* A sound's volume of 0xff leaves the volume that MusyX gives it. A song's number of 0xffff means none. */
#define DEFAULT_VOLUME 0xffu
#define NO_SONG 0xffffu

/* sndSeqPlayEx's and sndFXStartEx's failure. */
#define INVALID_ID 0xffffffffu

/* MusyX's full volume. sndSeqPlayEx starts a song at it unless its parameters give another volume. */
#define FULL_VOLUME 127u

/* The flag of SND_PLAYPARA that makes sndSeqPlayEx start the song at the volume that the parameters give. The flags are
 * the parameters' first word. The volume's time is the half at +14, and the volume itself the byte at +16. */
#define PLAYPARA_VOLUME 4u

/* A controller setting's first word holds the controller in its low byte. This bit sends a 14-bit value through
 * sndFXCtrl14. Without it, sndFXCtrl sends a 7-bit value. A song's setting holds the MIDI channel in bits 16 to 23. */
#define CONTROLLER_14_BIT 0x100u
#define CONTROLLER_CHANNEL_SHIFT 16u

/* The DVD library's states of a read. */
#define DVD_STATE_END 0
#define DVD_STATE_BUSY 1
#define DVD_STATE_WAITING 2

/* The forms of sndInit: before MusyX 1.5.1 it takes no number of studios. */
#define INIT_WITHOUT_STUDIOS 0u
#define INIT_WITH_STUDIOS 1u

/* The forms of sndSeqPlay: sndSeqPlayEx takes a studio after the parameters. */
#define SEQ_PLAY_WITHOUT_STUDIO 0u
#define SEQ_PLAY_WITH_STUDIO 1u

#ifdef MUSYX_STUDIOS
/* The studios that the game activates besides studio 0, and the calls of sndVolume in its set-up */
#define EXTRA_STUDIOS 2u
#define VOLUME_CALLS 3u
#endif

#ifdef MUSYX_LEVEL_STREAMS
/* The game's functions that set up its level streams, called in order, and the words of a request to play one */
#define STREAM_INIT_CALLS 5u
#define STREAM_REQUEST_WORDS 8u
/* The flag of a request that preloads the stream, as the game's VNSPreloadRTA sends it */
#define STREAM_PRELOAD 0x80u
/* The flag of the stream manager's open that starts a stream that the game has preloaded */
#define STREAM_OPEN_PRELOADED 0x10u
/* The stream manager's handle while no stream plays */
#define NO_STREAM -1
#endif

#ifdef MUSYX_DRIVE_STREAMS
/* A program of the drive's audio streams (play_drive_stream): its header of two words, then its steps */
#define PROGRAM_HEADER_SIZE 8u
#define STEP_SIZE 16u
/* A step's message to the sound system that adds a track, removes one, and ends the track's events (see
 * play_drive_stream). A step with message 0 is a timer. */
#define MESSAGE_ADD_TRACK 0x2403u
#define MESSAGE_REMOVE_TRACK 0x2404u
#define MESSAGE_TRACK_EVENT 0x240eu
#define STEP_TIMER 0u
/* The events and the timers that wait to run, and the handles of the tracks that the steps add */
#define PENDING_EVENTS 8u
#define TIMERS 8u
#define TRACK_HANDLES 16u
/* A video field lasts 1,001 / 60 ms. A timer's time has passed once its fields * 1,001 >= its ms * 60. */
#define FIELD_MS_NUMERATOR 1001u
#define FIELD_MS_DENOMINATOR 60u
#endif

struct Params {
    u32 magic;
    u32 version;
    u32 status;   /* written by the driver */
    u32 sound_id; /* the sound's number in the rip's catalogue */
    u32 sound;    /* unused: MusyX keeps the sound's state itself */
    /* the OS and the disc */
    u32 os_sleep_thread;                /* void OSSleepThread(OSThreadQueue*) */
    u32 os_get_arena_lo;                /* void* OSGetArenaLo(void) */
    u32 os_get_arena_hi;                /* void* OSGetArenaHi(void) */
    u32 startup[STARTUP_CALLS];         /* functions without arguments, called first; 0 for none */
    u32 dvd_open;                       /* BOOL DVDOpen(const char*, DVDFileInfo*) */
    u32 dvd_read_async_prio;            /* BOOL DVDReadAsyncPrio(DVDFileInfo*, void*, s32, s32, callback, s32). For a
                                           game without it, the profile gives DVDReadPrio. That function waits for the
                                           read. It takes the priority in place of the callback. The driver passes 0
                                           there. */
    u32 dvd_get_command_block_status;   /* s32 DVDGetCommandBlockStatus(DVDCommandBlock*) */
    u32 dvd_close;                      /* BOOL DVDClose(DVDFileInfo*) */
    /* the ARAM and the audio interface */
    u32 ar_init;          /* u32 ARInit(u32* stack, u32 count) */
    u32 aram_blocks;      /* the ARAM allocator's block list (ARInit's stack) */
    u32 aram_block_count; /* its number of entries */
    u32 arq_init;         /* void ARQInit(void) */
    u32 ai_init;          /* void AIInit(u8* stack): 0 for no call */
    /* MusyX */
    u32 snd_set_hooks; /* void sndSetHooks(SND_HOOKS*): 0 if the library has no hooks */
    u32 snd_init;      /* s32 sndInit(voices, music, sfx, [studios,] flags, aram_size) */
    u32 init_form;     /* INIT_WITH_STUDIOS or INIT_WITHOUT_STUDIOS */
    u32 voices, music, sfx, studios, init_flags, aram_size;
    u32 after_init[AFTER_INIT_CALLS]; /* functions without arguments, called after sndInit; 0 for none */
    u32 snd_output_mode;              /* void sndOutputMode(SND_OUTPUTMODE): 0 for no call */
    u32 output_mode;
    u32 snd_push_group;  /* bool sndPushGroup(void* project, u16 group, void* samples, void* sdir, void* pool) */
    u32 snd_seq_play;    /* u32 sndSeqPlayEx(u16 group, u16 song, void* arr, SND_PLAYPARA*, [u8 studio]) */
    u32 seq_play_form;   /* SEQ_PLAY_WITH_STUDIO or SEQ_PLAY_WITHOUT_STUDIO */
    u32 snd_seq_volume;  /* void sndSeqVolume(u8 volume, u16 time, u32 seq, u8 mode) */
    u32 snd_fx_start_ex; /* u32 sndFXStartEx(u16 effect, u8 volume, u8 pan, u8 studio) */
    /* studio 0's aux effects, A then B: 0 for none */
    u32 snd_set_aux_processing_callbacks; /* void sndSetAuxProcessingCallbacks(u8 studio, callback A, void* user A,
                                             u8 midi A, u32 seq A, callback B, void* user B, u8 midi B, u32 seq B) */
    u32 aux_callback[2]; /* the effects' callbacks */
    u32 aux_user[2];     /* their parameter blocks in the game's memory */
    u32 aux_prepare[2];  /* bool prepare(void* user): 0 for no call */
    u32 aux_midi[2];     /* the MIDI channel that controls each effect, or 0xff for none. The driver reads it only
                            with sndSetAuxProcessingCallbacks. */
    /* void sndVolume(u8 volume, u16 time, u8 group): 0 for no call. MusyX starts every volume group at a volume of 0.
     * The start-ups of Metroid Prime and Metroid Prime 2 call sndVolume(127, 0, 0xff). That call gives every group its
     * full volume. A song's start sets the song's group again. Nothing else sets an effect's group. */
    u32 snd_volume;
    /* bool sndFXCtrl(u32 handle, u8 controller, u8 value) and bool sndFXCtrl14(u32 handle, u8 controller, u16 value):
     * 0 for a game whose catalogue sets no controllers */
    u32 snd_fx_ctrl;
    u32 snd_fx_ctrl14;
    /* A volume for the groups after the sound's words: 0 for none. The driver then calls sndVolume(group_volume, 0,
     * volume_group). A sound's words set it for that sound alone. Two of Nintendo Puzzle Collection's modules set every
     * group to 110 after the call of 127. */
    u32 group_volume;
    /* void sndMasterVolume(u8 volume, u16 time, u8 music, u8 fx): 0 for no call. The driver calls it after the sound's
     * words and group_volume's call, with master_volume and a time of 0. master_music and master_fx say whether the
     * call sets the master volume of the music and that of the effects. With neither, the driver makes no call. A
     * sound's words can set the three values for that sound alone. */
    u32 snd_master_volume;
    u32 master_volume, master_music, master_fx;
    /* A song's fade-in in ms, or 0 for none. With a fade-in, the driver starts the song at a volume of 0 through
     * sndSeqPlayEx's parameters (fade_in_para). It then calls sndSeqVolume(volume, song_fade_in, seq, 0). MusyX then
     * raises the song's volume over that time. Star Fox Adventures starts every song that way, over 500 ms. Resident
     * Evil Zero's cutscenes start their songs over 133 ms. A sound's words can set it for that sound alone. */
    u32 song_fade_in;
    /* The volume group that group_volume's call of sndVolume sets: 0xff for every group. */
    u32 volume_group;
#ifdef MUSYX_UPLOAD
    /* void sndSetSampleDataUploadCallback(void* (*callback)(u32 offset, u32 bytes), u32 chunk) */
    u32 snd_set_upload_callback;
    /* void aramSyncTransferQueue(void): waits until MusyX's queue of copies to ARAM is empty */
    u32 aram_sync;
#endif
#ifdef MUSYX_STUDIOS
    /* bool sndActivateStudioEx(u8 studio, bool is_master, SND_STUDIO_TYPE type), bool sndAddStudioInput(u8 studio,
     * SND_STUDIO_INPUT* input) and bool sndRemoveStudioInput(u8 studio, SND_STUDIO_INPUT* input) */
    u32 snd_activate_studio_ex;
    u32 snd_add_studio_input;
    u32 snd_remove_studio_input;
    /* For studios 1 and 2: the address of the game's SND_STUDIO_INPUT that feeds the studio into studio 0, or 0 for a
     * studio that the game doesn't activate. The input's first byte is its volume. MusyX keeps the address. */
    u32 studio_input[EXTRA_STUDIOS];
    /* The volume that the game's options give each input once the game runs */
    u32 input_volume[EXTRA_STUDIOS];
    /* The calls of sndVolume that the game's set-up makes after its aux effects, each as its volume, its time and its
     * group. They replace driver/musyx.c's call of sndVolume(127, 0, 0xff). */
    u32 volume_call_count;
    u32 volume_calls[VOLUME_CALLS * 3];
#endif
#ifdef MUSYX_LEVEL_STREAMS
    /* The video interface gives the game's frames: void VIInit(void) and void VIWaitForRetrace(void). The
     * driver calls VIInit only for a stream. */
    u32 vi_init;
    u32 vi_wait_for_retrace;
    u32 frame_retraces; /* the retraces of a frame of the game */
    u32 frame_ms;       /* a float's bits: the time of a frame in ms that the game passes to its services */
    /* The OS's heaps, from which the game's code allocates its buffers: void* OSInitAlloc(void* start, void* end,
     * int heaps), int OSCreateHeap(void* start, void* end) and int OSSetCurrentHeap(int heap). The driver gives the
     * game's heap game_heap_size bytes of the arena. */
    u32 os_init_alloc;
    u32 os_create_heap;
    u32 os_set_current_heap;
    u32 game_heap_size;
    /* The set-ups of the game's streams, without arguments, in order: 0 for none */
    u32 stream_init[STREAM_INIT_CALLS];
    /* void load(void* table, u32 size, void* slot): loads a level's SLT table into the slot at slt_slot */
    u32 slt_load;
    u32 slt_slot;
    /* int play(request*, void*): starts or preloads the stream of the request's ID. It writes the stream's handle at
     * +0x14 of the request. */
    u32 slt_play;
    /* s16 open(..., u32 flags, s16 stream): the stream manager's open of the disc's streams. With
     * STREAM_OPEN_PRELOADED in the flags and the handle of a preloaded stream, it ends the stream's preload and
     * returns the handle. It reads no other argument then. */
    u32 stream_open;
    /* bool start(s16 stream, u32 request_handle, u32 preload): the start of the A stream of the stream manager */
    u32 sam_start;
    u32 sam_handle; /* the address of that manager's s16 handle, NO_STREAM once the stream has ended */
    /* The services that the game's frame calls with the frame's time in f1: the disc reads of the streams, then the
     * stream manager's update */
    u32 stream_service;
    u32 sam_update;
#endif
#ifdef MUSYX_DRIVE_STREAMS
    /* The game's set-up of its sound system: it registers the system and starts libdtk (DTKInit). void init(void). */
    u32 audio_init;
    /* u32 post(u32 id, u32 message, void* args): sends a message to the system in the top byte of `id`. That system
     * gets the rest of `id`. void register(u32 system, handler, u32 context) gives a system its handler: u32
     * handler(u32 object, u32 message, void* args, u32 context). */
    u32 post_message;
    u32 register_system;
    u32 sound_system;  /* the ID of the sound system's object */
    u32 script_object; /* the ID of the script's object: it sends the messages and gets the tracks' events */
#endif
#ifdef MUSYX_SONG_CONTROLS
    /* bool sndSeqCntrl(u32 seq, u8 channel, u8 controller, u8 value) */
    u32 snd_seq_cntrl;
    /* void OSCreateAlarm(OSAlarm*) and void OSSetAlarm(OSAlarm*, OSTime ticks, handler). The handler takes the
     * alarm and the OSContext. */
    u32 os_create_alarm;
    u32 os_set_alarm;
    /* The time from a song's start to the settings of its controllers, in ticks of the time base */
    u32 song_control_delay;
#endif
};

__attribute__((section(".params"), used)) volatile struct Params driver_params = {
    .magic = PARAMS_MAGIC,
    .version = PARAMS_VERSION,
};

/* The OS's arena. The driver hands it out from the bottom up. */
static u32 heap_next;
static u32 heap_end;

/* MusyX's memory hooks: its malloc and its free. */
static u32 hooks[2];

/* A DVDFileInfo: the command block (0x30 bytes), the file's start and length, and the callback. */
static u32 file_info[16] __attribute__((aligned(32)));

/* sndSeqPlayEx's parameters (SND_PLAYPARA) for a song with a fade-in: the volume's flag, then zeros. The song then
 * starts at a volume of 0, at once. The parameters of Star Fox Adventures and Resident Evil Zero take 32 bytes. */
static u32 fade_in_para[8];

#include "sleep.h"

#include "arena.h"

static u32 hook_malloc(u32 size) {
    return heap_alloc(size);
}

static void hook_free(u32 address) {
    (void)address;
}

/* The path "MusyX/<number><extension>" in `out`. `out` holds at least 32 bytes. */
static void file_path(char* out, u32 number, const char* extension) {
    static const char prefix[] = "MusyX/";
    u32 n = 0;
    for (const char* c = prefix; *c; c++)
        out[n++] = *c;
    char digits[10];
    u32 count = 0;
    do {
        digits[count++] = (char)('0' + number % 10);
        number /= 10;
    } while (number);
    while (count)
        out[n++] = digits[--count];
    for (const char* c = extension; *c; c++)
        out[n++] = *c;
    out[n] = 0;
}

/* Reads `length` bytes from `offset` in the open file `info` to `data`, and waits for them. Fails at `step` + 2 if the
 * read doesn't start, and at `step` + 3 if it fails. */
static void read_file(u32 info, u32 data, u32 length, u32 offset, u32 step) {
    volatile struct Params* p = &driver_params;
    if (!((fn6)p->dvd_read_async_prio)(info, data, length, offset, 0, 2))
        fail(step + 2);
    for (;;) {
        const int state = (int)((fn1)p->dvd_get_command_block_status)(info);
        if (state == DVD_STATE_END)
            break;
        if (state != DVD_STATE_BUSY && state != DVD_STATE_WAITING)
            fail(step + 3);
    }
}

/* Reads the rip's file at `path` into the arena. Returns its address and sets `*size`. Fails at `step` if the file
 * is missing or can't be read. */
static u32 load_file(const char* path, u32* size, u32 step) {
    volatile struct Params* p = &driver_params;
    if (!((fn2)p->dvd_open)((u32)path, (u32)file_info))
        fail(step);
    const u32 length = file_info[0x34 / 4];
    const u32 rounded = (length + 31) & ~31u;
    const u32 data = heap_alloc(rounded ? rounded : 32);
    if (!data)
        fail(step + 1);
    if (rounded)
        read_file((u32)file_info, data, rounded, 0, step);
    ((fn1)p->dvd_close)((u32)file_info);
    *size = length;
    return data;
}

#ifdef MUSYX_LEVEL_STREAMS
/* The request to play a stream: +4 the stream's ID, +8 and +0xC the request's arguments, +0x10 its flags, and +0x14
 * the handle that the game writes. */
static u32 stream_request[STREAM_REQUEST_WORDS];

/* Calls the game's service at `fn` with the float at `ms` in f1, as the game's frame calls it. The driver is built
 * without floating point. A float that it passed would go in a general register. */
__attribute__((naked)) static void call_with_frame_time(u32 fn, const volatile u32* ms) {
    __asm__ volatile("mtctr 3\n"
                     "lfs 1, 0(4)\n"
                     "bctr\n");
}

/* Plays the A stream of `id` from the level's SLT table in the rip's file `table`, as the game plays a cutscene's
 * stream. The driver starts the video interface and creates the game's heap, then makes the game's set-ups of its
 * streams. It loads the table and asks the game to preload the stream. The game opens the level's pack and reads the
 * first sectors of the stream. The driver then starts the stream as the game's start of a preloaded cutscene does for
 * its A stream: the stream manager's open ends the preload, and the A stream starts. The driver leaves out the
 * cutscene's other streams. Those move the level's objects. Once 8 sectors are in, the game allocates MusyX's two
 * streams at the volume of its options, the left channel panned left and the right one panned right, on studio 0.
 * Each frame, the driver then calls the game's services. The stream plays to the end of its data. The stream manager
 * then frees MusyX's streams, and the driver reports that the sound has finished. The table's file fails as step 70
 * to 73, as load_file says. A heap that doesn't fit fails as step 74, and a stream that doesn't start as step 75. */
__attribute__((noreturn)) static void play_stream(u32 id, u32 table) {
    volatile struct Params* p = &driver_params;
    ((fn0)p->vi_init)();

    const u32 heap = heap_alloc(p->game_heap_size);
    if (!heap)
        fail(74);
    const u32 heap_start = (((fn3)p->os_init_alloc)(heap, heap + p->game_heap_size, 1) + 31) & ~31u;
    ((fn1)p->os_set_current_heap)(((fn2)p->os_create_heap)(heap_start, heap + p->game_heap_size));
    for (u32 i = 0; i < STREAM_INIT_CALLS; i++)
        if (p->stream_init[i])
            ((fn0)p->stream_init[i])();

    char path[32];
    u32 size = 0;
    file_path(path, table, ".slt");
    const u32 slt = load_file(path, &size, 70);
    ((fn3)p->slt_load)(slt, size, p->slt_slot);

    stream_request[1] = id;
    stream_request[2] = 0xffffffffu;
    stream_request[4] = STREAM_PRELOAD;
    ((fn2)p->slt_play)((u32)stream_request, 0);
    const s32 stream = *(volatile s16*)p->sam_handle;
    if (stream == NO_STREAM || (s16)((fn7)p->stream_open)(0, 0, 0, 0, 0, STREAM_OPEN_PRELOADED, (u32)stream) != stream ||
        !((fn3)p->sam_start)((u32)stream, stream_request[5], 0))
        fail(75);
    p->status = STATUS_PLAYING;

    for (;;) {
        for (u32 i = 0; i < p->frame_retraces; i++)
            ((fn0)p->vi_wait_for_retrace)();
        call_with_frame_time(p->stream_service, &p->frame_ms);
        call_with_frame_time(p->sam_update, &p->frame_ms);
        if (*(volatile s16*)p->sam_handle == NO_STREAM) {
            p->status = STATUS_FINISHED;
            sleep_forever();
        }
    }
}
#endif

#ifdef MUSYX_DRIVE_STREAMS
/* The arguments of a message to the sound system: +4 the path of a track or a track's handle, +8 the sender, and +0xC
 * the event of the track's end. */
static u32 message_args[4];
static u32 track_handles[TRACK_HANDLES];
/* The events that the sound system has sent the script's object and that wait to run. The audio interface's interrupt
 * adds them. */
static volatile u32 pending_events[PENDING_EVENTS];
static volatile u32 pending_count;
/* The timers that run: each one's event, its time in ms, and the video fields since it started */
static u32 timer_events[TIMERS];
static u32 timer_ms[TIMERS];
static u32 timer_fields[TIMERS];
static u32 timer_count;

/* The handler of the script's object. It keeps the event of each track's end (message MESSAGE_TRACK_EVENT, the event at
 * +4 of the arguments) for the driver's next frame. */
static u32 script_handler(u32 object, u32 message, u32 args, u32 context) {
    (void)object;
    (void)context;
    if (message == MESSAGE_TRACK_EVENT && pending_count < PENDING_EVENTS) {
        pending_events[pending_count] = word(args + 4);
        pending_count = pending_count + 1;
    }
    return 1;
}

/* Runs the steps of `program` (`size` bytes) whose case is `event`, in order. */
static void run_case(const u8* program, u32 size, u32 event) {
    volatile struct Params* p = &driver_params;
    const u32 steps = be32(program);
    for (u32 i = 0; i < steps && PROGRAM_HEADER_SIZE + (i + 1) * STEP_SIZE <= size; i++) {
        const u8* step = program + PROGRAM_HEADER_SIZE + i * STEP_SIZE;
        if (be32(step) != event)
            continue;
        const u32 message = be32(step + 4), arg = be32(step + 8), step_event = be32(step + 12);
        if (message == STEP_TIMER) {
            if (timer_count < TIMERS) {
                timer_events[timer_count] = step_event;
                timer_ms[timer_count] = arg;
                timer_fields[timer_count] = 0;
                timer_count++;
            }
            continue;
        }
        message_args[0] = 0;
        message_args[1] = message == MESSAGE_ADD_TRACK      ? (u32)program + arg
                          : message == MESSAGE_REMOVE_TRACK ? (arg < TRACK_HANDLES ? track_handles[arg] : 0)
                                                            : 0;
        message_args[2] = p->script_object;
        message_args[3] = step_event;
        const u32 result = ((fn3)p->post_message)(p->sound_system, message, (u32)message_args);
        if (message == MESSAGE_ADD_TRACK && i < TRACK_HANDLES)
            track_handles[i] = result;
    }
}

/* Plays the drive's audio streams as a level's script plays them, from the program in the rip's file `number` (".dtk").
 * The program's header gives the number of its steps and the case that starts it. A step has four words: its case,
 * the message that it sends to the sound system, the message's argument and the event of a track's end. The argument
 * of MESSAGE_ADD_TRACK is the offset of the track's path in the program, and that of MESSAGE_REMOVE_TRACK the number of
 * the step that added the track. A step with the message STEP_TIMER starts a timer of the argument's milliseconds
 * that sends the event. The driver starts the video interface, then makes the game's set-up of its sound system. It
 * gives the script's object a handler, reports that the sound plays, and runs the start's case at the next video
 * field. libdtk then plays the tracks from the disc, from the audio interface's interrupt. The game's handler of a
 * track's end sends the track's event to the script's object. Once a frame, the driver runs the cases of those events
 * and of the timers whose time has passed, in that order. The streams play for good. The program's file fails as step
 * 80 to 83, as load_file says. */
__attribute__((noreturn)) static void play_drive_stream(u32 number) {
    volatile struct Params* p = &driver_params;
    ((fn0)p->vi_init)();
    ((fn0)p->audio_init)();
    ((fn3)p->register_system)(p->script_object >> 24, (u32)script_handler, 0);

    char path[32];
    u32 size = 0;
    file_path(path, number, ".dtk");
    const u8* program = (const u8*)load_file(path, &size, 80);
    if (size < PROGRAM_HEADER_SIZE)
        fail(80);
    /* The drive starts the first track while the start's case runs. The player keeps the output from the first step after
     * the status. The case runs a video field later, as the script's cases run on the game's frames. */
    p->status = STATUS_PLAYING;
    ((fn0)p->vi_wait_for_retrace)();
    run_case(program, size, be32(program + 4));

    for (;;) {
        for (u32 i = 0; i < p->frame_retraces; i++) {
            ((fn0)p->vi_wait_for_retrace)();
            for (u32 t = 0; t < timer_count; t++)
                timer_fields[t]++;
        }

        u32 events[PENDING_EVENTS];
        const u32 msr = disable_interrupts();
        const u32 count = pending_count;
        for (u32 e = 0; e < count; e++)
            events[e] = pending_events[e];
        pending_count = 0;
        restore_interrupts(msr);
        for (u32 e = 0; e < count; e++)
            run_case(program, size, events[e]);

        for (u32 t = 0; t < timer_count;) {
            if (timer_fields[t] * FIELD_MS_NUMERATOR < timer_ms[t] * FIELD_MS_DENOMINATOR) {
                t++;
                continue;
            }
            const u32 event = timer_events[t];
            timer_count--;
            timer_events[t] = timer_events[timer_count];
            timer_ms[t] = timer_ms[timer_count];
            timer_fields[t] = timer_fields[timer_count];
            run_case(program, size, event);
        }
    }
}
#endif

#ifdef MUSYX_SONG_CONTROLS
/* The song's alarm (an OSAlarm takes 0x28 bytes), its sequence and its controller settings. */
static u32 control_alarm[10] __attribute__((aligned(8)));
static u32 control_seq;
static const u8* controls;
static u32 controls_left;

/* The alarm's handler. It sets the song's controllers through sndSeqCntrl. The OS runs it with external interrupts
 * off. No audio frame plays between two settings. */
static void set_song_controls(u32 alarm, u32 context) {
    (void)alarm;
    (void)context;
    volatile struct Params* p = &driver_params;
    for (u32 c = 0; c < controls_left; c++) {
        const u8* control = controls + c * WRITE_SIZE;
        const u32 word = be32(control), value = be32(control + 4);
        ((fn4)p->snd_seq_cntrl)(control_seq, (word >> CONTROLLER_CHANNEL_SHIFT) & 0xff, word & 0xff, value & 0xff);
    }
}
#endif

#ifdef MUSYX_UPLOAD
/* The bytes of each chunk that MusyX asks for. Pokémon Channel asks for chunks of that size too. Geist asks for chunks
 * of 0x8000 bytes. The size changes only how long the groups take to load before the sound starts. */
#define UPLOAD_CHUNK 0x20000u

/* The DVDFileInfo of the sample file of the set whose groups the driver pushes, and the buffer for a chunk. */
static u32 samples_info[16] __attribute__((aligned(32)));
static u32 upload_buffer;

/* MusyX's upload callback. MusyX asks for `bytes` from `offset` in the sample file. The driver pushes its groups
 * without samples in memory. Each sample's address is then its offset in the file. The callback reads the bytes into
 * its buffer and returns the buffer. MusyX then queues a copy of the buffer to ARAM. MusyX 2.0 asks for the next chunk
 * without waiting for that copy. The callback waits for MusyX's queue to empty before it reads into the buffer. */
static u32 upload(u32 offset, u32 bytes) {
    volatile struct Params* p = &driver_params;
    ((fn0)p->aram_sync)();
    read_file((u32)samples_info, upload_buffer, (bytes + 31) & ~31u, offset, 50);
    return upload_buffer;
}
#endif

#ifdef MUSYX_STUDIOS
/* Activates studios 1 and 2 as standard studios that aren't masters, and feeds each into studio 0 through the game's
 * input, as the game's set-up does after sndInit. */
static void activate_studios(void) {
    volatile struct Params* p = &driver_params;
    for (u32 s = 0; s < EXTRA_STUDIOS; s++) {
        if (!p->studio_input[s])
            continue;
        ((fn3)p->snd_activate_studio_ex)(s + 1, 0, 0);
        ((fn2)p->snd_add_studio_input)(0, p->studio_input[s]);
    }
}

/* Gives each studio's input the volume of the game's options, as the game does once its options apply: the game
 * removes the input, writes the new volume into its first byte and adds it again. */
static void apply_input_volumes(void) {
    volatile struct Params* p = &driver_params;
    for (u32 s = 0; s < EXTRA_STUDIOS; s++) {
        const u32 input = p->studio_input[s];
        if (!input || *(volatile u8*)input == p->input_volume[s])
            continue;
        ((fn2)p->snd_remove_studio_input)(0, input);
        *(volatile u8*)input = (u8)p->input_volume[s];
        ((fn2)p->snd_add_studio_input)(0, input);
    }
}
#endif

__attribute__((noreturn)) void driver_main(void) {
    volatile struct Params* p = &driver_params;
    if (p->magic != PARAMS_MAGIC || p->version != PARAMS_VERSION)
        fail(1);

    for (u32 i = 0; i < STARTUP_CALLS; i++)
        if (p->startup[i])
            ((fn0)p->startup[i])();

    /* The ARAM, its queue and the audio interface. */
    ((fn2)p->ar_init)(p->aram_blocks, p->aram_block_count);
    ((fn0)p->arq_init)();
    if (p->ai_init)
        ((fn1)p->ai_init)(0);

    /* The arena, then MusyX. */
    heap_next = ((fn0)p->os_get_arena_lo)();
    heap_end = ((fn0)p->os_get_arena_hi)() & ~31u;
    if (p->snd_set_hooks) {
        hooks[0] = (u32)hook_malloc;
        hooks[1] = (u32)hook_free;
        ((fn1)p->snd_set_hooks)((u32)hooks);
    }
    const u32 result = p->init_form == INIT_WITH_STUDIOS
                           ? ((fn6)p->snd_init)(p->voices, p->music, p->sfx, p->studios, p->init_flags, p->aram_size)
                           : ((fn5)p->snd_init)(p->voices, p->music, p->sfx, p->init_flags, p->aram_size);
    if (result != 0)
        fail(2);
#ifdef MUSYX_STUDIOS
    activate_studios();
#endif
    for (u32 i = 0; i < AFTER_INIT_CALLS; i++)
        if (p->after_init[i])
            ((fn0)p->after_init[i])();
#ifdef MUSYX_STUDIOS
    for (u32 c = 0; c < p->volume_call_count && c < VOLUME_CALLS; c++)
        ((fn3)p->snd_volume)(p->volume_calls[c * 3], p->volume_calls[c * 3 + 1], p->volume_calls[c * 3 + 2]);
#endif
    if (p->snd_output_mode)
        ((fn1)p->snd_output_mode)(p->output_mode);
#ifdef MUSYX_STUDIOS
    apply_input_volumes();
#else
    if (p->snd_volume)
        ((fn3)p->snd_volume)(127, 0, 0xff);
#endif

    /* The catalogue and the sound's entry. */
    char path[32];
    u32 size = 0;
    const u8* catalogue = (const u8*)load_file("MusyX/sounds.bin", &size, 10);
    if (size < CATALOGUE_HEADER_SIZE || be32(catalogue) != CATALOGUE_MAGIC || be32(catalogue + 4) != CATALOGUE_VERSION)
        fail(3);
    const u32 sounds = be32(catalogue + 8), sounds_at = be32(catalogue + 12);
    const u32 groups = be32(catalogue + 16), groups_at = be32(catalogue + 20);
    const u32 writes = be32(catalogue + 24), writes_at = be32(catalogue + 28);
    if (p->sound_id >= sounds || sounds_at + sounds * SOUND_SIZE > size || groups_at + groups * GROUP_SIZE > size ||
        writes_at + writes * WRITE_SIZE > size)
        fail(4);
    const u8* sound = catalogue + sounds_at + p->sound_id * SOUND_SIZE;
    const u32 kind = sound[0], volume = sound[1], pan = sound[2], studio = sound[3];
    const u32 id = be16(sound + 4), song_group = be16(sound + 6), song = be16(sound + 8);
    const u32 first_group = be16(sound + 10), group_count = be16(sound + 12);
    const u32 first_write = be16(sound + 14), write_count = be16(sound + 16), control_count = be16(sound + 18);
    if (first_group + group_count > groups || first_write + write_count + control_count > writes)
        fail(5);
#ifdef MUSYX_SONG_CONTROLS
    if (control_count && (kind == KIND_SONG ? !p->snd_seq_cntrl || !p->os_create_alarm || !p->os_set_alarm
                                             : kind != KIND_EFFECT || !p->snd_fx_ctrl || !p->snd_fx_ctrl14))
        fail(5);
#else
    if (control_count && (kind != KIND_EFFECT || !p->snd_fx_ctrl || !p->snd_fx_ctrl14))
        fail(5);
#endif

    /* The sound's words, its volumes, then the aux effects. */
    for (u32 w = 0; w < write_count; w++) {
        const u8* write = catalogue + writes_at + (first_write + w) * WRITE_SIZE;
        *(volatile u32*)be32(write) = be32(write + 4);
    }
    if (p->snd_volume && p->group_volume)
        ((fn3)p->snd_volume)(p->group_volume, 0, p->volume_group);
    if (p->snd_master_volume && (p->master_music || p->master_fx))
        ((fn4)p->snd_master_volume)(p->master_volume, 0, p->master_music, p->master_fx);
    if (p->snd_set_aux_processing_callbacks) {
        /* Tales of Symphonia ignores what the preparation returns. */
        for (u32 a = 0; a < 2; a++)
            if (p->aux_prepare[a])
                ((fn1)p->aux_prepare[a])(p->aux_user[a]);
        ((fn9)p->snd_set_aux_processing_callbacks)(0, p->aux_callback[0], p->aux_user[0], p->aux_midi[0], 0,
                                                   p->aux_callback[1], p->aux_user[1], p->aux_midi[1], 0);
    }

    /* The sound's groups, each from its set of files. A set's number has 16 bits. `loaded` therefore starts as none. */
    u32 loaded = 0xffffffffu, project = 0, pool = 0, sdir = 0, samples = 0;
#ifdef MUSYX_UPLOAD
    upload_buffer = heap_alloc(UPLOAD_CHUNK);
    if (!upload_buffer)
        fail(51);
    ((fn2)p->snd_set_upload_callback)((u32)upload, UPLOAD_CHUNK);
#endif
    for (u32 g = 0; g < group_count; g++) {
        const u8* group = catalogue + groups_at + (first_group + g) * GROUP_SIZE;
        const u32 group_id = be16(group), set = be16(group + 2);
        if (set != loaded) {
            u32 unused;
            file_path(path, set, ".proj");
            project = load_file(path, &unused, 20);
            file_path(path, set, ".pool");
            pool = load_file(path, &unused, 30);
            file_path(path, set, ".sdir");
            sdir = load_file(path, &unused, 40);
            file_path(path, set, ".samp");
#ifdef MUSYX_UPLOAD
            /* The sample file stays open while the set's groups are pushed. */
            if (loaded != 0xffffffffu)
                ((fn1)p->dvd_close)((u32)samples_info);
            if (!((fn2)p->dvd_open)((u32)path, (u32)samples_info))
                fail(50);
#else
            samples = load_file(path, &unused, 50);
#endif
            loaded = set;
        }
        if (!((fn5)p->snd_push_group)(project, group_id, samples, sdir, pool))
            fail(6);
    }
#ifdef MUSYX_UPLOAD
    /* The last chunk reaches ARAM before the sound starts. */
    ((fn0)p->aram_sync)();
    if (loaded != 0xffffffffu)
        ((fn1)p->dvd_close)((u32)samples_info);
#endif

    /* The sound. */
    if (kind == KIND_SONG) {
        if (song == NO_SONG)
            fail(7);
        file_path(path, song, ".sng");
        const u32 arr = load_file(path, &size, 60);
        const u32 fade = p->song_fade_in;
        if (fade)
            fade_in_para[0] = PLAYPARA_VOLUME;
        const u32 para = fade ? (u32)fade_in_para : 0;
        const u32 seq = p->seq_play_form == SEQ_PLAY_WITH_STUDIO
                            ? ((fn5)p->snd_seq_play)(song_group, id, arr, para, studio)
                            : ((fn4)p->snd_seq_play)(song_group, id, arr, para);
        if (seq == INVALID_ID)
            fail(8);
        if (fade)
            ((fn4)p->snd_seq_volume)(volume == DEFAULT_VOLUME ? FULL_VOLUME : volume, fade, seq, 0);
        else if (volume != DEFAULT_VOLUME)
            ((fn4)p->snd_seq_volume)(volume, 0, seq, 0);
#ifdef MUSYX_SONG_CONTROLS
        /* The song's first events can set its controllers. The alarm comes after them. */
        if (control_count) {
            control_seq = seq;
            controls = catalogue + writes_at + (first_write + write_count) * WRITE_SIZE;
            controls_left = control_count;
            ((fn1)p->os_create_alarm)((u32)control_alarm);
            /* OSTime is 64 bits wide. It takes r5 and r6, and the handler r7. */
            ((fn5)p->os_set_alarm)((u32)control_alarm, 0, 0, p->song_control_delay, (u32)set_song_controls);
        }
#endif
    } else if (kind == KIND_EFFECT) {
        /* No audio frame runs between the effect's start and its controllers' settings. */
        const u32 msr = disable_interrupts();
        const u32 handle = ((fn4)p->snd_fx_start_ex)(id, volume, pan, studio);
        if (handle == INVALID_ID) {
            restore_interrupts(msr);
            fail(9);
        }
        for (u32 c = 0; c < control_count; c++) {
            const u8* control = catalogue + writes_at + (first_write + write_count + c) * WRITE_SIZE;
            const u32 controller = be32(control), value = be32(control + 4);
            if (controller & CONTROLLER_14_BIT)
                ((fn3)p->snd_fx_ctrl14)(handle, controller & 0xff, value);
            else
                ((fn3)p->snd_fx_ctrl)(handle, controller & 0xff, value);
        }
        restore_interrupts(msr);
#ifdef MUSYX_LEVEL_STREAMS
    } else if (kind == KIND_STREAM) {
        /* The stream's ID takes the halves of the song's group and of MusyX's ID. Its song is its table's file. */
        if (song == NO_SONG)
            fail(7);
        play_stream(song_group << 16 | id, song);
#endif
#ifdef MUSYX_DRIVE_STREAMS
    } else if (kind == KIND_DRIVE_STREAM) {
        /* Its song is its program's file. */
        if (song == NO_SONG)
            fail(7);
        play_drive_stream(song);
#endif
    } else {
        fail(7);
    }
    p->status = STATUS_PLAYING;

    sleep_forever();
}

__attribute__((naked, section(".text.entry"))) void driver_entry(void) {
    __asm__ volatile("b driver_main");
}
