// GPL-2.0-or-later. Execute the actual inline browser player with deterministic Web Audio/socket fakes.
const fs=require('fs'),vm=require('vm'),assert=require('assert');
const html=fs.readFileSync('src/net/view.html','utf8');
const code=html.split('// BEGIN AUDIO PLAYER')[1].split('// END AUDIO PLAYER')[0];
const sandbox={ArrayBuffer,DataView,Set,Error};vm.createContext(sandbox);vm.runInContext('// BEGIN AUDIO PLAYER'+code+';this.Player=PinstantAudio;',sandbox);
class Context {
 constructor(){this.state='suspended';this.currentTime=0;this.nodes=[];this.destination={};}
 resume(){this.state='running';return Promise.resolve();}
 close(){this.state='closed';return Promise.resolve();}
 createBuffer(ch,n,rate){assert.equal(ch,2);assert.equal(n,960);assert.equal(rate,48000);const data=[new Float32Array(n),new Float32Array(n)];return {data,getChannelData:i=>data[i]};}
 createBufferSource(){const node={connect(){},disconnect(){this.disconnected=true;},stop(){this.stopped=true;},start(t){this.when=t;}};this.nodes.push(node);return node;}
}
class Socket {constructor(){this.readyState=1;this.sent=[];}send(s){this.sent.push(s);}close(){this.closed=true;}}
function packet(seq,flags=0){const b=new ArrayBuffer(3872),d=new DataView(b);d.setUint32(0,0x44554150,true);d.setUint32(4,seq,true);d.setUint32(8,48000,true);d.setUint16(12,2,true);d.setUint16(14,16,true);d.setUint32(16,960,true);d.setUint32(20,flags,true);for(let i=0;i<960;i++){d.setInt16(32+i*4,-32768,true);d.setInt16(34+i*4,32767,true);}return b;}
(async()=>{
 let context,socket;
 const player=new sandbox.Player({createContext:()=>context=new Context(),createSocket:()=>socket=new Socket()});
 await player.start('ws://fixture/v1/view/audio','0'.repeat(64));socket.onopen();assert(socket.sent[0].startsWith('auth '));
 socket.onmessage({data:'audio 1 48000 2 s16le 960'});socket.onmessage({data:packet(0)});
 let node=context.nodes.at(-1);assert.equal(node.buffer.data[0][0],-1);assert.equal(node.buffer.data[1][0],32767/32768);assert.equal(node.when,.04);
 node.onended();assert.equal(socket.sent.at(-1),'a');assert.equal(player.sources.size,0);
 for(let i=1;i<=20;i++){socket.onmessage({data:packet(i)});assert(player.sources.size<=4);assert(player.nextTime<=context.currentTime+.150001);}
 const old=context.nodes.at(-1),oldEnd=old.onended,oldMessage=socket.onmessage,oldSocket=socket;
 player.stop();assert(old.stopped && context.state==='closed' && oldSocket.closed);const ackCount=oldSocket.sent.length;oldEnd();assert.equal(oldSocket.sent.length,ackCount);
 await player.start('ws://fixture/v1/view/audio','1'.repeat(64));socket.onmessage({data:'audio 1 48000 2 s16le 960'});oldMessage({data:packet(99)});assert.equal(player.sources.size,0);
 socket.onmessage({data:packet(0xffffffff)});socket.onmessage({data:packet(0)});assert(player.ctx); // sequence wraps normally
 socket.onmessage({data:packet(8,1)});assert.equal(player.sources.size,1);
 const malformed=packet(9);new DataView(malformed).setUint32(16,961,true);socket.onmessage({data:malformed});assert.equal(player.ctx,null);assert(socket.closed);
 await player.start('ws://fixture/v1/view/audio','2'.repeat(64));socket.onmessage({data:packet(0)});assert.equal(player.ctx,null); // no PCM before auth
 let resolveResume;context=new Context();context.resume=()=>new Promise(r=>resolveResume=r);
 const pending=new sandbox.Player({createContext:()=>context,createSocket:()=>{throw Error('socket created after mute');}});
 const starting=pending.start('ws://fixture','3'.repeat(64));pending.stop();resolveResume();await starting;assert.equal(pending.ctx,null);
 await player.start('ws://fixture','4'.repeat(64));context.state='suspended';context.onstatechange();assert.equal(player.ctx,null);
 console.log('PASS browser audio: explicit start, PCM/timing, bounded sources/latency, played credits, mute cleanup, stale sessions, sequence wrap/gap, bad/auth-first packets, pending resume and suspended context');
})().catch(e=>{console.error(e);process.exit(1);});
