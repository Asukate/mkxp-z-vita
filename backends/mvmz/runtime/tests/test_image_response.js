const fs = require('fs');
const vm = require('vm');
const assert = require('assert/strict');
// node test_image_response.js /path/to/MV/www/js
// Exercise the installed MV decoder against synthetic input without persisting game data.
const path = require('path');
const fc = path.join(process.argv[2], 'rpg_core.js');
const source = fs.readFileSync(fc,'utf8').match(/function Decrypter\(\) \{[\s\S]+?(?=function ResourceHandler\(\))/)[0];
const engine = fs.readFileSync(path.join(__dirname, '../src/mv_logic_fast.js'), 'utf8');
const patch = engine.slice(engine.indexOf('var origDecryptImg ='),engine.indexOf('Decrypter.decryptImg.__hrpgUrlTagged = true;'));
assert.ok(patch.includes('tryEarlyImage'));
const boot = [
    source,
    "function srcLet(fn){return String(fn).replace(/\\s+/g,'')}",
    // The Vita shim installs three native bindings. Simulate their signatures
    // in this realm only. A plugin wrapping one must trigger the fallback.
    `const native = new Map([[XMLHttpRequest,'XMLHttpRequest'],[XMLHttpRequest.prototype.open,'open'],[XMLHttpRequest.prototype.send,'send']]);
    const original = Function.prototype.toString;
    Function.prototype.toString=function(){
      return native.has(this) ? 'function ' + native.get(this) + '() { [native code] }' : original.call(this);
    };`,
    patch,
].join('\n');
let passed=0;
for(const kind of ['success','loader','onerror','replaceDecrypt','replaceSlice','modifiedXhr','badHeader','preloadPlugin','noTransfer','httpError']) {
  const pending=[],captured=[],logs=[],calls=[];
  function XHR(){pending.push(this)}
  XHR.prototype.open=function(method,url){logs.push([method,url])};
  XHR.prototype.send=function(){calls.push('send')};
  const scope={
    XMLHttpRequest:XHR, Bitmap:function(){}, $dataSystem:{encryptionKey:'aa'.repeat(16)},
    window:{URL:{createObjectURL(blob){captured.push(blob.v[0]);return 'blob:test'}}},
    Blob:function(v){this.v=v}
  };
  scope.Bitmap.prototype._onLoad=function(){};
  scope.Bitmap.prototype._onError=function(){};
  vm.createContext(scope);
  let code = boot;
  if(kind==='preloadPlugin') code = code.replace('var origDecryptImg =', 'var old=XMLHttpRequest.prototype.send; XMLHttpRequest.prototype.send=function(){old.call(this)}; var origDecryptImg =');
  if(kind==='noTransfer') code = code.replace('var origDecryptImg =', 'ArrayBuffer.prototype.transfer=undefined; var origDecryptImg =');
  vm.runInContext(code,scope);
  assert.equal(typeof scope.tryEarlyImage, ['preloadPlugin','noTransfer'].includes(kind) ? 'undefined' : 'function');
  const b={_image:{addEventListener(k){calls.push(k)}},_onError(){calls.push('onerror')}};
  if(kind==='loader')b._loader=()=>calls.push('loader');
  if(kind==='modifiedXhr')XHR.prototype.send=function(){calls.push('other')};
  if(kind==='replaceSlice')scope.Decrypter.cutArrayHeader=function(value,len){return value.slice(len)};
  scope.Decrypter.decryptImg('test.png',b);
  const req=pending[0]; assert.deepEqual(logs,[['GET','test.rpgmvp']]); assert.equal(req.responseType,'arraybuffer');
  if(kind==='onerror'||kind==='loader'){req.onerror();assert.deepEqual(calls,['send',kind]);passed++;continue}
  const bytes=vm.runInContext('new Uint8Array(48)',scope);
  if(kind!=='badHeader')bytes.set(Buffer.from('5250474d560000000003010000000000','hex'));
  for(let i=0;i<32;i++)bytes[16+i]=i;
  req.response=bytes.buffer;req.status=200;
  if(kind==='replaceDecrypt')scope.Decrypter.decryptArrayBuffer=value=>value.slice(16);
  if(kind==='httpError'){req.status=404;req.onload();assert.equal(bytes.length,48);assert.equal(captured.length,0);passed++;continue}
  if(kind==='badHeader'){assert.throws(()=>req.onload(), /Header is wrong/);assert.equal(bytes.length,48);passed++;continue}
  req.onload();
  assert.equal(bytes.length,kind==='success'?0:48);
  assert.equal(captured.length,1);
  assert.deepEqual(Array.from(new Uint8Array(captured[0])),Array.from({length:32},(_,i)=>i^(i<16&&kind!=='replaceDecrypt'?170:0)));
  assert.deepEqual(calls,[kind==='modifiedXhr'?'other':'send','load','error']);
  passed++;
}
console.log('Passed',passed,'image callback cases');
