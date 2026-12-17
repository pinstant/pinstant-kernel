/*
 * pin_abi.h - the Pinstant kernel ABI: the ONLY interface between a game
 * (game.elf, which carries its own copy of the SDK runtime) and the console
 * kernel. Canonical copy: PinstantSDK/include/pinstant/pin_abi.h. The kernel
 * (Pi400ConsoleProject) includes a verbatim copy.
 *
 * Copyright (c) 2026 The Pinstant SDK authors
 * SPDX-License-Identifier: MIT
 * Games may use any licence (docs/publishing.md).
 *
 * ---------------------------------------------------------------------------
 * VERSIONING RULES (PLATFORM_PLAN.md section 6a) - read before editing
 * ---------------------------------------------------------------------------
 *  - PIN_ABI_MAJOR identifies an incompatible generation. The kernel keeps
 *    EVERY released major working forever (old tables stay; a new major
 *    gets a shim if needed).
 *  - Within a major the function table is APPEND-ONLY. Never reorder,
 *    remove, or change the signature/semantics of an existing entry, and
 *    never change the size or layout of an existing struct. New fields go
 *    into new structs (or the reserved tail of a struct marked so).
 *  - Each appended batch bumps PIN_ABI_MINOR. A game checks that the kernel
 *    table is big enough before calling a newer entry: PIN_ABI_HAS(api, fn).
 *  - A game declares the major it was built for twice: in the ELF note
 *    (so the loader can refuse it before running it) and at run time
 *    (pin_boot.get_abi(major, min_size)).
 *  - All structs use fixed-size types, natural alignment, explicit padding;
 *    sizes are asserted at the bottom of this file. LP64, little-endian,
 *    AAPCS64 calls.
 *
 * ABI v1 status: DRAFT (1.0-rc6: rc2 + engines/overlay (rc3) + gamepads/audio rules (rc4)
 * + system-drive root and remote tools (rc5) + Wi-Fi net_info fields and
 * sys_open_page (rc6) + suspend to disk, "app" type, LOCAL root, sys_random,
 * storage management, input_last_device and screensavers (rc7)). It is frozen once Quake runs as a
 *
 * KERNEL COPY (agent E): the rc7 struct layout (98 entries), plus the
 * layout-neutral constants and fields of the merged SDK rc8 header
 * (pin_pad_state.source, PIN_PERM_INPUT_INJECT, PIN_DEV_SOURCE_*,
 * PIN_EV_MOUSE_WHEEL). Entries 98..111 (rc8 microapps/toasts 98..103,
 * virtual input 104..107, app lifecycle 108..111) follow the struct as
 * ext[] in abi.c, guest.c and bgsched.c (bgsched.h ABI_EXT_*).
 * package through the kernel loader; after that only appends are allowed.
 *
 * ---------------------------------------------------------------------------
 * PROGRAM MODEL
 * ---------------------------------------------------------------------------
 *  - game.elf: AArch64 ELF64, ET_DYN static PIE (linked at 0 by the SDK's
 *    ldscripts/pinstant.ld), no PT_INTERP, no DT_NEEDED. Only
 *    R_AARCH64_RELATIVE dynamic relocations. One PT_NOTE carries a
 *    "Pinstant" note (struct pin_elf_note) with the ABI major.
 *  - Loader: maps PT_LOAD segments at a 2 MB aligned base in the game
 *    region, zero-fills memsz > filesz, applies R_AARCH64_RELATIVE
 *    (*(u64*)(base+r_offset) = base + r_addend), cleans D-cache / invalidates
 *    I-cache, then calls e_entry as
 *        void _pin_start(const struct pin_boot *boot);
 *    on a kernel stack of at least 64 KB, with FP/SIMD enabled, MMU and
 *    caches on, IRQs masked as for the kernel's main loop. The SDK crt0
 *    switches to the game's own stack immediately.
 *  - One game runs at a time, at the kernel's exception level (v1: EL2, no
 *    isolation). A game must still only use this ABI: later kernels may run
 *    games at EL0/EL1 and enforce it.
 *  - The game ends by calling sys_exit() (crt0 does it when pin_main
 *    returns). The kernel then resets the GPU/display/input state it owns,
 *    frees the game region and redraws the dashboard - no reboot.
 *  - The game image + heap lie inside one 4 GB window (and in practice
 *    within 2 GB of each other: old code that stores pointer differences in
 *    32-bit ints keeps working).
 *
 * Errors: functions returning int/int64 return >= 0 on success and a
 * negative PIN_E_* code on failure, unless documented otherwise.
 */
#ifndef PINSTANT_PIN_ABI_H
#define PINSTANT_PIN_ABI_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIN_ABI_MAJOR 1
#define PIN_ABI_MINOR 0          /* number of append batches in this major */

/* ------------------------------------------------------------------ errors */
#define PIN_OK            0
#define PIN_E_INVAL      (-1)    /* bad argument */
#define PIN_E_NOSYS      (-2)    /* not implemented by this kernel (yet) */
#define PIN_E_NOMEM      (-3)    /* out of memory (heap, GPU pool, handles) */
#define PIN_E_NOENT      (-4)    /* no such file/directory/object */
#define PIN_E_EXIST      (-5)    /* already exists (PIN_O_EXCL, mkdir) */
#define PIN_E_ACCES      (-6)    /* not allowed (write to the game dir, path escapes the sandbox) */
#define PIN_E_IO         (-7)    /* I/O error (card) */
#define PIN_E_NOSPC      (-8)    /* card full / save quota exceeded */
#define PIN_E_BADF       (-9)    /* bad file/BO handle */
#define PIN_E_TIMEDOUT   (-10)   /* wait timed out */
#define PIN_E_BUSY       (-11)   /* resource busy (BO still used by the GPU) */
#define PIN_E_GPU_HUNG   (-12)   /* a GPU job faulted or hung; GPU was reset */
#define PIN_E_NOTDIR     (-13)
#define PIN_E_ISDIR      (-14)
#define PIN_E_NAMETOOLONG (-15)
#define PIN_E_GONE       (-16)   /* the card was removed: save what you can, then exit */
#define PIN_E_AGAIN      (-17)   /* try again later (queue full) */
#define PIN_E_NOTCONN    (-18)   /* network down / no address yet */
#define PIN_E_REFUSED    (-19)   /* connection refused */
#define PIN_E_RESET      (-20)   /* connection reset / aborted */
#define PIN_E_EOF        (-21)   /* peer closed and all data was read */
#define PIN_E_NOTFOUND   (-22)   /* name did not resolve */
#define PIN_E_NOTSUP     (-23)   /* rc9 */
#define PIN_E_NOSUSPEND  (-24)   /* rc9 */
#define PIN_E_MUSIC_OWNED (-25)  /* reserved (audio v2) */
/* rc9 layout-neutral additions (agent E; SDK pin_abi.h has the text):
 * entries 112..115 pointer_* (pointer.h), 116..119 vdec_*, 120..122 net_udp_*. */
#define PIN_FMT_NV12_SAND128 6
#define PIN_PLANE_BT709      (1u << 0)
#define PIN_PLANE_FULL_RANGE (1u << 1)
#define PIN_PLANE_SAND_CODED_ROWS (1u << 2) /* SAND only: _pad = coded luma rows, aligned8; src_h remains visible crop */
#define PIN_VDEC_HEVC 1
#define PIN_VDEC_REG_ADDR (1u << 0)
#define PIN_VDEC_REG_LEN  (1u << 1)
struct pin_vdec_reloc { uint32_t cmd_index, bo_handle, bo_offset, _pad; };
struct pin_vdec_reg { uint32_t offset, flags, bo_handle, _pad; uint64_t value; };
struct pin_vdec_job {
    uint32_t size, n_cmds;
    uint64_t cmds, relocs;
    uint32_t n_relocs, n_regs;
    uint64_t regs;
    uint32_t pic_height_ctbs, timeout_us;
};
_Static_assert(sizeof(struct pin_vdec_job) == 48 && sizeof(struct pin_vdec_reg) == 24 &&
               sizeof(struct pin_vdec_reloc) == 16, "rc9 vdec structs");
/* rc10 (agent E): entries 123..126 aac_open/decode/reset/close (aacdec.c, faad2). */
#define PIN_AAC_FMT_F32       0u
#define PIN_AAC_FMT_S16       1u
#define PIN_AAC_MAX_ASC       64u
#define PIN_AAC_MAX_PACKET    8192u
#define PIN_AAC_MAX_SAMPLES   2048u
#define PIN_AAC_MAX_PCM_BYTES (PIN_AAC_MAX_SAMPLES * 2u * 4u)
#define PIN_AAC_MAX_DECODERS  4
struct pin_aac_info {
    uint32_t sample_rate;
    uint8_t  channels, object_type, sbr, ps;
    uint32_t frame_samples, _reserved;
};
struct pin_aac_frame {
    uint32_t samples, sample_rate;
    uint8_t  channels, error, sbr, ps;
    uint32_t _reserved;
};
_Static_assert(sizeof(struct pin_aac_info) == 16 && sizeof(struct pin_aac_frame) == 16, "rc10 aac structs");
/* rc11 (agent H, docs/audio-streams.md): entries 127..140, the OS mixer's
 * sounds, voices and streams (MonoGame-style; audio.c). Audio memory is
 * yours: rings and sounds live in your program's memory (they count against
 * it and are part of a suspend image); the kernel reads them while they
 * play. Keep them alive and unchanged until audio_voice_destroy /
 * audio_sound_free (or exit). PIN_E_INVAL if a pointer is outside the
 * program, or for a stale handle.
 *   127 pin_sound_t audio_sound_load(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f)
 *   128 pin_sound_t audio_sound_load_file(const char *path, uint32_t flags)   WAV/Vorbis GAME asset; flags0
 *   129 int         audio_sound_free(pin_sound_t s)             its voices stop
 *   130 pin_voice_t audio_play(pin_sound_t s, const struct pin_voice_cfg *c)   NULL c = defaults
 *   131 pin_voice_t audio_stream_create(const struct pin_stream_cfg *c)
 *   132 int64_t     audio_stream_write(pin_voice_t v, const void *data, uint32_t bytes)  -> bytes copied
 *   133 int64_t     audio_stream_queued(pin_voice_t v)          bytes not yet mixed
 *   134 int         audio_stream_end(pin_voice_t v)             play out what is queued, then DRAINED
 *   135 int         audio_stream_flush(pin_voice_t v)           drop what is queued
 *   136 pin_voice_t audio_stream_play_buffer(const void *data, uint32_t bytes,
 *                       const struct pin_audio_fmt *f, const struct pin_voice_cfg *c)  data = the ring
 *   137 int         audio_voice_ctl(pin_voice_t v, uint32_t op, int32_t value, uint32_t ramp_ms)
 *   138 int         audio_voice_state(pin_voice_t v, struct pin_voice_state *out)
 *   139 int         audio_voice_destroy(pin_voice_t v)
 *   140 int         audio_stream_mark(pin_voice_t v, uint32_t kind, uint32_t id)   PIN_MARK_* at what is written so far */
typedef int32_t pin_sound_t;
typedef int32_t pin_voice_t;
#define PIN_AUDIO_F32 2           /* interleaved float, -1..1 */
#define PIN_AUDIO_U8  3           /* interleaved unsigned 8-bit (128 = 0) */
/* rc11 (stage 5): encoded streams, decoded by the OS (pin_stream_cfg.fmt.format; rate and
   channels 0 = from the stream; ring_bytes, audio_stream_queued and NEED count compressed bytes) */
