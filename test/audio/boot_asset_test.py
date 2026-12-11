"""Check committed boot PCM against its processing metadata; no playback."""
import array,hashlib,json,pathlib
root=pathlib.Path(__file__).resolve().parents[2];base=root/'assets/boot_audio';meta=json.loads((base/'boot-cue.json').read_text());raw=(base/'boot-cue.s16').read_bytes()
assert len(raw)==144000*2*2 and hashlib.sha256(raw).hexdigest()==meta['pcm_sha256']
samples=array.array('h');samples.frombytes(raw)
assert meta['frames']==144000 and meta['sample_rate']==48000 and meta['channels']==2
assert max(abs(n) for n in samples)==16383 and not any(samples[:2]) and not any(samples[-2:])
assert meta['clipped_samples']==0 and meta['offset_seconds']==0 and meta['duration_seconds']==3
print('boot asset: exact duration/format, SHA256, peak, zero endpoints and metadata passed')
