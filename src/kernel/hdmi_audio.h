#ifndef HDMI_AUDIO_H
#define HDMI_AUDIO_H
// hdmi_audio.c - HDMI0 audio output on the BCM2711 (Pi 400 has no analogue
// jack): MAI audio FIFO fed by a looping legacy-DMA ring of IEC958 subframes,
// 48 kHz stereo. The firmware owns HDMI video; we only add the audio path.
// GPL-2.0 (register programming follows Linux drivers/gpu/drm/vc4/vc4_hdmi.c).

#include <stdint.h>

#define HDA_RATE        48000
#define HDA_SEG_FRAMES  192                 // one IEC958 channel-status block
#define HDA_SEGS        48                  // ring = 48 x 4 ms = 192 ms
#define HDA_RING_FRAMES (HDA_SEG_FRAMES * HDA_SEGS)

int  hdmi_audio_init(void);        // 0 = streaming silence; < 0 = no HDMI audio
int  hdmi_audio_ok(void);
// Frame index (0..HDA_RING_FRAMES-1) the DMA reads next. Every segment the
// DMA has finished playing is overwritten with silence by the DMA itself, so a
// CPU stall plays silence instead of looping stale audio.
unsigned hdmi_audio_pos(void);
// Encode n stereo frames (interleaved L,R s16) into the ring at frame index
// `at` (wraps). lr == 0 writes silence.
void hdmi_audio_put(unsigned at, const int16_t *lr, unsigned n);
void hdmi_audio_dump(void);        // registers -> debug log
// Status for the debug overlay / tests: 'H' HDMI mode, 'D' DVI mode, etc.
const char *hdmi_audio_status(void);

// Period interrupt (audio v2 step 1): the DMA raises its channel interrupt
// after each 4 ms period has been played and cleared (TI.INTEN on the clear
// control blocks). bgsched.c owns the GIC and calls the handler.
int  hdmi_audio_dma_irq_id(void);         // GIC INTID, < 0 = none (host)
void hdmi_audio_dma_irq_enable(int on);   // INTEN on the clear blocks
int  hdmi_audio_dma_irq_ack(void);        // 1 = it was the DMA's interrupt (now cleared)

// IEC958 subframe encoding (also used by the host test).
uint32_t hda_subframe(int16_t s, unsigned frame_in_block, int right);

#endif
