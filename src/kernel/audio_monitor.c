// GPL-2.0-or-later. A stalled viewer may lose audio; it can never hold the mixer.
#include "audio_monitor.h"
#include <string.h>
#define SLOTS 8u
static uint32_t enabled, epoch, lock;
static struct {
    struct audio_monitor_packet packet;
    uint32_t epoch;
} slots[SLOTS];
static uint32_t head, tail; // protected by try-only lock; never accessed unlocked
// Only the mixer producer touches these (already serialized by L_AUD).
static struct audio_monitor_packet partial;
static uint32_t partial_frames, producer_epoch, sequence, next_flags;
static int take_lock(void) { return !__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE); }
static void drop_lock(void) { __atomic_store_n(&lock, 0, __ATOMIC_RELEASE); }
int audio_monitor_enabled(void) { return __atomic_load_n(&enabled, __ATOMIC_ACQUIRE) != 0; }
void audio_monitor_set(int on) {
    on = !!on;
    if (on == audio_monitor_enabled())
        return;
    if (!on)
        __atomic_store_n(&enabled, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&epoch, 1, __ATOMIC_ACQ_REL);
    if (on)
        __atomic_store_n(&enabled, 1, __ATOMIC_RELEASE);
}
void audio_monitor_gap(void) {
    partial_frames = 0;
    next_flags |= AUDIO_MONITOR_DISCONTINUITY;
}
void audio_monitor_push(const int16_t *ring, uint32_t ring_frames, uint64_t from, uint32_t frames) {
    if (!audio_monitor_enabled() || !ring || !ring_frames || !frames)
        return;
    uint32_t generation = __atomic_load_n(&epoch, __ATOMIC_ACQUIRE);
    if (generation != producer_epoch) {
        producer_epoch = generation;
        audio_monitor_gap();
    }
    // Cap work even after a long mixer gap: only newest 20 ms is worth sending.
    if (frames > AUDIO_MONITOR_FRAMES) {
        from += frames - AUDIO_MONITOR_FRAMES;
        frames = AUDIO_MONITOR_FRAMES;
        audio_monitor_gap();
    }
    if (partial_frames && from != partial.first_frame + partial_frames)
        audio_monitor_gap();
    while (frames) {
        if (!partial_frames)
            partial.first_frame = from;
        uint32_t n = AUDIO_MONITOR_FRAMES - partial_frames;
        if (n > frames)
            n = frames;
        uint32_t at = (uint32_t)(from % ring_frames);
        if (n > ring_frames - at)
            n = ring_frames - at;
        memcpy(partial.pcm + partial_frames * 2, ring + at * 2, n * 4);
        partial_frames += n;
        from += n;
        frames -= n;
        if (partial_frames != AUDIO_MONITOR_FRAMES)
            continue;
        partial.sequence = sequence++;
        partial.flags = next_flags;
        next_flags = 0;
        if (take_lock()) {
            if (head - tail >= SLOTS) {
                tail = head - SLOTS + 1;
                partial.flags |= AUDIO_MONITOR_DISCONTINUITY | AUDIO_MONITOR_OVERFLOW;
            }
            slots[head % SLOTS].packet = partial;
            slots[head % SLOTS].epoch = generation;
            head++;
            drop_lock();
        } else
            next_flags |= AUDIO_MONITOR_DISCONTINUITY | AUDIO_MONITOR_OVERFLOW;
        partial_frames = 0;
    }
}
int audio_monitor_take(struct audio_monitor_packet *out) {
    if (!out || !audio_monitor_enabled() || !take_lock())
        return 0;
    int got = 0;
    if (head != tail) {
        uint32_t index = (head - 1) % SLOTS;
        uint32_t generation = __atomic_load_n(&epoch, __ATOMIC_ACQUIRE);
        if (audio_monitor_enabled() && slots[index].epoch == generation) {
            *out = slots[index].packet;
            if (head - tail > 1)
                out->flags |= AUDIO_MONITOR_DISCONTINUITY;
            got = 1;
        }
        tail = head;
    }
    drop_lock();
    return got;
}

int audio_monitor_pending(void) {
    if (!audio_monitor_enabled() || !take_lock())
        return 0;
    int ready = head != tail &&
                slots[(head - 1) % SLOTS].epoch == __atomic_load_n(&epoch, __ATOMIC_ACQUIRE);
    drop_lock();
    return ready;
}
