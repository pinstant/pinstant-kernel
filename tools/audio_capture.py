#!/usr/bin/env python3
"""Capture an app's submitted PCM and the played HDMI mixer shadow as WAVs.

Requires the diagnostic kernel and an existing pinctl pairing. Does not pair,
reboot, launch programs, or read remote configuration. Run under the Pi lock.
"""
import argparse
import importlib.util
import json
import pathlib
import time
import urllib.parse
import wave

ROOT = pathlib.Path(__file__).resolve().parent.parent


def main():
    ap = argparse.ArgumentParser(__doc__)
    ap.add_argument('--sdk', type=pathlib.Path, default=ROOT.parent / 'PinstantSDK')
    ap.add_argument('--host', default=None)
    ap.add_argument('--seconds', type=int, choices=range(1, 11), default=5)
    ap.add_argument('--voice', type=int, default=-1)
    ap.add_argument('--out', type=pathlib.Path, default=pathlib.Path('audio-capture'))
    args = ap.parse_args()
    spec = importlib.util.spec_from_file_location('pinctl', args.sdk / 'tools/pinctl/pinctl.py')
    pinctl = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pinctl)
    args.token, args.timeout, args.rate = None, 15, None
    console = pinctl.console(args)
    endpoint = '/v1/debug/audio/capture'
    console.json('POST', endpoint + '?' + urllib.parse.urlencode({'voice': args.voice, 'seconds': args.seconds}))
    deadline = time.monotonic() + args.seconds + 5
    try:
        while time.monotonic() < deadline:
            time.sleep(0.25)
            info = console.json('GET', endpoint)
            if not info['active']:
                break
    finally:
        info = console.json('DELETE', endpoint)
    args.out.mkdir(parents=True, exist_ok=True)
    for source, rate, channels in [('input', info['input_rate'], info['input_channels']), ('output', 48000, 2)]:
        size = info[source + '_bytes']
        path = args.out / (source + '.wav')
        with wave.open(str(path), 'wb') as writer:
            writer.setnchannels(channels)
            writer.setsampwidth(2)
            writer.setframerate(rate)
            offset = 0
            while offset < size:
                query = urllib.parse.urlencode({'source': source, 'offset': offset})
                response = console.request('GET', endpoint + '?' + query, stream=True)
                try:
                    if response.status != 200:
                        raise RuntimeError(f'Capture download HTTP {response.status}')
                    data = response.read()
                finally:
                    response.close()
                if not data or len(data) > size - offset:
                    raise RuntimeError('Capture changed or ended during download')
                writer.writeframesraw(data)
                offset += len(data)
        print(path.resolve())
    (args.out / 'metadata.json').write_text(json.dumps(info, indent=2), encoding='utf-8')
    if info['lost_output_frames']:
        print('Capture has lost output frames; see metadata.json before comparing.')
    print('Input is accepted app PCM; output includes every mixed voice and mute/volume ramps.')


if __name__ == '__main__':
    main()