#define PIN_AUDIO_ENC_MP3    16   /* MP3 (gapless with a LAME / Xing tag) */
#define PIN_AUDIO_ENC_FLAC   17
#define PIN_AUDIO_ENC_AAC    18   /* AAC in ADTS frames */
#define PIN_AUDIO_ENC_VORBIS 19   /* Ogg Vorbis */
#define PIN_AUDIO_ENC_OPUS   20   /* Ogg Opus, mono/stereo mapping family0, 48kHz output */
/* audio_stream_mark kinds: PIN_EV_AUDIO_MARK (value = id) when the audio there is played */
#define PIN_MARK_TRACK 1          /* a track boundary: an encoded stream's decoder starts afresh there (gapless) */
#define PIN_MARK_EVENT 2          /* only the event */
struct pin_audio_fmt {
    uint32_t rate;                /* 4000..192000 Hz (resampled to 48 kHz) */
    uint16_t channels;            /* 1 or 2 */
    uint16_t format;              /* PIN_AUDIO_S16 / _F32 / _U8 */
    uint32_t _pad[2];
};
#define PIN_VOICE_PAUSED    (1u << 0)     /* create without starting (audio_voice_ctl PLAY) */
#define PIN_VOICE_LOOP      (1u << 1)     /* sounds: loop loop_start..loop_end */
#define PIN_VOICE_HQ        (1u << 2)     /* windowed sinc; also default when rate !=48kHz */
#define PIN_VOICE_EVENTS    (1u << 3)     /* sounds: PIN_EV_AUDIO_DRAINED when it ends */
#define PIN_VOICE_GROUP_SHIFT 8           /* bits 8..9: */
#define PIN_VOICE_GROUP_SFX   (0u << 8)
#define PIN_VOICE_GROUP_MUSIC (1u << 8)
#define PIN_VOICE_GROUP_VOICE (2u << 8)
#define PIN_VOICE_GROUP_UI    (3u << 8)
#define PIN_AUDIO_GROUP_SFX 0
#define PIN_AUDIO_GROUP_MUSIC 1
#define PIN_AUDIO_GROUP_VOICE 2
#define PIN_AUDIO_GROUP_UI 3
#define PIN_AUDIO_GROUP_VOLUME 1
#define PIN_AUDIO_GROUP_PAUSE 2
#define PIN_AUDIO_GROUP_DUCK 3
#define PIN_AUDIO_EFFECT_NONE 0
#define PIN_AUDIO_EFFECT_ECHO 1
#define PIN_STREAM_RESUME   (1u << 20)    /* on run-out: wait silent and re-prime to start_ms (no stop) */
#define PIN_STREAM_FOLLOW   (1u << 21)    /* speed follows the fill level by up to 0.3 % (producers paced by video) */
struct pin_voice_cfg {            /* all-zero = defaults */
    uint32_t size;                /* sizeof(struct pin_voice_cfg) */
    uint32_t flags;               /* PIN_VOICE_* */
    int32_t  volume;              /* 1..65536 = up to 1.0; 0 = 1.0 */
    int32_t  pan;                 /* -32768 (left) .. 32767 (right) */
    uint32_t pitch;               /* 16.16 rate factor, 0 = 1.0 (0.25 .. 4.0) */
    uint32_t loop_start, loop_end;    /* frames; loop_end 0 = the whole sound */
    uint32_t fade_in_ms;
    uint32_t effect;              /* PIN_AUDIO_EFFECT_NONE / _ECHO (bounded250ms preset) */
    uint32_t _pad[3];
};
struct pin_stream_cfg {
    uint32_t size;                /* sizeof(struct pin_stream_cfg) */
    struct pin_audio_fmt fmt;
    uint32_t ring_bytes;          /* the ring's size (whole frames used), 1 KB .. 64 MB */
    uint32_t low_water_ms;        /* PIN_EV_AUDIO_NEED when queued audio falls below this (0 = never) */
    uint32_t start_ms;            /* starts playing once this much is queued (0 = low_water_ms) */
    uint32_t flags;               /* PIN_STREAM_* and PIN_VOICE_PAUSED */
    uint32_t _pad0;
    uint64_t ring;                /* your memory, ring_bytes long, 16-byte aligned */
    struct pin_voice_cfg voice;   /* volume / pan / pitch / group */
};
#define PIN_VSTATE_STOPPED  0
#define PIN_VSTATE_STARTING 1     /* a stream filling up to start_ms */
#define PIN_VSTATE_PLAYING  2
#define PIN_VSTATE_PAUSED   3
#define PIN_VSTATE_DRAINED  4     /* a stream that ran out or was ended and played out */
struct pin_voice_state {
    uint32_t state;               /* PIN_VSTATE_* */
    uint32_t queued_bytes;
    uint64_t frames_played;       /* source frames mixed */
    uint32_t underruns;           /* run-outs (streams) */
    uint32_t low_water_ms;
    uint32_t marks_played;        /* markers played so far (PIN_EV_AUDIO_MARK without events: background ticks) */
    uint32_t last_mark;           /* the id of the last one played */
};
#define PIN_VOICE_OP_PLAY   1     /* start / restart (a stopped or drained stream: from what is queued) */
#define PIN_VOICE_OP_PAUSE  2
#define PIN_VOICE_OP_RESUME 3
#define PIN_VOICE_OP_STOP   4     /* fade; a sound's voice ends, a stream drops its queue */
#define PIN_VOICE_OP_VOLUME 5     /* value 0..65536 */
#define PIN_VOICE_OP_PAN    6     /* value -32768..32767 */
#define PIN_VOICE_OP_PITCH  7     /* value 16.16 */
#define PIN_VOICE_OP_LOOP   8     /* value 0 / 1 */
#define PIN_VOICE_OP_EFFECT_PARAM 9   /* later */
_Static_assert(sizeof(struct pin_audio_fmt) == 16 && sizeof(struct pin_voice_cfg) == 48 &&
               sizeof(struct pin_stream_cfg) == 96 && sizeof(struct pin_voice_state) == 32, "rc11 audio structs");

/* rc18 (MUSIC-VIZ-PLAN.md 2.2): what is playing, for music visualisers. Entry 151:
 *   int audio_viz_read(struct pin_audio_viz *out)   any program; set out->size first
 * The newest 2048 played frames (the final mix, master volume undone), as Shadertoy's music
 * texture: fft[] = the first 512 bins of a 2048-point FFT at 48 kHz (0..12 kHz, 23.4 Hz each),
 * smoothed 0.8 per 60 Hz frame, -100..-30 dB mapped to 0..255 (WebAudio getByteFrequencyData);
 * wave[] = the newest 512 samples, 128 = silence. The FFT runs on the caller's core (about
 * 0.1 ms); the mixer only copies frames while someone has read within the last second.
 * Returns 0, PIN_E_INVAL (out / size). With nothing playing: zeros and PIN_AUDIO_VIZ_SILENT. */
#define PIN_AUDIO_VIZ_PLAYING 1u  /* the active media session is PLAYING */
#define PIN_AUDIO_VIZ_SILENT  2u  /* the analysed frames are silent (under -60 dBFS) */
#define PIN_AUDIO_VIZ_STALE   4u  /* nothing new since your last call (no audio hardware, or a stall) */
#define PIN_AUDIO_VIZ_BINS 512
struct pin_audio_viz {
    uint32_t size;                /* in: sizeof(struct pin_audio_viz) */
    uint32_t seq;                 /* changes as audio is played (frames / 256) */
    uint32_t flags;               /* PIN_AUDIO_VIZ_* */
    uint32_t media_state;         /* PIN_MEDIA_* of the active session (STOPPED: none) */
    uint64_t position_ms;         /* the active session's position (for iChannelTime), 0 = none */
    uint32_t rate;                /* 48000: the rate the bins are for */
    float    level;               /* RMS 0..1 of the analysed frames */
    uint8_t  fft[PIN_AUDIO_VIZ_BINS];
    uint8_t  wave[PIN_AUDIO_VIZ_BINS];
    uint32_t _reserved[4];
};
_Static_assert(sizeof(struct pin_audio_viz) == 1072, "rc18 audio viz struct");

/* rc12 proposal (agent H, docs/media-session.md): the OS media session ("Now Playing").
 * One app at a time is the active player; the mini-dash shows its card and sends it
 * commands. Entries (numbers: 🟧E):
 *   141 int media_session_update(const struct pin_media_info *info)   create / update yours; STOPPED ends it
 *   142 int media_session_end(void)
 *   143 int media_session_get(uint32_t which, struct pin_media_status *out)   PIN_MEDIA_ACTIVE / _OWN_APP
 *   144 int media_command(uint32_t cmd, int64_t arg, const void *data, uint32_t len)
 *           to the active session; PIN_MEDIA_CMD_CUSTOM to your own app (its other instance)
 *   145 int media_command_take(struct pin_media_cmd *out, void *data, uint32_t cap)   1 = one, 0 = none */
#define PIN_EV_MEDIA_COMMAND  54  /* rc12: a media command is waiting (value = cmd): media_command_take */
#define PIN_EV_MEDIA_CHANGED  55  /* rc12: the active session changed (value = its serial) */
#define PIN_MEDIA_STOPPED   0
#define PIN_MEDIA_PLAYING   1
#define PIN_MEDIA_PAUSED    2
#define PIN_MEDIA_BUFFERING 3
#define PIN_MEDIA_CAN_PAUSE  (1u << 0)
#define PIN_MEDIA_CAN_NEXT   (1u << 1)
#define PIN_MEDIA_CAN_PREV   (1u << 2)
#define PIN_MEDIA_CAN_SEEK   (1u << 3)
#define PIN_MEDIA_CAN_VOLUME (1u << 4) /* set by OS on status, no player implementation */
#define PIN_MEDIA_F_ART_CLEAR (1u << 0)
#define PIN_MEDIA_ACTIVE   0
#define PIN_MEDIA_OWN_APP  1
#define PIN_MEDIA_CMD_PLAY    1
#define PIN_MEDIA_CMD_PAUSE   2
#define PIN_MEDIA_CMD_TOGGLE  3
#define PIN_MEDIA_CMD_NEXT    4
#define PIN_MEDIA_CMD_PREV    5
#define PIN_MEDIA_CMD_SEEK    6   /* arg = position in ms */
#define PIN_MEDIA_CMD_STOP    7
#define PIN_MEDIA_CMD_VOLUME  8   /* shared mixer gain 0..65536, handled by OS */
#define PIN_MEDIA_CMD_CUSTOM 16   /* data: up to PIN_MEDIA_DATA_MAX bytes, app-defined */
#define PIN_MEDIA_DATA_MAX 1024
#define PIN_MEDIA_CUSTOM_MAX PIN_MEDIA_DATA_MAX   /* the SDK's name */
#define PIN_MEDIA_SRC_OS  0       /* the mini-dash / a shell */
#define PIN_MEDIA_SRC_APP 1       /* the app's own other instance */
#define PIN_MEDIA_SRC_KEY 2       /* a media key or the pad shortcut */
#define PIN_MEDIA_ART_MAX 128     /* art is at most 128 x 128 ARGB */
struct pin_media_info {
    uint32_t size;                /* sizeof(struct pin_media_info) */
    uint32_t state;               /* PIN_MEDIA_* (STOPPED ends the session) */
    uint32_t caps;                /* PIN_MEDIA_CAN_* */
    uint32_t flags;               /* PIN_MEDIA_F_* */
    char     title[128], artist[64], album[64];   /* UTF-8 */
    uint64_t duration_ms;         /* 0 = unknown */
    uint64_t position_ms;         /* as of this call; the OS advances it while PLAYING */
    int32_t  volume;              /* reserved on update, ignored by OS */
    uint32_t queue_pos, queue_len;    /* 1-based; 0 = no queue */
    uint32_t art_w, art_h;
    uint32_t _pad;
    const uint32_t *art;          /* ARGB art_w x art_h (<= 128), copied; NULL = keep the last */
};
struct pin_media_status {
    uint32_t size;                /* sizeof(struct pin_media_status) */
    uint32_t state, caps;
    uint32_t serial;              /* changes whenever anything below changes */
    char     app_id[72];          /* the player */
    char     title[128], artist[64], album[64];
    uint64_t duration_ms;
    uint64_t position_ms;         /* extrapolated to now while PLAYING */
    int32_t  volume;              /* shared OS Media gain 0..65536 */
    uint32_t queue_pos, queue_len;
    uint32_t art_serial;          /* changes when the art changes */
    uint32_t *art_out;            /* in: where to copy the art (or NULL) */
    uint32_t art_cap;             /* in: art_out's size in pixels */
    uint32_t art_w, art_h;        /* out: 0 x 0 = no art (or art_out too small: sizes still set) */
    uint32_t _pad;
};
struct pin_media_cmd {
    uint32_t cmd;                 /* PIN_MEDIA_CMD_* */
    uint32_t len;                 /* bytes of data (CUSTOM) copied to the caller's buffer */
    uint32_t source;              /* PIN_MEDIA_SRC_* */
    uint32_t _pad;
    int64_t  arg;
};
_Static_assert(sizeof(struct pin_media_info) == 320 && sizeof(struct pin_media_status) == 400 &&
               sizeof(struct pin_media_cmd) == 24, "rc12 media structs");

