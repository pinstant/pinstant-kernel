// Exercise the actual shipped sign-in controller, without browser credentials.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const html = fs.readFileSync(require('node:path').join(__dirname, '../../src/net/view.html'), 'utf8');
const source = html.split('// BEGIN ACCOUNT SIGN-IN')[1].split('\n').slice(1).join('\n').split('// END ACCOUNT SIGN-IN')[0];
const Controller = vm.runInNewContext(source + '\nPinstantAccountSignin', {URLSearchParams, setTimeout, clearTimeout});
const origin = 'http://192.168.0.10:7800';
const device = 'ab'.repeat(32), nonce = 'cd'.repeat(32), signature = 'ef'.repeat(32), token = '12'.repeat(32);
const grant = {type:'pinstant-view-grant', scope:'view', origin, device, nonce, signature};
function fixture() {
  const popup = {closed:false, location:{}, close(){this.closed=true;}};
  const calls=[], successes=[], errors=[]; let expire;
  const c = new Controller({origin, open:()=>popup,
    fetch:async(url, options)=>{calls.push({url, options});return {ok:true,json:async()=>url.endsWith('start')?
      {ok:true,store:'https://pinstant.ezmuze.co.uk',device,nonce}:{ok:true,scope:'view',token}};},
    success:t=>successes.push(t),error:e=>errors.push(e),timer:f=>{expire=f;return 1;},clear:()=>{}});
  return {c,popup,calls,successes,errors,expire:()=>expire()};
}
const event = f => ({origin:'https://pinstant.ezmuze.co.uk',source:f.popup,data:grant});
(async()=>{
  let f=fixture(); await f.c.start();
  assert.equal(f.calls.length,1); assert(f.popup.location.href.startsWith('https://pinstant.ezmuze.co.uk/viewer/authorize?'));
  for(const bad of [
    {...event(f),origin:'https://evil.example'}, {...event(f),source:{}},
    ...['type','scope','origin','device','nonce','signature'].map(k=>({...event(f),data:{...grant,[k]:'bad'}}))
  ]) await f.c.receive(bad);
  assert.equal(f.calls.length,1);assert.equal(f.successes.length,0);
  await f.c.receive(event(f)); await f.c.receive(event(f));
  assert.equal(f.calls.length,2);assert.deepEqual(f.successes,[token]);assert(f.popup.closed);
  assert(!JSON.stringify(f.calls).includes('password'));
  f=fixture();await f.c.start();f.expire();await f.c.receive(event(f));assert.equal(f.calls.length,1);assert(f.popup.closed);
  f=fixture();await f.c.start();let resolve;
  f.c.fetch=()=>new Promise(r=>{resolve=r;});const pending=f.c.receive(event(f));f.c.cancel();
  resolve({ok:true,json:async()=>({ok:true,scope:'view',token})});await pending;assert.equal(f.successes.length,0);
  f=fixture();f.c.open=()=>null;await f.c.start();assert.equal(f.calls.length,0);assert.match(f.errors[0],/Allow/);
  f=fixture();f.c.fetch=async()=>{throw Error('offline');};await f.c.start();assert(f.popup.closed);assert.equal(f.successes.length,0);
  f=fixture();await f.c.start();f.c.fetch=async()=>({ok:true,json:async()=>({ok:true,scope:'admin',token})});
  await f.c.receive(event(f));assert.equal(f.successes.length,0);assert(f.popup.closed);
  // Native browser timer functions reject a controller as their receiver.
  const nativeTimer=function(){assert.equal(this?.pending,undefined);return 1;};
  const NativeController=vm.runInNewContext(source+'\nPinstantAccountSignin',
    {URLSearchParams,setTimeout:nativeTimer,clearTimeout:nativeTimer});
  f=fixture();const native=new NativeController({origin,open:()=>f.popup,fetch:f.c.fetch,success:()=>{},error:e=>f.errors.push(e)});
  await native.start();assert(native.pending);native.cancel();
  console.log('PASS shipped account controller: popup/origin/binding checks, one use, expiry, cancellation, blocked popup, failed request and scope');
})().catch(e=>{console.error(e);process.exitCode=1;});
