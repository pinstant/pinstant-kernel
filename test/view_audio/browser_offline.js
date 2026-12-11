// Actual browser Web Audio rendering; inaudible and independent of the viewer connection.
(async () => {
  const context = new OfflineAudioContext(2, 4800, 48000);
  const player = new PinstantAudio();
  player.ctx = context; player.authed = true; player.socket = {readyState:1, send() {}};
  const buffer = new ArrayBuffer(3872), data = new DataView(buffer);
  data.setUint32(0, 0x44554150, true); data.setUint32(8, 48000, true);
  data.setUint16(12, 2, true); data.setUint16(14, 16, true); data.setUint32(16, 960, true);
  for (let i=0; i<960; i++) {
    const value = Math.round(Math.sin(i * 2 * Math.PI * 440 / 48000) * 12000);
    data.setInt16(32+i*4, value, true); data.setInt16(34+i*4, -value, true);
  }
  player.packet(buffer);
  const rendered = await context.startRendering();
  const left=rendered.getChannelData(0), right=rendered.getChannelData(1);
  let peak=0, first=-1, last=-1, stereoError=0;
  for (let i=0; i<left.length; i++) {
    peak=Math.max(peak,Math.abs(left[i]));stereoError=Math.max(stereoError,Math.abs(left[i]+right[i]));
    if(left[i]) {if(first<0)first=i;last=i;}
  }
  if(peak<.35 || first<1920 || last>=2880 || stereoError>1e-7) throw new Error('offline PCM/timing mismatch');
  return {peak, firstNonzeroFrame:first, lastNonzeroFrame:last, stereoError, frames:rendered.length};
})()