/* ------------------------------------------------------------- ELF note */
/* Put in section ".note.pinstant" (the SDK's crt0 does this). */
#define PIN_NOTE_NAME   "Pinstant"   /* namesz = 9 incl. NUL, padded to 12 */
#define PIN_NOTE_TYPE_ABI 1
struct pin_elf_note_desc {
    uint32_t abi_major;           /* PIN_ABI_MAJOR the game was built for */
    uint32_t abi_min_size;        /* sizeof(struct pin_abi) the game needs */
    uint32_t stack_size;          /* bytes of stack the game reserves itself (info) */
    uint32_t flags;               /* 0 */
    char     sdk_version[16];     /* "1.0.0", NUL-padded (info) */
};

/* -------------------------------------------------------------- boot */
#define PIN_BOOT_MAGIC 0x544F4F42u   /* "BOOT" */
struct pin_abi;
struct pin_boot {
    uint32_t magic;               /* PIN_BOOT_MAGIC */
    uint32_t size;                /* sizeof(struct pin_boot) as the kernel knows it */
    uint32_t abi_major_min;       /* oldest ABI major this kernel serves */
    uint32_t abi_major_max;       /* newest ABI major this kernel serves */
    /* Returns the kernel's function table for `major` if it serves it and
     * the table is at least `min_size` bytes, else NULL. The returned table
     * stays valid until sys_exit. Calling it again is allowed. */
    const struct pin_abi *(*get_abi)(uint32_t major, uint32_t min_size);
    int32_t  argc;                /* argv[0] = game id; rest from the launcher */
    uint32_t _pad0;
    char   **argv;                /* NULL-terminated, lives in kernel memory, read-only */
    const char *game_id;          /* manifest id, e.g. "com.idsoftware.quake" */
    uint32_t game_version;        /* manifest "version" */
    uint32_t app_type;            /* PIN_APP_* */
    uint32_t launch_reason;       /* PIN_LAUNCH_* */
    int32_t  last_exit_code;      /* shells: exit code of last_app_id (PIN_LAUNCH_APP_EXITED) */
    const char *last_app_id;      /* shells: the app that just ended, else NULL */
    uint64_t permissions;         /* PIN_PERM_* granted (from the manifest, approved) */
    /* rc3: engines (6d). Non-NULL when app_type == PIN_APP_ENGINE and the
     * engine was started to run a game; NULL otherwise (e.g. an engine
     * opened on its own: show a short "this is an engine" screen or its
     * settings). game_id/game_version above are the ENGINE's. */
    const struct pin_engine_launch *engine;
    uint64_t _reserved[5];        /* zero */
};
#define PIN_APP_GAME  0
#define PIN_APP_SHELL 1
#define PIN_APP_ENGINE 2          /* rc3: manifest "type": "engine" (6d) */
#define PIN_APP_APP    3          /* rc7: manifest "type": "app": a program that is not a
                                     game (e.g. a streaming client). Installed, launched,
                                     suspended and stored like a game; listed under Apps,
                                     not Games. May request the "net" permission (games
                                     get no permissions; shells get what they ask for). */
#define PIN_LAUNCH_NORMAL      0  /* started from the shell / at boot */
#define PIN_LAUNCH_APP_EXITED  1  /* shell relaunched after app_launch()ed app ended */
#define PIN_LAUNCH_APP_CRASHED 2  /* ... it ended by a fault/timeout (last_exit_code < 0) */
#define PIN_LAUNCH_RECOVERY    3  /* built-in shell forced (Esc at boot / repeated crashes) */
#define PIN_LAUNCH_APP_SUSPENDED 4 /* shell started while last_app_id stays suspended in RAM */
#define PIN_LAUNCH_RESUME      5  /* rc7: started to continue a state-tier suspend (PIN_SUSPEND_STATE):
                                     read your state with suspend_read, then carry on */
#define PIN_LAUNCH_SCREENSAVER 6  /* rc7: a screensaver (manifest "type": "app", "category":
                                     "Screen savers") started over the idle dashboard. argv[1] =
                                     "tz=<IANA zone> store=<store URL> [preview=1]". The kernel ends
                                     it on the first key, button or stick movement WITHOUT an event
                                     (no QUIT_REQUEST, no grace time): keep nothing you can't lose.
                                     No sound, no mini-dash, no suspend; "net" only if asked for.
                                     docs: Pi400ConsoleProject docs/screensavers.md */

/* Engines (PLATFORM_PLAN.md 6d, rc3). An engine is a native program that
 * runs games of some format ("nes", "doom-wad"...). When the player starts
 * an engine-run game, the kernel starts the default engine for the game's
 * requires.format with pin_boot.engine pointing at this (kernel memory,
 * read-only, valid until sys_exit). Folders, through the normal fs calls:
 *   PIN_ROOT_GAME        the GAME's folder /pinstant/games/<game>/   read-only
 *   PIN_ROOT_SAVE        the GAME's save folder /pinstant/saves/<game>/ read-write
 *                        (battery saves, save states, per-game settings;
 *                        synced per game exactly as for native games, 8)
 *   PIN_ROOT_ENGINE      the engine's own folder /pinstant/games/<engine>/ ro
 *   PIN_ROOT_ENGINE_SAVE engine-wide settings /pinstant/saves/<engine>/ rw
 * Without a game (engine == NULL) GAME/SAVE are the engine's own folders.
 */
struct pin_engine_launch {
    uint32_t size;                /* sizeof(struct pin_engine_launch) as the kernel knows it */
    uint32_t format_api;          /* provides[].format_api of the engine for this format */
    const char *format;           /* "nes", "doom-wad" ([a-z0-9-]{1,32}) */
    const char *game_id;          /* the game's manifest id */
    uint32_t game_version;        /* the game's manifest "version" */
    uint32_t content_count;       /* entries in content[] (>= 1) */
    const char *const *content;   /* manifest "content": paths relative to PIN_ROOT_GAME,
                                     main file first */
    const char *manifest_json;    /* the game's manifest.json, NUL-terminated */
    uint32_t manifest_len;        /* bytes, without the NUL */
    uint32_t flags;               /* 0 */
    uint64_t _reserved[4];        /* zero */
};

/* ------------------------------------------------------------ sys */
#define PIN_LOG_DEBUG 0
#define PIN_LOG_INFO  1
#define PIN_LOG_WARN  2
#define PIN_LOG_ERROR 3

struct pin_sys_info {
    uint32_t size;                /* in: sizeof(struct pin_sys_info); out: bytes filled */
    uint32_t abi_major, abi_minor;
    uint32_t cpu_count;           /* cores the game may use (v1: 1) */
    uint64_t cpu_hz;              /* nominal clock */
    uint64_t ram_bytes;           /* physical RAM */
    char     board[32];           /* "Raspberry Pi 400" */
    char     kernel_version[32];  /* "pinstant 0.4.0" */
    char     language[8];         /* UI language, BCP-47 ("en-GB"), "" unknown */
    uint32_t flags;               /* PIN_SYS_ONLINE ... */
    uint32_t _pad;
    uint64_t _reserved[4];
    /* OS 7.2 (kernel docs/performance.md): clocks, temperature and the clock
     * governor. Filled only when the caller's size covers them (size in/out),
     * so a caller built against the shorter struct is unaffected. */
    uint32_t arm_mhz, v3d_mhz;    /* clocks now (firmware get_clock_rate); 0 = not known (V3D off) */
    int32_t  temp_mc;             /* SoC temperature, milli-degrees C; 0 = not known */
    uint32_t throttled;           /* firmware get_throttled bits (0 under-voltage, 1 capped, 2 throttled, 3 soft limit; +16 since boot) */
    uint32_t gov_mode;            /* PIN_PERF_GOV_* */
    uint32_t gov_state;           /* PIN_PERF_ST_* */
    uint32_t arm_target_mhz, v3d_target_mhz;     /* what the governor asks for now */
    uint32_t arm_min_mhz, arm_max_mhz;           /* the governor's range */
    uint32_t v3d_min_mhz, v3d_max_mhz;
    uint32_t arm_ceiling_mhz, v3d_ceiling_mhz;   /* the ceilings this boot runs with (firmware max) */
    uint32_t over_voltage;
    int32_t  cpu_pct, gpu_pct;    /* load the governor sees: busiest core, V3D; -1 = not known */
    uint32_t perf_flags;          /* PIN_PERF_F_* */
};
#define PIN_SYS_INFO_PERF_SIZE 216   /* sizeof(struct pin_sys_info) with the fields above */
#define PIN_PERF_GOV_OFF      0      /* firmware throttle only */
#define PIN_PERF_GOV_PROTECT  1      /* back off when hot or throttled (default) */
#define PIN_PERF_GOV_OPTIMAL  2      /* Protection + lower clocks while idle */
#define PIN_PERF_ST_OFF 0
#define PIN_PERF_ST_MAX 1
#define PIN_PERF_ST_IDLE 2
#define PIN_PERF_ST_RECOVER 3
#define PIN_PERF_ST_WARM 4
#define PIN_PERF_ST_HOT 5
#define PIN_PERF_ST_PROTECT 6
#define PIN_PERF_F_REBOOT   (1u << 0)   /* saved ceilings differ from these: reboot to apply */
#define PIN_PERF_F_ARMED    (1u << 1)   /* the next restart tries the new ceilings once (tryboot) */
#define PIN_PERF_F_TRIAL    (1u << 2)   /* this boot is that trial (kept once healthy 30 s) */
#define PIN_PERF_F_FAILED   (1u << 3)   /* the saved ceilings failed their trial: not used */
#define PIN_PERF_F_REVERTED (1u << 4)   /* the saved ceilings crashed twice: back to stock */
#define PIN_PERF_F_PROVED   (1u << 5)   /* a trial was proved this boot */
#define PIN_PERF_F_NOCFG    (1u << 6)   /* no plain config.txt (boot.img): ceilings can't be set */
#define PIN_SYS_ONLINE     (1u << 0)   /* network up (information only) */
#define PIN_SYS_SIGNED_IN  (1u << 1)   /* a user is signed in (saves will sync) */
#define PIN_SYS_DEV        (1u << 2)   /* developer/netboot kernel */

/* ------------------------------------------------------------ memory */
#define PIN_MEM_HEAP 0            /* the game's heap: one big cached RW region */
struct pin_mem_region {
    uint64_t base;                /* CPU address */
    uint64_t size;                /* bytes */
    uint32_t flags;               /* PIN_MEM_CACHED ... */
    uint32_t _pad;
};
#define PIN_MEM_CACHED   (1u << 0)

