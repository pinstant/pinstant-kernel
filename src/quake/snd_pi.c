/*
snd_pi.c - Quake sound DMA driver for the Pi 400 console kernel (USE_AUDIO=1).

Quake mixes into its own ring (shm->buffer, 22050 Hz 16-bit stereo) as if a
DMA engine were reading it. Here the "DMA" is the kernel mixer: every
SNDDMA_Submit copies the newly painted frames (up to paintedtime) into a
kernel audio stream (src/kernel/audio.c), which resamples to 48 kHz and feeds
HDMI. The read position Quake asks for is "frames handed to the kernel minus
frames still queued there".

Copyright (C) 2026 the pinstant authors. Based on the SNDDMA interface of
id Software's snd_linux.c / snd_dos.c (Copyright (C) 1996-1997 Id Software,
Inc.).

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
#if USE_AUDIO
#include "quakedef.h"
#include "../kernel/audio.h"

#define PI_SND_RATE    22050
#define PI_SND_SAMPLES 16384           /* mono samples in the ring (8192 stereo frames) */

static short ring[PI_SND_SAMPLES];
static dma_t pi_dma;
static int stream = -1;
static unsigned submitted;             /* frames handed to the kernel (absolute) */
extern int paintedtime;

qboolean SNDDMA_Init(void)
{
	if (!audio_hw_ok())
	{
		Con_Printf("snd_pi: no HDMI audio output\n");
		return false;
	}
	stream = audio_stream_open(PI_SND_RATE, 2);
	if (stream < 0)
	{
		Con_Printf("snd_pi: no free audio stream\n");
		return false;
	}
	memset(&pi_dma, 0, sizeof pi_dma);
	shm = &pi_dma;
	shm->splitbuffer = 0;
	shm->samplebits = 16;
	shm->speed = PI_SND_RATE;
	shm->channels = 2;
	shm->samples = PI_SND_SAMPLES;
	shm->samplepos = 0;
	shm->submission_chunk = 1;
	shm->buffer = (unsigned char *)ring;
	submitted = 0;
	Con_Printf("snd_pi: %d Hz stereo -> kernel mixer -> HDMI 48 kHz\n", PI_SND_RATE);
	return true;
}

int SNDDMA_GetDMAPos(void)
{
	int q;
	unsigned played;
	if (stream < 0)
		return 0;
	q = audio_stream_queued(stream);
	played = submitted - (unsigned)(q > 0 ? q : 0);
	shm->samplepos = (int)((played * 2) & (PI_SND_SAMPLES - 1));
	return shm->samplepos;
}

void SNDDMA_Submit(void)
{
	unsigned frames = PI_SND_SAMPLES / 2;
	if (stream < 0)
		return;
	/* paintedtime counts frames since start (Quake resets it rarely: resync) */
	if ((int)((unsigned)paintedtime - submitted) < 0 || (unsigned)paintedtime - submitted > frames)
		submitted = (unsigned)paintedtime;
	while (submitted != (unsigned)paintedtime)
	{
		unsigned at = submitted & (frames - 1);
		unsigned n = (unsigned)paintedtime - submitted;
		int w;
		if (n > frames - at)
			n = frames - at;
		w = audio_stream_write(stream, ring + at * 2, n);
		if (w <= 0)
			break;                     /* kernel queue full: drop the rest */
		submitted += (unsigned)w;
		if ((unsigned)w < n)
		{
			submitted = (unsigned)paintedtime;
			break;
		}
	}
	audio_pump();
}

void SNDDMA_Shutdown(void)
{
	if (stream >= 0)
		audio_stream_close(stream);
	stream = -1;
}
#endif /* USE_AUDIO */
