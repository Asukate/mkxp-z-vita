(function(){
var seed=1357911; Math.random=function(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;};
if (typeof StorageManager!=='undefined') {
  ['save','remove','backup','restoreBackup','cleanBackup','saveToLocalFile','removeLocalFile'].forEach(function(k){StorageManager[k]=function(){console.log('[fh] skipped storage '+k);};});
}
if (typeof DataManager!=='undefined'){DataManager.saveGame=function(){return false;};}
})();
// F&H MV gameplay benchmark. Inject after plugins, before onload, without profile_hooks.
// Starts with an isolated fixture, then drives MV's real Input and measures the actual
// scene and render calls. No healing, revivals, forced outcomes, or scene pushes for menus.
(function (G) {
'use strict';
var sm=G.SceneManager, input=G.Input, start=now(), phase='', cur, done=false, t=0, held='', next=0;
var is2=false, a,b,boss, bad=[], walked=0, menus=0, nActor=0, nFoe=0, applied=0, nTarget=0;
var menuStep=0, seen='', lastInput='', route=0, stepAt=0, x0=0, y0=0, nextBeat=0, bt=false;
function now(){return G.performance.now();}
function log(s){ console.log('[fh] '+s); }
function round(v){return Math.round(v*100)/100;}
function scene(){return sm._scene&&sm._scene.constructor.name;}
function mid(){return G.$gameMap?$gameMap.mapId():0;}
function pos(){return mid()+':'+($gamePlayer?$gamePlayer.x+','+$gamePlayer.y:'-');}
function hp(){return G.$gameParty?$gameParty.members().map(function(a){return a.actorId()+':'+a.hp+'/'+a.mp;}).join(','):'';}
function startPhase(id){
  if(cur)report();
  phase=id;cur={ms:now(),u:0,fr:0,up:0,draw:0,last:0,ft:[],hw:[],px:pos(),steps:0};
  next=t+6;log('begin '+id+' scene='+scene()+' pos='+pos());
}
function pct(v,p){return v.length?round(v[Math.ceil(p*v.length)-1]):0;}
function report(){
  var c=cur,ms=now()-c.ms,sort=function(x,y){return x-y;};
  c.ft.sort(sort);c.hw.sort(sort);
  log('phase '+phase+' ms='+Math.round(ms)+' frames='+c.fr+' updates='+c.u+' fps='+round(c.fr*1000/ms)+' ups='+round(c.u*1000/ms)+
      ' jsUpdateMs='+round(c.up/(c.u||1))+' renderMs='+round(c.draw/(c.fr||1))+' p95='+pct(c.ft,.95)+' p99='+pct(c.ft,.99)+
      ' gt20='+c.ft.filter(function(x){return x>20;}).length+' gt33='+c.ft.filter(function(x){return x>33.34;}).length+
      ' max='+pct(c.ft,1)+' hw95='+pct(c.hw,.95)+' scene='+scene()+' from='+c.px+' pos='+pos()+' steps='+c.steps+' hp='+hp());
  cur=null;
}
function release(){if(held)input._currentState[held]=false;held='';}
function key(k,pause){held=k;input._currentState[k]=true;next=t+pause;}
function finish(reason){
  if(done)return;
  done=true;release();
  if(cur)report();
  if(reason)bad.push(reason);
  log('COMPLETE game='+(is2?2:1)+' status='+(bad.length?'FAIL':'OK')+' ms='+Math.round(now()-start)+' walked='+walked+' menus='+menus+
      ' troop='+boss+' actorActions='+nActor+' foeActions='+nFoe+' impacts='+applied+' targets='+nTarget+' errors='+bad.join(','));
  G.__hrpgBenchDone=true;
}
function ready(){return sm._sceneStarted&&!sm.isSceneChanging()&&sm._scene&&!(sm._scene._fadeDuration>0);}
function active(w){return w&&w.visible&&w.active&&w.openness===255;}
function select(w,symbol){
  var i=w._list.findIndex(function(c){return c.symbol===symbol&&c.enabled;});
  if(i<0)return false;
  key(i===w.index()?'ok':i>w.index()?'down':'up',10);
  return true;
}
function browse(sc,name){
  if(name!==seen){seen=name; log('menu '+name+' step='+menuStep);next=t+18;return;}
  if(t<next)return;
  if(name==='Scene_Map'){
    if(menuStep===6){
      rounds++;
      log('menu11 returned cycle='+rounds+' map='+mid()+' visits='+menus+' snapshots='+snaps+' screenReads='+reads);
      if(mid()!==11 || menus!==rounds*2)return finish('route');
      if(rounds===limit)return finish();
      seen='';menuStep=0;startPhase('stay_'+rounds);
    }else key('escape',18);
  }else if(name==='Scene_Menu'){
    if(active(sc._statusWindow)){key('ok',12);return;}
    if(!active(sc._commandWindow))return;
    if(menuStep===6){key('escape',12);return;}
    if(!select(sc._commandWindow,menuStep<3?'item':'skill'))finish('missing-menu-command');
  }else if(name==='Scene_Item'||name==='Scene_Skill'){
    var base=name==='Scene_Item'?0:3;
    if(menuStep===base){menus++;menuStep++;key(name==='Scene_Item'?'right':'ok',12);}
    else if(menuStep===base+1){menuStep++;key(name==='Scene_Item'?'left':'down',12);}
    else {menuStep=base+3;key('escape',12);}
  }else finish('unexpected-menu-'+name);
}

var rounds=0,limit=8,snaps=0,reads=0;
boss=0;
function observe(o,k,report){
 if(!o || typeof o[k]!=='function')return;
 var prev=o[k];
 o[k]=function(){
   if(!cur || !report(arguments))return prev.apply(this,arguments);
   var ms=now();
   log('menu11 begin '+k+' screen='+Graphics.width+'x'+Graphics.height+' scene='+scene()+' cycle='+(rounds+1));
   try{return prev.apply(this,arguments);}
   finally{log('menu11 end '+k+' ms='+round(now()-ms));}
 };
}
observe(sm,'snapForBackground',function(){snaps++;return true;});
observe(G.CanvasRenderingContext2D&&G.CanvasRenderingContext2D.prototype,'getImageData',function(args){
 if(args[2]!==Graphics.width || args[3]!==Graphics.height)return false;
 reads++;return true;
});
function tick(){
 if(done)return;
 release();t++;
 var sc=sm._scene,name=scene();
 if(now()-start>230000)return finish('timeout-'+phase);
 if(!ready())return;
 if(!phase){
   if(name!=='Scene_PretitleMap'&&name!=='Scene_Title')return;
   if(/termina/i.test($dataSystem.gameTitle))return finish('wrong-game');
   DataManager.setupNewGame();$gamePlayer.setTransparent(false);$gameSystem.enableMenu();
   $gameParty.addActor(3);
   $gameParty.members().forEach(function(actor){actor.learnSkill(12);});
   [28,31].forEach(function(i){$gameParty.gainItem($dataItems[i],2);});
   $gamePlayer.reserveTransfer(11,10,8,2,0);
   startPhase('transfer_m11');sm.goto(Scene_Map);return;
 }
 if(mid()!==11 && phase!=='transfer_m11')return finish('left-map');
 if(phase.indexOf('menu11_')===0){
   if(cur.u>800)return finish('menu-stuck');
   return browse(sc,name);
 }
 if(t>=next&&G.$gameMessage&&$gameMessage.isBusy()){key('ok',12);return;}
 if(name!=='Scene_Map'||mid()!==11||$gamePlayer.isTransferring()||!$gamePlayer.canMove())return;
 if(phase==='transfer_m11')startPhase('stay_0');
 else if(cur.u>=45)startPhase('menu11_'+(rounds+1));
}
var old=sm.updateInputData, update=sm.updateScene, render=sm.renderScene;
sm.updateInputData=function(){
  try{tick();}catch(e){log('error '+String(e)+' '+String(e.stack).slice(0,360));finish('driver-error');}
  return old.apply(this,arguments);
};
sm.updateScene=function(){
  if(!cur)return update.apply(this,arguments);
  var ts=now(),r=update.apply(this,arguments);cur.u++;cur.up+=now()-ts;return r;
};
sm.renderScene=function(){
  if(!cur)return render.apply(this,arguments);
  var ts=now(),r=render.apply(this,arguments),after=now();
  cur.draw+=after-ts;
  if(sm._sceneStarted&&Graphics._rendered!==false){
    cur.fr++;if(cur.last){cur.ft.push(after-cur.last);if(G.__hrpgLastFrameUs)cur.hw.push(G.__hrpgLastFrameUs()/1000);}
    cur.last=after;
  }
  return r;
};
log('armed #59 map 11 menu loop');
})(window);