/* -------------------------------------------------------------- GPU (V3D 4.2)
 * Shaped after Linux include/uapi/drm/v3d_drm.h so Mesa's v3dv/v3d can sit
 * on this through a thin drm-shim later. One GPU address space per game.
 * GPU addresses are 32-bit V3D virtual addresses ("offset" in DRM terms).
 */
/* get_param numbering = DRM_V3D_PARAM_* */
#define PIN_V3D_PARAM_V3D_UIFCFG          0
#define PIN_V3D_PARAM_V3D_HUB_IDENT1      1
#define PIN_V3D_PARAM_V3D_HUB_IDENT2      2
#define PIN_V3D_PARAM_V3D_HUB_IDENT3      3
#define PIN_V3D_PARAM_V3D_CORE0_IDENT0    4
#define PIN_V3D_PARAM_V3D_CORE0_IDENT1    5
#define PIN_V3D_PARAM_V3D_CORE0_IDENT2    6
#define PIN_V3D_PARAM_SUPPORTS_TFU        7
#define PIN_V3D_PARAM_SUPPORTS_CSD        8
#define PIN_V3D_PARAM_SUPPORTS_CACHE_FLUSH 9
#define PIN_V3D_PARAM_SUPPORTS_PERFMON    10
#define PIN_V3D_PARAM_SUPPORTS_MULTISYNC_EXT 11
#define PIN_V3D_PARAM_SUPPORTS_CPU_QUEUE  12
#define PIN_V3D_PARAM_MAX_PERF_COUNTERS   13
/* Pinstant-specific params start at 0x1000 */
#define PIN_V3D_PARAM_POOL_SIZE           0x1000  /* GPU memory the game may use, bytes */
#define PIN_V3D_PARAM_POOL_USED           0x1001  /* currently allocated, bytes */
#define PIN_V3D_PARAM_UP                  0x1002  /* 1 = GPU powered and usable */
#define PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP 0x1003 /* independent bin may overlap prior render */
#define PIN_V3D_PARAM_SUPPORTS_CHAINED_BCL 0x1004 /* binner list may BRANCH across owned BOs */

/* BO creation flags */
#define PIN_BO_CACHED     (1u << 0)   /* hint: CPU-cacheable mapping (then clean before GPU/HVS reads) */
#define PIN_BO_SCANOUT    (1u << 1)   /* will be shown by the display (HVS) */
#define PIN_BO_VOLATILE   (1u << 2)   /* rc7: contents need not survive a suspend to disk (restored
                                         as zero: scratch, depth, intermediate targets); older
                                         kernels ignore the bit */

struct pin_bo {
    uint32_t handle;              /* != 0 */
    uint32_t offset;              /* GPU virtual address of byte 0 */
    uint64_t size;                /* rounded up to 4 KB */
    void    *map;                 /* CPU mapping, valid until bo_free */
    uint32_t flags;               /* flags actually granted (e.g. PIN_BO_CACHED may be dropped) */
    uint32_t _pad;
};

/* drm_v3d_submit_cl, same field order/sizes. Fences: instead of syncobjs,
 * every submit returns a 64-bit fence seqno (>0) and in_sync_* are seqnos
 * to wait for first (0 = none). bo_handles is a user pointer to u32[]. */
struct pin_v3d_submit_cl {
    uint32_t bcl_start;           /* binner CL GPU address (bcl_start == bcl_end: render only) */
    uint32_t bcl_end;
    uint32_t rcl_start;           /* render CL */
    uint32_t rcl_end;
    uint32_t in_sync_bcl;         /* (DRM syncobj slot; v1: must be 0) */
    uint32_t in_sync_rcl;         /* (v1: must be 0) */
    uint32_t out_sync;            /* (v1: ignored; the fence is the return value) */
    uint32_t qma;                 /* tile allocation memory address */
    uint32_t qms;                 /* ... and size */
    uint32_t qts;                 /* tile state data array address */
    uint64_t bo_handles;          /* user pointer to u32 handles referenced (may be 0 in v1) */
    uint32_t bo_handle_count;
    uint32_t flags;               /* PIN_V3D_SUBMIT_CL_FLUSH_CACHE ... */
    uint32_t perfmon_id;          /* 0 */
    uint32_t pad;
    uint64_t extensions;          /* 0 */
};
#define PIN_V3D_SUBMIT_CL_FLUSH_CACHE (1u << 0)
#define PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT (1u << 1) /* requires BIN_OVERLAP; no prior render-to-bin dependency */
#define PIN_V3D_SUBMIT_CL_USE_SYNCOBJ_FOR_OUT PIN_V3D_SUBMIT_CL_FLUSH_CACHE /* historical alias */
#define PIN_V3D_SUBMIT_EXTENSION              (1u << 1)  /* DRM bit, unused here */

/* drm_v3d_submit_tfu */
struct pin_v3d_submit_tfu {
    uint32_t icfg, iia, iis, ica, iua, ioa, ios;
    uint32_t coef[4];
    uint32_t bo_handles[4];
    uint32_t in_sync;
    uint32_t out_sync;
    uint32_t flags;
    uint64_t extensions;
    /* v3d 7.x fields omitted (V3D 4.2 only) */
};

/* drm_v3d_submit_csd */
struct pin_v3d_submit_csd {
    uint32_t cfg[7];
    uint32_t coef[4];
    uint32_t _pad0;
    uint64_t bo_handles;
    uint32_t bo_handle_count;
    uint32_t in_sync;
    uint32_t out_sync;
    uint32_t perfmon_id;
    uint64_t extensions;
    uint32_t flags;
    uint32_t pad;
};

/* ------------------------------------------------------------ display
 * The screen is composited by the HVS from up to `max_planes` planes, each
 * a rectangle of a buffer (in a BO) scaled to a rectangle of the screen.
 * display_commit() replaces the whole plane set atomically at the next
 * vblank. Plane 0 is the bottom layer.
 * Since 2026-12-06 the kernel shows up to 4 planes (max_planes; 1 when it
 * runs on the firmware's framebuffer), each with its own BO offset, pitch,
 * screen rectangle (dst 0,0 = fitted keeping aspect; partly off screen is
 * cropped), plane alpha and filter; ARGB8888 blends per pixel (straight,
 * not premultiplied) times the plane alpha. An NV12 plane may only be the
 * bottom one. Limits: a plane may not shrink below 2/3 of its source; the
 * scaled planes' source widths add up to at most 6144 pixels (the HVS line
 * buffer; unity planes don't count): PIN_E_NOMEM past that. The console's
 * own layers (mini-dash, toasts, pointer) stay above and aren't counted.
 * Buffers on screen may not be written until a later commit has returned
 * (PIN_COMMIT_WAIT): use two per plane. Freeing a shown BO takes it off
 * the screen first.
 */
#define PIN_FMT_XRGB8888  1       /* u32 0xXXRRGGBB little-endian (bytes B,G,R,X) */
#define PIN_FMT_ARGB8888  2       /* u32 0xAARRGGBB, per-pixel alpha */
#define PIN_FMT_RGB565    3
#define PIN_FMT_XBGR8888  4       /* bytes R,G,B,X (V3D RGBA8 store without R/B swap) */
#define PIN_FMT_ABGR8888  5

#define PIN_FILTER_DEFAULT 0      /* kernel picks (smooth scaling) */
#define PIN_FILTER_NEAREST 1      /* integer / pixel-art scaling */
#define PIN_FILTER_SMOOTH  2      /* polyphase (Mitchell-Netravali) */

struct pin_display_info {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t width, height;       /* screen mode in pixels (e.g. 1920x1080) */
    uint32_t refresh_mhz;         /* 60000 = 60 Hz */
    uint32_t max_planes;          /* planes per commit (>= 1; 4 since 2026-12-06, 1 before) */
    uint32_t formats;             /* bit (1 << PIN_FMT_x) per supported format */
    uint32_t max_src_width, max_src_height;
    uint32_t pitch_align;         /* bytes (e.g. 16) */
    uint32_t addr_align;          /* bytes (e.g. 16) */
    uint64_t commit_flags;        /* PIN_COMMIT_* bits display_commit understands; 0 before 2026-12-09 = it always waits */
    uint64_t _reserved[3];
};

struct pin_plane {
    uint32_t bo_handle;           /* buffer (pin_bo), 0 = plane disabled */
    uint32_t bo_offset;           /* byte offset of the first pixel in the BO */
    uint32_t format;              /* PIN_FMT_* */
    uint32_t pitch;               /* bytes per source line */
    uint32_t src_w, src_h;        /* source size in pixels */
    int32_t  dst_x, dst_y;        /* screen rectangle (may be partly off-screen) */
    uint32_t dst_w, dst_h;        /* 0,0 = fit the screen keeping aspect (letterbox) */
    uint32_t alpha;               /* plane alpha 0..255 (255 = opaque) */
    uint32_t filter;              /* PIN_FILTER_* */
    uint32_t flags;               /* 0 */
    uint32_t _pad;                /* coded luma rows only with PIN_PLANE_SAND_CODED_ROWS; otherwise reserved */
};

#define PIN_COMMIT_WAIT  (1u << 0)  /* return after the new set is on screen (vblank) */
/* The next two only where pin_display_info.commit_flags reports them; older
 * kernels ignore flags and would wait or commit. Never tears: the set still
 * goes on screen whole at a vblank.
 * NOWAIT: request the set for the next vblank and return 0 at once, or
 * PIN_E_AGAIN (nothing changed) while an earlier NOWAIT set has not reached
 * the screen yet. Buffers of the set it replaces stay on screen, and may not
 * be written, until PIN_COMMIT_POLL returns 0. The kernel may still wait
 * (first frame, screensaver, windowed or video planes); 0 is the same answer.
 * POLL: change nothing; 0 = no requested set is still waiting for its vblank,
 * PIN_E_AGAIN = one is. planes/count are ignored. */
#define PIN_COMMIT_NOWAIT (1u << 1)
#define PIN_COMMIT_POLL   (1u << 2)

/* ------------------------------------------------------------ events/input */
#define PIN_EV_NONE        0
#define PIN_EV_KEY_DOWN    1      /* code = HID usage (page 7), value = repeat count (0 = first) */
#define PIN_EV_KEY_UP      2
#define PIN_EV_PAD_BUTTON  3      /* device = pad slot + 1 (1..4), code = PIN_PAD_*, value = 1 down / 0 up */
#define PIN_EV_PAD_AXIS    4      /* device = slot + 1, code = PIN_PAD_AXIS_*, value = -32768..32767 (sticks,
                                     +Y = down) or 0..32767 (triggers); raw, no deadzone; sent on change */
#define PIN_EV_MOUSE_MOVE  5      /* (later) value = dx, value2 = dy */
#define PIN_EV_MOUSE_BUTTON 6     /* (later) */
#define PIN_EV_MOUSE_WHEEL 7      /* value = vertical clicks (+ = away from the player), value2 = horizontal.
                                     Mouse events: device = 0x80 (virtual mice) until real mice have ids */
#define PIN_EV_TEXT        8      /* OS 7.2, opt-in (pin_input_abi.h INP1): code = HID usage, value = Unicode
                                     code point under the keyboard's layout, value2 = repeat count */
#define PIN_EV_DEVICE_ADDED   16  /* device = id (pads: slot + 1, code = PIN_PAD_KIND_*),
                                     value = PIN_DEV_SOURCE_* (most games ignore it) */
