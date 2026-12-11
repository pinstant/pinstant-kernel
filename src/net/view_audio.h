// GPL-2.0-or-later. Authenticated audio-only viewer socket; network-thread owner.
#ifndef VIEW_AUDIO_H
#define VIEW_AUDIO_H
#include <stdint.h>
#define VIEW_AUDIO_HEADER 32u
#define VIEW_AUDIO_BYTES (VIEW_AUDIO_HEADER + 960u * 4u)
int view_audio_open(void); // only AFTER existing paired/viewer token authentication
void view_audio_close(void);
int view_audio_hello(char *out, int cap);
void view_audio_msg(const uint8_t *message, uint32_t bytes, uint32_t now_ms);
void view_audio_work(uint32_t now_ms);
int view_audio_frame(const uint8_t **data, uint32_t *bytes, uint32_t now_ms);
void view_audio_sent(void);
int view_audio_busy(void);
int view_audio_stalled(void);
#endif
