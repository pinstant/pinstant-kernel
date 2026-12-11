#!/usr/bin/env python3
"""Loopback-only viewer UI fixture. Sends no audible PCM; records counts only. GPL-2.0+."""
from pathlib import Path
import base64,hashlib,http.server,io,json,struct
from PIL import Image,ImageDraw
ROOT=Path(__file__).resolve().parents[2]
TOKEN='0'*64
stats={'screen_connections':0,'audio_connections':0,'audio_closed':0}
im=Image.new('RGB',(960,540),(20,24,36));d=ImageDraw.Draw(im)
for x in range(960):d.line((x,0,x,539),fill=(20+x//12,24+x//24,70+x//16))
d.text((40,40),'Local viewer fixture - no Pi connection',fill='white')
b=io.BytesIO();im.save(b,format='PNG');picture=b.getvalue()
class Handler(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def frame(self,op,payload):
  n=len(payload);header=bytes([0x80|op,n]) if n<126 else bytes([0x80|op,126])+struct.pack('>H',n)
  self.wfile.write(header+payload);self.wfile.flush()
 def do_GET(self):
  if self.path=='/view':
   page=(ROOT/'src/net/view.html').read_bytes();self.send_response(200);self.send_header('Content-Type','text/html; charset=utf-8');self.send_header('Content-Length',str(len(page)));self.end_headers();self.wfile.write(page);return
  if self.path=='/fixture-status':
   data=json.dumps(stats).encode();self.send_response(200);self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data);return
  if self.path not in ['/v1/view','/v1/view/audio']:self.send_error(404);return
  audio=self.path.endswith('/audio')
  key=self.headers.get('Sec-WebSocket-Key','');accept=base64.b64encode(hashlib.sha1((key+'258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
  self.send_response(101);self.send_header('Upgrade','websocket');self.send_header('Connection','Upgrade');self.send_header('Sec-WebSocket-Accept',accept);self.end_headers()
  authed=False
  try:
   while True:
    head=self.rfile.read(2)
    if len(head)!=2:break
    op=head[0]&15;masked=head[1]&128;n=head[1]&127
    if n==126:n=struct.unpack('>H',self.rfile.read(2))[0]
    if n==127:break
    if n>4096:break
    mask=self.rfile.read(4) if masked else b'';payload=self.rfile.read(n)
    if masked:payload=bytes(v^mask[i%4] for i,v in enumerate(payload))
    if op==8:self.frame(8,b'');break
    if not authed:
     if op!=1 or payload!=('auth '+TOKEN).encode():self.frame(8,struct.pack('>H',4001));break
     authed=True;stats['audio_connections' if audio else 'screen_connections']+=1
     self.frame(1,b'audio 1 48000 2 s16le 960' if audio else b'ok 1920 1080 960 540')
     if not audio:self.frame(2,picture)
    # Input and PCM are never recorded by this fixture.
  except (OSError,ValueError):pass
  finally:
   if audio and authed:stats['audio_closed']+=1
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Handler)
port=ROOT/'build/test_view_audio/browser-port.txt';port.parent.mkdir(parents=True,exist_ok=True);port.write_text(str(server.server_port)+'\n')
print('ready',server.server_port,flush=True);server.serve_forever()