#define PIN_DEV_SOURCE_USB       0
#define PIN_DEV_SOURCE_VIRTUAL   1  /* created by a program with "input.inject" (streaming, remote play) */
#define PIN_DEV_SOURCE_BLUETOOTH 2
#define PIN_EV_DEVICE_REMOVED 17
/* Lifecycle (PLATFORM_PLAN.md 6c). The system overlay (Home key, HID 0x4A,
 * which is reserved by the OS and never delivered to apps; pad guide
 * button later) sits on its own HVS plane above the game. */
#define PIN_EV_QUIT_REQUEST   32  /* save and sys_exit within the grace period (value = ms, e.g. 5000), else force-quit */
#define PIN_EV_CARD_REMOVED   33  /* the SD card went away: files are gone (PIN_E_GONE); exit */
#define PIN_EV_PAUSED         34  /* execution paused: stop game time, mute; your next present/vsync call
                                     blocks until RESUMED (or the game is suspended/quit) */
#define PIN_EV_RESUMED        35  /* overlay closed or game resumed from suspend: resync timers
                                     (value = microseconds spent paused/suspended) */
#define PIN_EV_SUSPENDING     36  /* the game is about to be frozen in RAM (suspend): flush saves now;
                                     the game may never resume (reboot, quit from the dashboard).
                                     rc7: the frozen game is also written to the card and can be
                                     resumed after a reboot (same kernel build); RESUMED's value
                                     is then the time away */
/* rc3: the app's overlay tab (overlay_set). code = item id. Delivered even
 * while PAUSED: a present/vsync blocked by the overlay returns early when
 * one is queued, so handle it (write the save state, update items) and
 * present again (it blocks again until RESUMED). */
#define PIN_EV_OVERLAY_ACTIVATE 37 /* button pressed, or slot action: value = slot, value2 = PIN_OVSLOT_* */
#define PIN_EV_OVERLAY_CHANGE   38 /* toggle/choice/slider changed: value = new value */
/* rc7: suspend to disk (Pi400ConsoleProject docs/suspend-design.md). */
#define PIN_EV_SUSPEND_SAVE   39  /* PIN_SUSPEND_STATE only, after SUSPENDING: write your state with
                                     suspend_write, then suspend_done. value = max bytes kept,
                                     value2 = deadline in ms (else the kernel image is used) */
/* Live dash (the game keeps running under the dashboard). RESERVED: defined so
 * games can be written for them; no console sends them yet. A game that does
 * nothing with them keeps working. docs/live-view.md. */
#define PIN_EV_BACKGROUNDED   43  /* the dashboard is open and has priority; you keep running but
                                     may get less CPU/GPU time. value = PIN_BG_* flags,
                                     value2 = suggested render size, w | h << 16 (0 = unchanged) */
#define PIN_EV_FOREGROUNDED   44  /* full screen, input and priority are yours again */
#define PIN_EV_INPUT_FOCUS    46  /* value 0: mini-dash owns controls, 1: controls returned.
                                     Keep simulating and presenting. Distinct from suspension. */
#define PIN_FOCUS_FROM_ABOVE  (1u << 0) /* INPUT_FOCUS value2: Down from the tab selector */
#define PIN_EV_VIEW_CHANGED   45  /* the suggested render size changed: value = w, value2 = h */
#define PIN_BG_NO_INPUT   (1u << 0)   /* pads and keys go to the dashboard */
#define PIN_BG_THROTTLED  (1u << 1)   /* frames may be dropped */
#define PIN_EV_BG_TICK        42  /* PROPOSED rc10 (agent D): shells, a background slice under a screensaver (scrsave.c) */
#define PIN_EV_RESTORED       40  /* you were restored from a disk image (comes before RESUMED).
                                     value = PIN_RESTORE_* flags */
#define PIN_RESTORE_OTHER_CONSOLE   (1u << 0)   /* written on another console */
#define PIN_RESTORE_DEVICES_CHANGED (1u << 1)   /* pads/keyboard differ: re-read pad_state */
#define PIN_RESTORE_HANDLES_RESET   (1u << 2)   /* sockets reset / some fds stale (PIN_E_GONE) */
#define PIN_RESTORE_SAVES_CHANGED   (1u << 3)   /* the save folder changed since the suspend
                                                   (cloud sync); the player chose to resume anyway */
/* 64..79 reserved: PIN_EV_SESSION_* (multiplayer sessions / invites, later) */
#define PIN_EV_SESSION_FIRST  64
#define PIN_EV_SESSION_LAST   79
#define PIN_EV_CARD_CHANGED   48  /* storage.all: card state changed (card_info) */
#define PIN_EV_NET_CHANGED    49  /* net: link/address changed (net_info) */
#define PIN_EV_JOB_DONE       50  /* storage.all: card_format/card_adopt finished, value = result */
#define PIN_EV_AUDIO_NEED     51  /* rc11: a stream fell below its low-water mark: code = voice & 0xFFFF,
                                     value2 = the voice handle, value = free bytes in its ring */
#define PIN_EV_AUDIO_DRAINED  52  /* rc11: a stream ran out (value 1) or played out after audio_stream_end
                                     (value 0), or a sound voice with PIN_VOICE_EVENTS ended (0) */
#define PIN_EV_AUDIO_MARK     53  /* rc11: a stream marker was played (value = its id, value2 = the voice) */

/* ------------------------------------------------------------ gamepads (rc4)
 * Up to 4 pads, slots 0..3 in plug order (a freed slot is reused).
 * pin_event.device = slot + 1 (0 stays "any keyboard"). Xbox 360 / One /
 * Series, DualShock 4, DualSense, Switch Pro and HID gamepads/joysticks are
 * mapped to one layout. The Guide / PS / Home button opens the system
 * overlay and is never delivered (like keyboard Home). */
#define PIN_PAD_A          0     /* bottom face button (Cross on PlayStation) */
#define PIN_PAD_B          1     /* right  (Circle) */
#define PIN_PAD_X          2     /* left   (Square) */
#define PIN_PAD_Y          3     /* top    (Triangle) */
#define PIN_PAD_LB         4
#define PIN_PAD_RB         5
#define PIN_PAD_BACK       6     /* View / Share / Select / Minus */
#define PIN_PAD_START      7     /* Menu / Options / Start / Plus */
#define PIN_PAD_LS         8     /* left stick click */
#define PIN_PAD_RS         9
#define PIN_PAD_UP         10
#define PIN_PAD_DOWN       11
#define PIN_PAD_LEFT       12
#define PIN_PAD_RIGHT      13
#define PIN_PAD_LT         14    /* digital: trigger past 50% (also an axis) */
#define PIN_PAD_RT         15
#define PIN_PAD_MISC       16    /* Share (Xbox Series), touchpad click (DS4/DS5), Capture (Switch) */
#define PIN_PAD_GUIDE      17    /* never delivered to apps: opens the system overlay */
#define PIN_PAD_AXIS_LX    0
#define PIN_PAD_AXIS_LY    1
#define PIN_PAD_AXIS_RX    2
#define PIN_PAD_AXIS_RY    3
#define PIN_PAD_AXIS_LT    4
#define PIN_PAD_AXIS_RT    5
#define PIN_PAD_AXES       6
#define PIN_PAD_KIND_NONE     0
#define PIN_PAD_KIND_GENERIC  1  /* HID gamepad/joystick, mapped from its report descriptor */
#define PIN_PAD_KIND_XBOX360  2
#define PIN_PAD_KIND_XBOXONE  3  /* One / Series (GIP) */
#define PIN_PAD_KIND_PS4      4
#define PIN_PAD_KIND_PS5      5
#define PIN_PAD_KIND_SWITCH   6  /* Switch Pro / 8BitDo in Switch mode */
/* rc7: input_last_device(): what the player used last, for button hints */
#define PIN_INPUT_KEYBOARD 0
#define PIN_INPUT_PAD      1
#define PIN_PAD_SLOTS      4
struct pin_pad_state {
    uint32_t buttons;            /* bit (1u << PIN_PAD_*) held; GUIDE never set */
    int16_t  axis[PIN_PAD_AXES]; /* as the AXIS events */
    uint16_t kind;               /* PIN_PAD_KIND_*, 0 = no pad in this slot */
    uint16_t vid, pid;           /* USB ids */
    uint16_t source;             /* PIN_DEV_SOURCE_* (0 for an empty slot) */
    uint16_t _pad[4];            /* zero; 32 bytes in all */
};
/* Shells map pads like the kernel's own UI: d-pad / left stick = arrows,
 * A = Enter, B = Esc, Start = Enter, Back = Tab. */

/* modifier bits in pin_event.mods (left/right merged) */
#define PIN_MOD_CTRL   (1u << 0)
#define PIN_MOD_SHIFT  (1u << 1)
#define PIN_MOD_ALT    (1u << 2)
#define PIN_MOD_GUI    (1u << 3)

/* ------------------------------------------------------------ overlay tab
 * rc3 (6c/6d). A running app may add ONE tab to the system overlay (Home).
 * It is declarative: the app hands the kernel a list of items; the kernel
 * copies them (strings included), draws them in the system style and sends
 * PIN_EV_OVERLAY_* events. Apps never draw into the overlay. Engines use it
 * for save states, display options etc.; native games may use it too.
 * The tab goes away when the app exits. */
#define PIN_OVI_BUTTON  1         /* label; text = optional hint line. -> ACTIVATE */
#define PIN_OVI_TOGGLE  2         /* value 0/1. -> CHANGE */
#define PIN_OVI_CHOICE  3         /* text = options separated by '\n'; value = index. -> CHANGE */
#define PIN_OVI_SLIDER  4         /* value in [min, max] by step. -> CHANGE */
#define PIN_OVI_INFO    5         /* label + text (read-only line) */
#define PIN_OVI_SLOTS   6         /* save-state slots: max = slot count (<= 16); text = one line
                                     per slot ('\n'-separated, "" = empty slot); images via
                                     overlay_slot_image. -> ACTIVATE (value = slot, value2 = PIN_OVSLOT_*) */
#define PIN_OVI_HEADER  7         /* section heading (label) */

#define PIN_OVF_DISABLED (1u << 0)  /* shown greyed out */
#define PIN_OVF_HIDDEN   (1u << 1)  /* not shown */
#define PIN_OVF_RESUMES  (1u << 2)  /* activating it also closes the overlay (e.g. "Load state") */
#define PIN_OVF_CONFIRM  (1u << 3)  /* the kernel asks "Are you sure?" before sending the event */

#define PIN_OVSLOT_SAVE   1
#define PIN_OVSLOT_LOAD   2
#define PIN_OVSLOT_DELETE 3

#define PIN_OVERLAY_MAX_ITEMS 32
struct pin_overlay_item {
    uint32_t id;                  /* app-chosen, 1..65535, unique in the tab (event code) */
    uint16_t kind;                /* PIN_OVI_* */
    uint16_t flags;               /* PIN_OVF_* */
    int32_t  value;               /* toggle / choice / slider value; slots: highlighted slot */
    int32_t  min, max, step;      /* slider range; slots: max = slot count */
    const char *label;            /* UTF-8, <= 63 bytes shown */
    const char *text;             /* see PIN_OVI_*; NULL = "" */
    uint64_t _reserved[2];        /* zero */
};

struct pin_event {
    uint16_t type;                /* PIN_EV_* */
    uint16_t device;              /* input device id (0 = any keyboard) */
    uint16_t code;                /* HID usage / button / axis */
    uint16_t mods;                /* PIN_MOD_* at the time of the event */
    int32_t  value;
    int32_t  value2;
    uint64_t time_us;             /* time_us() when it happened */
};

