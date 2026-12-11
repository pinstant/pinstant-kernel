import wave,numpy as np,json,pathlib,argparse
import matplotlib;matplotlib.use('Agg')
import matplotlib.pyplot as plt
args=argparse.ArgumentParser();args.add_argument('wav');args.add_argument('--out',default='build/boot-audio-analysis');opts=args.parse_args();p=pathlib.Path(opts.out);p.mkdir(parents=True,exist_ok=True)
with wave.open(str(pathlib.Path(opts.wav)),'rb') as w:
 x=np.frombuffer(w.readframes(w.getnframes()),dtype='<i2').reshape(-1,2).astype(np.float64)/32768;rate=w.getframerate()
mono=x.mean(axis=1);n=4096;hop=480
frames=np.lib.stride_tricks.sliding_window_view(mono,n)[::hop]
spec=np.abs(np.fft.rfft(frames*np.hanning(n),axis=1))**2
freq=np.fft.rfftfreq(n,1/rate);time=(np.arange(len(spec))*hop+n/2)/rate
rms=np.sqrt(np.mean(frames**2,axis=1));lowmid=spec[:,(freq>=40)&(freq<2000)].sum(axis=1)/np.maximum(spec.sum(axis=1),1e-20)
centroid=(spec*freq).sum(axis=1)/np.maximum(spec.sum(axis=1),1e-20)
windows=[]
for start in np.arange(0,len(x)/rate-3+.0001,.05):
 a=int(round(start*rate));clip=x[a:a+144000];sel=(time>=start+.05)&(time<start+2.85)
 db=20*np.log10(np.maximum(rms[sel],1e-9));coverage=np.mean(db>-35)
 score=float(np.median(db)+8*np.mean(lowmid[sel])+4*coverage-.1*np.std(db))
 windows.append(dict(offset=round(float(start),3),score=score,rms_db=float(20*np.log10(np.sqrt(np.mean(clip**2)))),peak_db=float(20*np.log10(np.max(np.abs(clip)))),floor_db=float(np.quantile(db,.1)),lowmid_fraction=float(np.mean(lowmid[sel])),centroid_hz=float(np.median(centroid[sel]))))
windows.sort(key=lambda z:z['score'],reverse=True)
result=dict(sample_rate=rate,frames=len(x),seconds=len(x)/rate,peak_db=float(20*np.log10(np.max(np.abs(x)))),candidates=windows[:8])
(p/'source-analysis.json').write_text(json.dumps(result,indent=2))
fig,ax=plt.subplots(3,1,figsize=(11,7),sharex=True);t=np.arange(len(x))/rate
ax[0].plot(t[::48],x[::48,0],lw=.5,label='left');ax[0].plot(t[::48],x[::48,1],lw=.5,alpha=.5,label='right');ax[0].set_ylabel('amplitude');ax[0].legend(loc='upper right')
ax[1].plot(time,20*np.log10(np.maximum(rms,1e-9)));ax[1].set_ylabel('mono RMS dBFS')
ax[2].pcolormesh(time,freq,10*np.log10(np.maximum(spec.T,1e-12)),shading='auto',cmap='magma',vmin=-45,vmax=25);ax[2].set_ylim(20,8000);ax[2].set_yscale('log');ax[2].set_ylabel('Hz');ax[2].set_xlabel('seconds')
for a in ax:a.grid(alpha=.2)
fig.tight_layout();fig.savefig(p/'source-analysis.png',dpi=130)
print(json.dumps(result,indent=2))
