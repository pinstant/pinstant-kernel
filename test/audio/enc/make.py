# make.py - the encoded-stream fixtures for test/audio/enc_test.c (committed;
# rerun only to change them). Needs ffmpeg with libmp3lame, flac, libvorbis, aac.
#   python test/audio/enc/make.py   (from the repo root)
# A continuous sine is cut at exact samples into tracks; each is encoded on its
# own, so gapless decoding must give back the uncut sine (lossy: closely);
# enc_test.c computes the same sines (int(amp * 32767 * sin(2 pi f i / rate))).
import math, os, struct, subprocess, wave
D = os.path.dirname(os.path.abspath(__file__))
def sine(rate, n, f, amp, ph=0.0):
    return [int(amp * 32767 * math.sin(2 * math.pi * f * (i + ph) / rate)) for i in range(n)]
def wav(path, rate, s):
    with wave.open(path, 'wb') as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
        w.writeframes(struct.pack('<%dh' % len(s), *s))
def ff(*a):
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y'] + list(a), check=True)
# MP3: 44.1 kHz, 3 tracks of 30000 / 26000 / 21000 samples of one 441 Hz sine
s = sine(44100, 77000, 441, 0.5); cuts = [0, 30000, 56000, 77000]
for k in range(3):
    t = os.path.join(D, 'tmp.wav'); wav(t, 44100, s[cuts[k]:cuts[k + 1]])
    ff('-i', t, '-c:a', 'libmp3lame', '-b:a', '96k', os.path.join(D, 'track%d.mp3' % k))
# a 48 kHz MP3 track (rate change after a 44.1 kHz one)
wav(os.path.join(D, 'tmp.wav'), 48000, sine(48000, 24000, 480, 0.5))
ff('-i', os.path.join(D, 'tmp.wav'), '-c:a', 'libmp3lame', '-b:a', '96k', os.path.join(D, 'track48.mp3'))
# FLAC: 44.1 kHz, 2 tracks of 20000 / 17000 samples, exact
s = sine(44100, 37000, 300, 0.4)
for k, (a, b) in enumerate([(0, 20000), (20000, 37000)]):
    t = os.path.join(D, 'tmp.wav'); wav(t, 44100, s[a:b])
    ff('-i', t, '-c:a', 'flac', '-frame_size', '4096', os.path.join(D, 'track%d.flac' % k))
# Vorbis (Ogg) and AAC (ADTS): 1 s at 48 kHz
s = sine(48000, 48000, 600, 0.5)
wav(os.path.join(D, 'tmp.wav'), 48000, s)
ff('-i', os.path.join(D, 'tmp.wav'), '-c:a', 'libvorbis', '-q:a', '3', os.path.join(D, 'tone.ogg'))
ff('-i', os.path.join(D, 'tmp.wav'), '-c:a', 'aac', '-b:a', '96k', '-f', 'adts', os.path.join(D, 'tone.aac'))
os.remove(os.path.join(D, 'tmp.wav'))
# Ogg Opus: exact1s mono with20ms packets, then stereo120ms packets ending
# partway through the third packet. Tests check pre-skip and final granule trim.
ff('-f', 'lavfi', '-i', 'sine=frequency=997:sample_rate=48000:duration=1',
   '-c:a', 'libopus', '-b:a', '96000', '-frame_duration', '20', os.path.join(D, 'tone.opus'))
ff('-f', 'lavfi', '-i', 'aevalsrc=0.15*sin(2*PI*997*t)|0.12*sin(2*PI*431*t):s=48000:d=0.313',
   '-c:a', 'libopus', '-b:a', '96000', '-frame_duration', '120', os.path.join(D, 'long-frame.opus'))