/* ------------------------------------------------------------ files
 * Two roots per game. Paths are relative, '/' separated, UTF-8, no "." or
 * ".." components, no leading '/', <= 255 bytes; anything else gives
 * PIN_E_ACCES. "" names the root folder itself (for PIN_O_DIRECTORY).
 * Names are case-insensitive (FAT) but case-preserving.
 *   PIN_ROOT_GAME: the installed game folder (/pinstant/games/<id>/), read-only.
 *   PIN_ROOT_SAVE: the save folder (/pinstant/saves/<id>/), read-write,
 *                  synced to the cloud (PLATFORM_PLAN.md section 8).
 * Write files atomically: write "<name>.pin-tmp", fs_sync, fs_rename over the
 * old file (the SDK's save helpers and libc's fopen("w") do this).
 */
#define PIN_ROOT_GAME 0
#define PIN_ROOT_SAVE 1
/* Privileged roots (shells; PIN_E_ACCES without the permission): */
#define PIN_ROOT_CARD  2          /* storage.all: the whole card volume, read-write */
#define PIN_ROOT_APPS  3          /* apps.manage: /pinstant/games/ (all installed apps), read-only */
#define PIN_ROOT_SAVES 4          /* saves.all: /pinstant/saves/ (every app's saves), read-write */
/* Engines (rc3, PIN_E_ACCES for other apps; see struct pin_engine_launch): */
#define PIN_ROOT_ENGINE      5    /* the engine's install folder, read-only */
#define PIN_ROOT_ENGINE_SAVE 6    /* the engine's own save folder (engine-wide settings), read-write */
/* rc5: the system drive's /system/ folder (USB key PINSTANTSYS, PLATFORM_PLAN
 * 3a: shell.json, shells/, config/, stores.json, ...). PIN_E_GONE when the
 * console has no system drive. "system": read-write. Only "net" or
 * "saves.all" (store clients): just the files "stores.json" and
 * "stores.json.pin-tmp" (per-store sign-ins); anything else PIN_E_ACCES. */
#define PIN_ROOT_SYSTEM      7
/* rc7: the program's own LOCAL folder, read-write, any program: on the
 * console's system drive (1:/system/local/<id>/), never synced to the cloud
 * and never on the removable card. For secrets that must stay on this
 * console (pairing keys, device identities). Created on first use.
 * PIN_E_GONE when the console has no system drive. */
#define PIN_ROOT_LOCAL       8

#define PIN_O_READ      (1u << 0)
#define PIN_O_WRITE     (1u << 1)
#define PIN_O_CREATE    (1u << 2)
#define PIN_O_TRUNC     (1u << 3)
#define PIN_O_EXCL      (1u << 4)
#define PIN_O_APPEND    (1u << 5)
#define PIN_O_DIRECTORY (1u << 6)  /* open a directory for fs_readdir */

#define PIN_SEEK_SET 0
#define PIN_SEEK_CUR 1
#define PIN_SEEK_END 2

#define PIN_FT_FILE 1
#define PIN_FT_DIR  2

struct pin_stat {
    uint64_t size;                /* bytes */
    int64_t  mtime_us;            /* modification time, UTC microseconds since 1970 (0 = unknown) */
    uint32_t type;                /* PIN_FT_* */
    uint32_t _pad;
};

struct pin_dirent {
    char     name[256];           /* NUL-terminated, no path */
    uint64_t size;
    int64_t  mtime_us;
    uint32_t type;                /* PIN_FT_* */
    uint32_t _pad;
};

struct pin_fs_info {
    uint64_t total_bytes;         /* the root's volume (or quota) */
    uint64_t free_bytes;          /* what this game may still write */
    uint32_t flags;               /* PIN_FS_READONLY */
    uint32_t _pad;
};
#define PIN_FS_READONLY (1u << 0)

/* ------------------------------------------------------------ time */
#define PIN_TIME_UNKNOWN   0      /* never synced: value is a guess (since boot) */
#define PIN_TIME_ESTIMATED 1      /* last server time + time since then */
#define PIN_TIME_SYNCED    2      /* from the server (Date header) this session */

/* ------------------------------------------------------------ audio
 * One push stream per app. Output: the active HDMI port, 48 kHz 16-bit
 * stereo; the kernel resamples (linear) from any rate 4000..192000 and mixes
 * system sounds in. audio_open: format PIN_AUDIO_S16, channels 1 or 2,
 * rate kept as given; buffer_frames clamped to 256..16384 and written back;
 * a second open reconfigures (queue dropped); PIN_E_NOSYS when the console
 * has no audio output (DVI sink...): games must cope. audio_write never
 * blocks (returns frames taken, 0 = full). Keep audio_queued() at about
 * 1..3 video frames' worth. Underrun = silence. While the overlay is open
 * (PAUSED..RESUMED) the kernel mutes with a short ramp and keeps the queue.
 * Volume is a system setting (no per-app volume). audio_close (or exit)
 * stops and drops the queue. Engines: mix in the program, push one stream. */
#define PIN_AUDIO_S16 1           /* interleaved signed 16-bit */
struct pin_audio_config {
    uint32_t rate;                /* Hz, e.g. 48000 (kernel may adjust: read back) */
    uint32_t channels;            /* 1 or 2 */
    uint32_t format;              /* PIN_AUDIO_S16 */
    uint32_t buffer_frames;       /* requested queue length (latency) */
};


/* ============================================================ shell / privileged
 * Used by "shell" apps (dashboards: manifest "type":"shell") and anything
 * else granted the matching manifest permission. A call without the
 * permission returns PIN_E_ACCES. v1 NOTE: permissions are checked here,
 * at the ABI, but not enforced by hardware (everything runs at EL2); real
 * isolation (EL0 + own page tables) is a later kernel milestone.
 * Policy (marketplace, installs/updates, sign-in, save sync) is NOT in the
 * kernel: it lives in the SDK library libpinsys on top of these calls.
 */
#define PIN_PERM_STORAGE_ALL (1ull << 0)   /* "storage.all": PIN_ROOT_CARD, card_*, card events */
#define PIN_PERM_APPS_MANAGE (1ull << 1)   /* "apps.manage": PIN_ROOT_APPS, app_launch, app_scan */
#define PIN_PERM_NET         (1ull << 2)   /* "net": net_* */
#define PIN_PERM_SAVES_ALL   (1ull << 3)   /* "saves.all": PIN_ROOT_SAVES */
#define PIN_PERM_SYSTEM      (1ull << 4)   /* "system": settings, reboot, time_set_utc, PIN_ROOT_SYSTEM, remote_* */
#define PIN_PERM_INPUT_INJECT (1ull << 5)  /* "input.inject": vinput_* (virtual keyboards, mice, pads).
                                              Store admin approval only; never for games */
#define PIN_PERM_MULTIPLAYER (1ull << 6)   /* "multiplayer" (games, store-reviewed): UDP (net_udp_*), and
                                              TCP to port 443 of the store the Social app got the
                                              game's matchmaking token from (SOC1 mm_token); its
                                              name is the only one net_resolve_start takes.
                                              Reads certs/cacert.pem. Programs with "net" have all of it */

/* --- card (storage.all) --- */
#define PIN_CARD_NONE       0     /* no card */
#define PIN_CARD_BUSY       1     /* detecting / mounting / formatting: wait */
#define PIN_CARD_UNREADABLE 2     /* no FAT32/exFAT volume: offer format */
#define PIN_CARD_FOREIGN    3     /* FAT/exFAT without /pinstant: offer adopt or format */
#define PIN_CARD_READY      4     /* pinstant card mounted */
#define PIN_CARD_NEWER      5     /* volume.json format newer than this kernel: read-only */
#define PIN_CARD_ERROR      6

#define PIN_CARDFS_NONE  0
#define PIN_CARDFS_FAT32 3
#define PIN_CARDFS_EXFAT 4

struct pin_card_info {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t state;               /* PIN_CARD_* */
    uint32_t fs;                  /* PIN_CARDFS_* */
    uint32_t read_only;
    uint64_t size_bytes;          /* card capacity */
    uint64_t free_bytes;          /* free space on the volume */
    uint32_t generation;          /* changes whenever anything here changes */
    int32_t  progress;            /* running job 0..1000, -1 none */
    int32_t  format;              /* volume.json "format", 0 none */
    uint32_t _pad;
    char     label[24];
    char     volume_id[40];
    char     error[64];
    char     busy_text[48];
    uint64_t apps_revision;       /* installed library changes, excludes last_played and art loads. 0 = unknown */
    uint64_t _reserved[3];
};

/* --- apps (apps.manage) --- */
struct pin_app_entry {
    char     id[65];              /* folder name under /pinstant/games/ */
    uint8_t  type;                /* PIN_APP_* */
    uint8_t  playable;            /* sdk_api served + entry present + manifest valid */
    uint8_t  duo;                  /* Duo native game, engine, or game using that engine */
    uint8_t  _pad[4];
    uint32_t version;             /* manifest "version" */
    uint32_t sdk_api;
    uint64_t permissions;         /* PIN_PERM_* requested by the manifest */
    uint64_t _reserved[2];
};
#define PIN_LAUNCH_F_NONE 0
#define PIN_LAUNCH_F_DUO  8u   /* two local copies with private DU1L link */
#define PIN_LAUNCH_F_DUO_ALT 16u /* alternate Duo mode, requires DUO */

/* rc7: storage management (apps.manage): Settings > Storage. Devices are
 * the game card and the system drive (key); an index stays valid until
 * card_info().generation changes. */
#define PIN_DEV_CARD   0
#define PIN_DEV_SYSTEM 1
#define PIN_DEV_F_HOLDS_SYSTEM 1u
struct pin_storage_device {       /* storage_device() */
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t kind;                /* PIN_DEV_* */
    uint32_t present;
    uint32_t read_only;
    uint32_t can_install;         /* apps may be installed or moved here */
    uint32_t flags;               /* PIN_DEV_F_*; zero on older kernels */
    uint64_t size_bytes;
    uint64_t free_bytes;
    char     label[24];
    uint64_t _reserved[4];
};
struct pin_app_usage {            /* app_usage() */
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t device;              /* storage_device index the app is installed on */
    uint64_t app_bytes;           /* package files */
    uint64_t save_bytes;          /* its save folder */
    uint64_t suspend_bytes;       /* its suspend on the card (rc7 suspend), 0 if none */
    uint64_t _reserved[3];
};
/* Long jobs (uninstall, move): one at a time. job_status() follows it;
 * PIN_EV_JOB_DONE (value = result) when it ends, and app_scan shows the
 * change. */
#define PIN_JOB_IDLE    0
#define PIN_JOB_RUNNING 1
#define PIN_JOB_DONE    2
#define PIN_JOB_FAILED  3
struct pin_job_status {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t state;               /* PIN_JOB_* (DONE/FAILED: the last job, until the next starts) */
    int32_t  progress;            /* 0..1000 while running, -1 unknown */
    int32_t  result;              /* DONE/FAILED: 0 or PIN_E_* */
    char     text[48];            /* what it is doing ("Moving Quake") */
    char     error[64];           /* FAILED: why, for the player */
    uint64_t _reserved[2];
};
#define PIN_UNINSTALL_KEEP_SAVES (1u << 0)

/* --- net (net) ---
 * Non-blocking, poll-style (shape from the console's nsock.h): nothing ever
 * blocks; call these every frame. The kernel moves packets in sys_yield()
 * (pin_input_update calls it) and between your calls. Received data waits
 * in the socket until read (TCP window re-opens as you read). IPv4 only in
 * v1; addresses are u32 in network byte order ("ip_be"). Client TCP only. */
