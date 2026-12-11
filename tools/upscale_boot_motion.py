#!/usr/bin/env python3
"""Offline deterministic 2x Real-ESRGAN, blended with original Lanczos, then 1080p.
Model (BSD-3-Clause): https://huggingface.co/SceneWorks/real-esrgan-onnx
Download the model separately; hash is pinned. Weights are not shipped on Pi.
"""
import argparse, hashlib
from pathlib import Path
from PIL import Image
import numpy as np, onnxruntime as ort
P=argparse.ArgumentParser(__doc__);P.add_argument('gif',type=Path);P.add_argument('model',type=Path);P.add_argument('out',type=Path);a=P.parse_args()
assert hashlib.sha256(a.model.read_bytes()).hexdigest()=='7115ba92e8a1bfa63d68558ef006ef3d91273a068d321b1439f8bb1c9179002c'
assert hashlib.sha256(a.gif.read_bytes()).hexdigest()=='c0d5c4e0c7b51cc810c77d451030492e80caf5032f402d355e49fd78cf6d9f41'
a.out.mkdir(parents=True,exist_ok=True);o=ort.SessionOptions();o.intra_op_num_threads=8;o.inter_op_num_threads=1;o.execution_mode=ort.ExecutionMode.ORT_SEQUENTIAL
s=ort.InferenceSession(str(a.model),sess_options=o,providers=['CPUExecutionProvider']);im=Image.open(a.gif);assert im.n_frames==30 and im.size==(640,360)
for i in range(30):
    im.seek(i);assert im.info.get('duration')==100;raw=im.convert('RGB');x=np.asarray(raw).astype(np.float32)/255
    v=s.run(None,{s.get_inputs()[0].name:x.transpose(2,0,1)[None]})[0][0].transpose(1,2,0);assert v.shape==(720,1280,3)
    v=np.clip(v*255,0,255);l=np.asarray(raw.resize((1280,720),Image.Resampling.LANCZOS),dtype=np.float32)
    mix=np.clip(l+0.65*np.clip(v-l,-32,32),0,255).round().astype(np.uint8)
    Image.fromarray(mix).resize((1920,1080),Image.Resampling.LANCZOS).save(a.out/f'{i:02d}.png',compress_level=3)
    print(f'frame {i+1}/30')
