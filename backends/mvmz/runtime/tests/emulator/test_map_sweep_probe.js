const assert = require('node:assert/strict');
const fs = require('node:fs'), vm = require('node:vm');
let now=1000, restores=0, stops=0, request=null, output, transfers=[];
function Scene_Base() {}
Scene_Base.prototype.initialize=function(){};
Scene_Base.prototype.start=function(){};
function Game_Map() {}
Game_Map.prototype.setup=function(){};
function Scene_Map() { this._started=true; this.isFading=()=>false; }
const scene=new Scene_Map();scene.isBusy=()=>true;
const p={x:1,y:1,isTransferring:()=>false,canMove:()=>true,requestMapReload(){},
 reserveTransfer(map,x,y,d,f) {transfers.push([map,x,y,d,f]); context.$gameMap.id=map;this.x=x;this.y=y;}};
const context=vm.createContext({Date:{now:()=>now},Scene_Map,Game_Map,Scene_Base,
 SceneManager:{_scene:scene,isSceneChanging(){return !!this.next;},updateMain(){if(this.next){const next=this.next;this.next=null;this._scene=next===Scene_Map?scene:new next();if(next!==Scene_Map)this._scene.start();else context.Game_Map.prototype.setup.call(context.$gameMap,context.$gameMap.id);}},catchException(){},goto(next){this.next=next;}},
 $gamePlayer:p,$gameMap:{id:1,mapId(){return this.id;},events:()=>[],isValid(x,y){return x<10&&y<10;}},
 $gameMessage:{_texts:[],clear(){}},$dataMapInfos:[null,{},{}],
 AudioManager:{stopAll(){stops++;}},JsonEx:JSON,
 DataManager:{makeSaveContents:()=>({seed:true}),extractSaveContents(s){assert.equal(s.seed,true);restores++;}},
 require:()=>({existsSync:()=>!!request,readFileSync:()=>JSON.stringify(request),unlinkSync(){request=null;},writeFileSync(_,s){output=JSON.parse(s);}})
});
vm.runInContext(fs.readFileSync(__dirname+'/map_sweep_probe.js','utf8'),context);
function step(){now+=300;context.SceneManager.updateMain();}
request={seq:1,map:2,x:3,y:4,dwell:1};step();assert.equal(scene.isBusy(),false);assert.equal(restores,0);step();assert.equal(restores,1);step();
assert.equal(output.phase,'dwelling');assert.deepEqual(transfers[0],[2,3,4,2,0]);
for(let i=0;i<60;i++)step();assert.equal(output.phase,'complete');
request={seq:2,map:1,x:1,y:1,dwell:1};step();step();step();
assert.equal(restores,2);assert.equal(stops,2);
context.SceneManager.isSceneChanging=()=>true;step();assert.equal(output.phase,'departing');
context.SceneManager.isSceneChanging=()=>false;
context.$gameMap.id=2;step();assert.equal(output.phase,'redirected');
request={seq:3,map:88,x:1,y:1,dwell:1};step();assert.equal(output.phase,'error');
assert.equal(restores,2);
request={seq:4,map:1,x:99,y:1,dwell:1};step();step();step();assert.equal(output.phase,'error');
context.SceneManager.catchException(new Error('engine failure'));assert.equal(output.phase,'engine-error');assert.match(output.error,/engine failure/);
console.log('map sweep checkpoint/transfer/dwell/redirect/bounds PASS');