#define PIN_NET_S_CONNECTING  1
#define PIN_NET_S_OPEN        2
#define PIN_NET_S_PEER_CLOSED 3   /* FIN received: buffered data still readable */
struct pin_net_info {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t flags;               /* PIN_NET_LINK | PIN_NET_CONFIGURED */
    uint8_t  ipv4[4], netmask[4], gateway[4], dns[4];
    uint8_t  mac[6];
    uint16_t _pad;
    uint64_t _reserved[4];
    /* rc6 (bytes 64..111): filled only when the caller's size covers them.
     * A program built against the 64-byte struct still gets 64 bytes. */
    uint32_t iface;               /* PIN_NET_IFACE_*: the default interface */
    uint32_t wifi_state;          /* PIN_WIFI_* */
    char     ssid[33];            /* NUL-terminated; "" when not on Wi-Fi */
    int8_t   rssi_dbm;            /* Wi-Fi signal, 0 = unknown */
    uint8_t  wifi_channel;        /* 0 = unknown */
    uint8_t  _pad2[5];
};
#define PIN_NET_LINK       (1u << 0)  /* link up (default interface) */
#define PIN_NET_CONFIGURED (1u << 1)  /* has an address (DHCP done) */
#define PIN_NET_INFO_SIZE_RC5 64      /* the struct before rc6 */
#define PIN_NET_IFACE_ETH  0
#define PIN_NET_IFACE_WIFI 1
#define PIN_WIFI_NONE      0          /* no Wi-Fi driver / chip */
#define PIN_WIFI_OFF       1
#define PIN_WIFI_IDLE      2          /* on, not joined */
#define PIN_WIFI_SCANNING  3
#define PIN_WIFI_JOINING   4
#define PIN_WIFI_CONNECTED 5
#define PIN_WIFI_FAILED    6          /* last join failed (wrong key, no AP) */

/* --- system (system) --- */
/* Suspend to disk (rc7). Every game is suspendable to the card by default
 * (the kernel image tier: memory + GPU buffers, same kernel build only).
 * The manifest key "suspend": "image" | "state" | "none" or suspend_mode()
 * changes it: STATE = the game writes its own (small, portable) state on
 * PIN_EV_SUSPEND_SAVE and reads it back after PIN_LAUNCH_RESUME; NONE = RAM
 * suspend only, never written to the card. */
#define PIN_SUSPEND_IMAGE 0
#define PIN_SUSPEND_STATE 1
#define PIN_SUSPEND_NONE  2

struct pin_suspend_info {        /* suspend_info(), after PIN_LAUNCH_RESUME */
    uint32_t size;               /* sizeof(struct pin_suspend_info) */
    uint32_t flags;              /* PIN_RESTORE_* */
    uint64_t blob_bytes;         /* what suspend_read will return in total */
    uint32_t writer_version;     /* game_version that wrote it */
    uint32_t writer_abi_minor;
    int64_t  created_unix_us;    /* 0 = unknown */
    uint64_t _reserved[2];
};

struct pin_suspend_entry {       /* app_suspend_list() (shell, apps.manage) */
    char     id[72];             /* game id (for engine-run games: the game, not the engine) */
    uint32_t kind;               /* PIN_SUSPEND_IMAGE / PIN_SUSPEND_STATE */
    uint32_t valid;              /* 1 = resumable on this console now */
    uint32_t reason;             /* valid == 0: PIN_SUSPEND_BAD_* */
    uint32_t in_ram;             /* 1 = also frozen in RAM right now */
    uint64_t bytes;              /* on the card */
    int64_t  created_unix_us;
    uint64_t _reserved[3];
};
#define PIN_SUSPEND_BAD_KERNEL   1   /* written by another kernel build (image tier) */
#define PIN_SUSPEND_BAD_GAME     2   /* the game or its engine changed since */
#define PIN_SUSPEND_BAD_DAMAGED  3
#define PIN_SUSPEND_F_SAVES_CHANGED (1u << 0)   /* pin_suspend_entry._reserved[0]: the save folder changed since */
#define PIN_SUSPEND_F_STILL         (1u << 1)   /* ... and: its last frame can be read (pin_live_view.h still_read) */

/* sys_open_page (rc6, any app): open the kernel's system mini-dash on a
 * page. Live games get PIN_EV_INPUT_FOCUS. Blocking apps get PAUSED / RESUMED, plus
 * PIN_EV_NET_CHANGED if the network changed meanwhile. */
#define PIN_SYSPAGE_HOME    0
#define PIN_SYSPAGE_WIFI    1
#define PIN_REBOOT_NORMAL   0
#define PIN_REBOOT_POWEROFF 1     /* halt (no power switch on the Pi 400: shows "safe to unplug") */
/* A shell started from the system drive that calls sys_exit() is started
 * again by the boot flow, which re-reads system/shell.json: that is how a
 * shell restarts itself into another (pinned / newer) version (rc5). */
/* settings keys (string values, <= 255 bytes):
 *   "shell"     default shell app id ("" = built-in)
 *   "language"  BCP-47 UI language
 *   "timezone"  IANA name
 *   others: free for shells, prefix "x-<shell id>." */

/* --- remote tools (system; rc5) ---
 * The LAN remote service for PC tools (pinctl; TCP 7800, PLATFORM_PLAN 3a).
 * Off by default; the setting is kept in system/remote.json. While it is on,
 * a 6-digit pairing code is always ready (a PC pairs with it and gets a
 * token); remote_client lists the paired PCs, remote_revoke drops one. */
#define PIN_REMOTE_ENABLED   (1u << 0)
#define PIN_REMOTE_LISTENING (1u << 1)   /* the TCP listener is up (needs the network) */
#define PIN_REMOTE_FORCED    (1u << 2)   /* developer mode forced on (system/devmode on the key, or a dev kernel): Settings can't turn it off */
struct pin_remote_status {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t flags;               /* PIN_REMOTE_* */
    uint16_t port;                /* TCP port (7800) */
    uint16_t n_paired;            /* paired PCs */
    int32_t  code_expires_s;      /* seconds the pairing code stays valid, 0 = no code */
    char     pairing_code[8];     /* 6 digits + NUL while enabled, else "" */
    uint8_t  ipv4[4];             /* where a PC reaches the console, 0.0.0.0 = no address */
    uint32_t _pad;
    uint64_t _reserved[4];
};
struct pin_remote_client {
    char     id[24];              /* token id, for remote_revoke */
    char     name[64];            /* the PC's name */
    int64_t  paired_unix_s;       /* 0 = unknown */
    int64_t  last_seen_unix_s;    /* 0 = not since boot */
    uint64_t _reserved[2];
};

/* ============================================================ the table
 * v1 (minor 0). APPEND ONLY. Every pointer is non-NULL; an unimplemented
 * call returns PIN_E_NOSYS.
 */
struct pin_abi {
    uint32_t abi_major;           /* == major requested */
    uint32_t abi_minor;           /* PIN_ABI_MINOR of the kernel */
    uint32_t size;                /* sizeof(struct pin_abi) as the kernel knows it */
    uint32_t _pad;

    /* --- sys --- */
    void    (*sys_log)(int level, const char *msg, size_t len);   /* one line or part of one; '\n' ends a line */
    void    (*sys_exit)(int code) __attribute__((noreturn));      /* back to the dashboard */
    int     (*sys_info)(struct pin_sys_info *out);
    void    (*sys_yield)(void);                                    /* let the kernel do housekeeping (call once per frame) */

    /* --- memory --- */
    int     (*mem_region)(uint32_t which, struct pin_mem_region *out);
    void    (*mem_cache_clean)(const void *addr, size_t len);       /* D-cache clean to PoC (CPU -> GPU/HVS) */
    void    (*mem_cache_invalidate)(void *addr, size_t len);        /* D-cache invalidate (GPU -> CPU) */
    void    (*mem_icache_sync)(const void *addr, size_t len);       /* after writing code (JIT) */

    /* --- GPU --- */
    int     (*gpu_get_param)(uint32_t param, uint64_t *value);
    int     (*gpu_bo_create)(uint64_t size, uint32_t flags, struct pin_bo *out);
    int     (*gpu_bo_free)(uint32_t handle);          /* deferred by the kernel until GPU jobs using it finish */
    int     (*gpu_bo_info)(uint32_t handle, struct pin_bo *out);   /* = DRM MMAP_BO + GET_BO_OFFSET */
    int64_t (*gpu_submit_cl)(const struct pin_v3d_submit_cl *s);  /* -> fence seqno > 0 */
    int64_t (*gpu_submit_tfu)(const struct pin_v3d_submit_tfu *s);
    int64_t (*gpu_submit_csd)(const struct pin_v3d_submit_csd *s);
    int     (*gpu_wait)(int64_t fence, uint64_t timeout_us);       /* 0 done, PIN_E_TIMEDOUT, PIN_E_GPU_HUNG */
    int     (*gpu_wait_bo)(uint32_t handle, uint64_t timeout_us);  /* = DRM WAIT_BO */

    /* --- display --- */
    int     (*display_info)(struct pin_display_info *out);
    int     (*display_commit)(const struct pin_plane *planes, uint32_t count, uint32_t flags);
    int     (*display_wait_vsync)(uint64_t *vblank_count);         /* blocks until the next vblank */

    /* --- events / input --- */
    int     (*event_poll)(struct pin_event *out, uint32_t max);    /* -> number written (0 = none) */
    int     (*input_keys)(uint8_t state[32]);                      /* bit u = HID usage u held */

    /* --- files --- */
    int     (*fs_open)(uint32_t root, const char *path, uint32_t flags);   /* -> fd >= 0 */
    int64_t (*fs_read)(int fd, void *buf, uint64_t len);
    int64_t (*fs_write)(int fd, const void *buf, uint64_t len);
    int64_t (*fs_seek)(int fd, int64_t off, int whence);           /* -> new position */
    int     (*fs_sync)(int fd);                                    /* data on the card */
    int     (*fs_close)(int fd);
    int     (*fs_readdir)(int fd, struct pin_dirent *out);         /* 1 = entry, 0 = end */
    int     (*fs_stat)(uint32_t root, const char *path, struct pin_stat *out);
    int     (*fs_rename)(uint32_t root, const char *from, const char *to);   /* replaces `to` atomically */
    int     (*fs_remove)(uint32_t root, const char *path);         /* file or empty dir */
    int     (*fs_mkdir)(uint32_t root, const char *path);
    int     (*fs_info)(uint32_t root, struct pin_fs_info *out);

    /* --- time --- */
    uint64_t (*time_us)(void);                                     /* monotonic, since boot */
    int     (*time_utc)(int64_t *unix_us);                         /* -> PIN_TIME_* quality */
    void    (*time_sleep_us)(uint64_t us);

    /* --- audio --- */
    int     (*audio_open)(struct pin_audio_config *cfg);           /* in/out */
    int     (*audio_write)(const void *frames, uint32_t count);    /* -> frames queued (may be < count) */
    int     (*audio_queued)(void);                                 /* frames still to play */
    int     (*audio_close)(void);

    /* --- permissions --- */
    uint64_t (*sys_permissions)(void);                             /* PIN_PERM_* granted */

    /* --- card (storage.all) --- */
    int     (*card_info)(struct pin_card_info *out);
    int     (*card_format)(uint32_t flags);                        /* async: erases the card! progress in card_info, PIN_EV_JOB_DONE */
    int     (*card_adopt)(uint32_t flags);                         /* async: create /pinstant on a FOREIGN card, keep files */

    /* --- apps (apps.manage) --- */
    int     (*app_scan)(struct pin_app_entry *out, uint32_t max, uint32_t first);  /* -> entries written; kernel validates manifests */
    int     (*app_launch)(const char *id, const char *args, uint32_t flags);       /* does not return on success:
                                                                                     the shell is unloaded, the app runs, then the
                                                                                     shell is started again with launch_reason
                                                                                     PIN_LAUNCH_APP_EXITED + last_exit_code */
    int     (*app_suspended)(char id[65]);                         /* -> 1 + id of the suspended app, 0 none */
    int     (*app_resume)(void);                                   /* does not return on success (shell unloaded, app resumes) */
    int     (*app_quit_suspended)(uint32_t grace_ms);              /* resume it with QUIT_REQUEST and wait; returns its exit code */
    /* --- net (net) --- */
    int     (*net_info)(struct pin_net_info *out);
    int     (*net_resolve_start)(const char *name);                /* -> handle; ".local" via mDNS, dotted quad, else DNS */
    int     (*net_resolve_result)(int h, uint32_t *ip_be);         /* 0 pending, 1 done (handle freed), < 0 failed (freed) */
    void    (*net_resolve_cancel)(int h);
    int     (*net_tcp_connect)(uint32_t ip_be, uint16_t port);     /* -> handle; poll net_state */
    int     (*net_state)(int h);                                   /* PIN_NET_S_* or PIN_E_* */
    int64_t (*net_send)(int h, const void *p, uint64_t n);         /* bytes queued, 0 = buffer full */
    int64_t (*net_send_space)(int h);
    int64_t (*net_recv)(int h, void *p, uint64_t n);               /* > 0 bytes, 0 none yet, PIN_E_EOF / error */
    int64_t (*net_recv_avail)(int h);
    int     (*net_close)(int h);                                   /* graceful (FIN), frees the handle */
    int     (*net_abort)(int h);                                   /* RST, frees the handle */
    int     (*net_udp_open)(uint16_t local_port);                  /* 0 = ephemeral */
    int64_t (*net_udp_sendto)(int h, uint32_t ip_be, uint16_t port, const void *p, uint64_t n);
    int64_t (*net_udp_recvfrom)(int h, void *p, uint64_t n, uint32_t *ip_be, uint16_t *port);   /* 0 = none */

    /* --- system (system) --- */
    int     (*sys_setting_get)(const char *key, char *value, uint32_t cap);   /* -> length, PIN_E_NOENT */
    int     (*sys_setting_set)(const char *key, const char *value);           /* persisted on the card / kernel store */
    void    (*sys_reboot)(uint32_t how) __attribute__((noreturn));
    int     (*time_set_utc)(int64_t unix_us, int quality);                    /* anchor the clock (server Date header) */

    /* --- overlay tab (rc3; any app) --- */
    int     (*overlay_set)(const char *title, const struct pin_overlay_item *items, uint32_t count);
                                                                   /* replace the whole tab; count 0 removes it */
    int     (*overlay_update)(const struct pin_overlay_item *item); /* change one item (matched by id) */
    int     (*overlay_slot_image)(uint32_t item_id, uint32_t slot, const void *xrgb8888,
                                  uint32_t w, uint32_t h, uint32_t stride_bytes);
                                                                   /* thumbnail (copied, scaled to fit
                                                                      320x180); NULL pixels clears it */

    /* --- gamepads (rc4; any app) --- */
    int     (*input_pad)(uint32_t slot, struct pin_pad_state *out); /* slot 0..3: 0 = ok (kind 0 = empty),
                                                                       PIN_E_INVAL */

    /* --- remote tools (rc5; system) --- */
    int     (*remote_status)(struct pin_remote_status *out);       /* 0 ok; PIN_E_NOSYS: no remote service */
    int     (*remote_set_enabled)(uint32_t on);                    /* 0 ok; persisted (system/remote.json) */
    int     (*remote_client)(uint32_t i, struct pin_remote_client *out);   /* 0 ok, PIN_E_NOENT past the end */
    int     (*remote_revoke)(const char *id);                      /* 0 ok, PIN_E_NOENT: no such PC */

    /* --- system mini-dash (rc6; any app) --- */
    int     (*sys_open_page)(uint32_t page);                       /* PIN_SYSPAGE_*: 0 = opened (paused from your next poll),
                                                                      PIN_E_INVAL unknown page,
                                                                      PIN_E_NOSYS no mini-dash in this kernel */

    /* --- suspend to disk (rc7) --- */
    int     (*suspend_mode)(uint32_t mode, uint32_t flags);        /* PIN_SUSPEND_*; overrides the manifest.
                                                                      PIN_E_ACCES: NONE not allowed here */
    int64_t (*suspend_write)(const void *p, uint64_t n);           /* during SUSPEND_SAVE: append; -> n or < 0 */
    int     (*suspend_thumb)(const void *xrgb, uint32_t w, uint32_t h, uint32_t stride); /* optional picture
                                                                      for the dashboard tile (else the last frame) */
    int     (*suspend_done)(int status);                           /* 0 = commit; < 0 = can't now (kernel image) */
    int64_t (*suspend_read)(void *p, uint64_t n, uint64_t off);    /* after PIN_LAUNCH_RESUME: bytes, 0 at end */
    int     (*suspend_info)(struct pin_suspend_info *out);         /* 0 ok, PIN_E_NOENT: not resuming */
    /* shell (apps.manage) */
    int     (*app_suspend_list)(struct pin_suspend_entry *out, uint32_t max, uint32_t first); /* -> count */
    int     (*app_resume_id)(const char *id);                      /* from RAM or the card; no return on success */
    int     (*app_suspend_delete)(const char *id);                 /* 0 ok, PIN_E_NOENT */
    int     (*app_suspend_import)(const char *id);                 /* check a downloaded suspend.pss (cloud) */

    /* --- random numbers (rc7; any app) --- */
    int     (*sys_random)(void *buf, uint32_t n);                  /* n bytes from the hardware RNG (BCM2711
                                                                      RNG200), n <= 65536: n on success,
                                                                      PIN_E_INVAL, PIN_E_IO if the generator
                                                                      failed (never weaker data) */

    /* --- storage management (rc7; apps.manage) --- */
    int     (*storage_device)(uint32_t i, struct pin_storage_device *out); /* 0 ok, PIN_E_NOENT past the end */
    int     (*app_usage)(const char *id, struct pin_app_usage *out);   /* 0 ok, PIN_E_NOENT; sizes are cached by
                                                                      the kernel (PIN_E_AGAIN: still counting,
                                                                      ask again next frame) */
    int     (*app_uninstall)(const char *id, uint32_t flags);      /* job: PIN_UNINSTALL_*. 0 started,
                                                                      PIN_E_BUSY a job runs, the app is suspended
                                                                      (delete the suspend first) or something
                                                                      depends on it (engine, shell in use) */
    int     (*app_move)(const char *id, uint32_t device);          /* job: to another storage_device.
                                                                      PIN_E_BUSY as above, PIN_E_NOSPC */
    int     (*app_clear_saves)(const char *id);                    /* 0 ok (saves of a running/suspended app:
                                                                      PIN_E_BUSY) */
    int     (*job_status)(struct pin_job_status *out);             /* 0 ok */

    /* --- input hints (rc7; any app) --- */
    int     (*input_last_device)(int32_t *pad_kind);               /* PIN_INPUT_KEYBOARD or PIN_INPUT_PAD (then
                                                                      *pad_kind = PIN_PAD_KIND_* of that pad, if
                                                                      pad_kind != NULL): the device a key or button
                                                                      last went down on, or a stick moved past
                                                                      the deadzone. Keyboard until either happens */

    /* --- screensavers (rc7; docs/screensavers.md). The kernel tracks idle
     * time and runs the screensaver chosen in system/config/screensaver.json
     * over the dashboard when it is in front; these are for the shell. --- */
    int     (*screensaver_run)(const char *id);                    /* shell (apps.manage): run one NOW over the
                                                                      shell (Settings > Preview); id NULL or ""
                                                                      = the configured choice / random. Returns
                                                                      when it has ended (any input): its exit
                                                                      code, -9 = woken. PIN_E_NOENT: none
                                                                      installed, PIN_E_BUSY: one runs */
    int     (*screensaver_inhibit)(uint32_t on);                   /* shell: 1 = no idle screensaver while you
                                                                      work (downloads, installs, video); 0 =
                                                                      allowed again (also when you exit) */

    /* --- end of v1.0. Append new entries below this line only. --- */
};

/* Table size of each released ABI minor of major 1 (append one line per
 * batch: PIN_ABI_SIZE_1_<minor>). A program built with this header asks
 * for the whole table (sizeof(struct pin_abi)) unless it is built with
 * -DPIN_ABI_MIN_MINOR=<n> (pin.json "build": {"abi_min_minor": n}); then
 * it asks only for minor n's table and MUST guard every newer entry with
 * PIN_ABI_HAS. docs/versioning.md. */
#define PIN_ABI_SIZE_1_0 (16 + 8 * 98)
#define PIN_ABI_SIZE_PASTE_(maj, min) PIN_ABI_SIZE_##maj##_##min
#define PIN_ABI_SIZE_FOR(maj, min) PIN_ABI_SIZE_PASTE_(maj, min)

/* Is entry `fn` present in the kernel's table `api`? */
#define PIN_ABI_HAS(api, fn) \
    ((api)->size >= offsetof(struct pin_abi, fn) + sizeof((api)->fn))

/* ---------------------------------------------------- frozen sizes (LP64) */
#if defined(__aarch64__) || defined(__x86_64__)
#define PIN_ABI_ASSERT_SIZE(t, n) _Static_assert(sizeof(t) == (n), #t " size is part of the ABI")
PIN_ABI_ASSERT_SIZE(struct pin_elf_note_desc, 32);
PIN_ABI_ASSERT_SIZE(struct pin_boot, 128);
PIN_ABI_ASSERT_SIZE(struct pin_sys_info, 216);   /* 144 before OS 7.2: size in/out, so 144-byte callers still work */
PIN_ABI_ASSERT_SIZE(struct pin_mem_region, 24);
PIN_ABI_ASSERT_SIZE(struct pin_bo, 32);
PIN_ABI_ASSERT_SIZE(struct pin_v3d_submit_cl, 72);
PIN_ABI_ASSERT_SIZE(struct pin_v3d_submit_tfu, 80);
PIN_ABI_ASSERT_SIZE(struct pin_v3d_submit_csd, 88);
PIN_ABI_ASSERT_SIZE(struct pin_display_info, 72);
PIN_ABI_ASSERT_SIZE(struct pin_plane, 56);
PIN_ABI_ASSERT_SIZE(struct pin_event, 24);
PIN_ABI_ASSERT_SIZE(struct pin_stat, 24);
PIN_ABI_ASSERT_SIZE(struct pin_dirent, 280);
PIN_ABI_ASSERT_SIZE(struct pin_fs_info, 24);
PIN_ABI_ASSERT_SIZE(struct pin_audio_config, 16);
PIN_ABI_ASSERT_SIZE(struct pin_card_info, 256);
PIN_ABI_ASSERT_SIZE(struct pin_app_entry, 104);
PIN_ABI_ASSERT_SIZE(struct pin_net_info, 112);
PIN_ABI_ASSERT_SIZE(struct pin_engine_launch, 88);
PIN_ABI_ASSERT_SIZE(struct pin_overlay_item, 56);
PIN_ABI_ASSERT_SIZE(struct pin_pad_state, 32);
PIN_ABI_ASSERT_SIZE(struct pin_remote_status, 64);
PIN_ABI_ASSERT_SIZE(struct pin_remote_client, 120);
PIN_ABI_ASSERT_SIZE(struct pin_suspend_info, 48);
PIN_ABI_ASSERT_SIZE(struct pin_suspend_entry, 128);
PIN_ABI_ASSERT_SIZE(struct pin_storage_device, 96);
PIN_ABI_ASSERT_SIZE(struct pin_app_usage, 56);
PIN_ABI_ASSERT_SIZE(struct pin_job_status, 144);
PIN_ABI_ASSERT_SIZE(struct pin_abi, PIN_ABI_SIZE_1_0);   /* = PIN_ABI_SIZE_1_<PIN_ABI_MINOR> */
#undef PIN_ABI_ASSERT_SIZE
#endif

#ifdef __cplusplus
}
#endif
#endif /* PINSTANT_PIN_ABI_H */
