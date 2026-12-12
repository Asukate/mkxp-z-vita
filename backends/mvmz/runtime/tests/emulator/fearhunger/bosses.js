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
// Leave map RNG alone. Fix the seed at both encounter and battle start
// so map loading and variable scene-transition time cannot alter combat.
var seed=1357911, draws=0;
function random(){draws++;seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
function reseed(){draws=0;seed=1357911;Math.random=random;}
var startBattle=BattleManager.startBattle;
BattleManager.startBattle=function(){reseed();return startBattle.apply(this,arguments);};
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
      startPhase('transfer_m'+b[0]);
      $gamePlayer.reserveTransfer(b[0],b[1],b[2],2,0);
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
function walk(id){
  if(scene()!=='Scene_Map'||mid()!==id||$gamePlayer.isTransparent())return finish('walk-left-map-'+id);
  var p=$gamePlayer;
  if(x0!==p.x||y0!==p.y){cur.steps++;walked++;x0=p.x;y0=p.y;}
  if(cur.u>=270){
    if(p.isMoving())return;
    if(cur.steps<4)bad.push('no-walk-'+id);
    if(id===a[0])startPhase('menu_full');
    else{
      startPhase('battle_entry_'+boss);
      reseed();BattleManager.setup(boss,true,true);$gamePlayer.makeEncounterCount();sm.push(Scene_Battle);
    }
    return;
  }
  if(p.canMove()&&!p.isMoving()&&cur.u<248){
    // Use actual passability and loop back every three tiles to avoid accidental map changes.
    var dirs=[4,6,8,2],keys=['left','right','up','down'];
    var desired= Math.floor(cur.steps/3)%4;
    for(var i=0;i<4;i++){var j=(desired+i)%4;if(p.canPass(p.x,p.y,dirs[j])){key(keys[j],1);break;}}
  }
}
function battle(sc){
  if(!bt){bt=true;startPhase('battle_'+boss);}
  if(cur.u>=1500||($gameTroop.turnCount()>=3&&BattleManager._phase==='input')){
    if(!nActor||!nFoe||!applied||!nTarget)bad.push('insufficient-battle');
    return finish();
  }
  if(t<next)return;
  var ac=sc._actorCommandWindow, e=sc._enemyWindow;
  if(active(sc._partyCommandWindow)){select(sc._partyCommandWindow,'fight');return;}
  if(active(ac)){
    var cmd=['attack','skill','guard','attack'][nTarget%4];
    if(lastInput==='empty-skill')cmd='attack';
    if(!select(ac,cmd))select(ac,'attack');
    return;
  }
  if(active(sc._skillWindow)){
    var skill=sc._skillWindow;
    if(skill.item()&&skill.isCurrentItemEnabled()){key('ok',12);lastInput='skill';}
    else {key('escape',12);lastInput='empty-skill';}
    return;
  }
  if(active(e)){
    if(lastInput!=='target'&&e.maxItems()>1){key('down',12);lastInput='target';}
    else {nTarget++;key('ok',12);lastInput='ok';}
    return;
  }
  key('ok',12);
}
function tick(){
  if(done)return;
  release(); t++;
  var sc=sm._scene,name=scene(),wall=now()-start;
  if(wall>205000)return finish('timeout-'+phase);
  if(wall>nextBeat){nextBeat=wall+12000;log('beat '+(phase||'boot')+' '+name+' t='+t+' pos='+pos()+' b='+BattleManager._phase+' hp='+hp());}
  if(!ready())return;
  if(!phase){
    if(name!=='Scene_PretitleMap'&&name!=='Scene_Title')return;
    is2=/termina/i.test($dataSystem.gameTitle);
    a=is2?[14,19,20]:[5,43,45];b=is2?[39,30,34]:[80,13,13];boss=is2?219:135;
    log('fixture '+$dataSystem.gameTitle+' version='+$dataSystem.versionId+' troop='+$dataTroops[boss].name);
    DataManager.setupNewGame();
    $gamePlayer.setTransparent(false);$gameSystem.enableMenu();
    $gameParty.addActor(3);
    $gameParty.members().forEach(function(actor){actor.learnSkill(12);});
    [28,31].forEach(function(i){$gameParty.gainItem($dataItems[i],2);});
    $gamePlayer.reserveTransfer(a[0],a[1],a[2],2,0);
    startPhase('transfer_m'+a[0]);sm.goto(Scene_Map);return;
  }
  if(phase.indexOf('battle')===0){
    if(name==='Scene_Battle')return battle(sc);
    if(bt){
      if(!nActor||!nFoe||!applied||!nTarget)bad.push('insufficient-battle');
      return finish();
    }
    return;
  }
  if(phase==='menu_full'){
    if(cur.u>800)return finish('menu-stuck');
    return browse(sc,name);
  }
  if(t>=next&&G.$gameMessage&&$gameMessage.isBusy()){key('ok',12);return;}
  if(phase.indexOf('transfer')===0){
    if(name==='Scene_Map'&&phase==='transfer_m'+mid()&&!$gamePlayer.isTransferring()&&$gamePlayer.canMove()){
      startPhase('still_m'+mid());x0=$gamePlayer.x;y0=$gamePlayer.y;
    }
    return;
  }
  if(phase.indexOf('still')===0){
    if(cur.u>=90)startPhase('walk_m'+mid());
    return;
  }
  if(phase.indexOf('walk')===0)return walk(phase==='walk_m'+a[0]?a[0]:b[0]);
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
var startAction=BattleManager.startAction,apply=Game_Action.prototype.apply;
BattleManager.startAction=function(){
  var subject=this._subject, action=subject&&subject.currentAction();
  if(bt&&action&&action.item()){
    var who=subject.isActor()?'P'+subject.actorId():'E'+subject.enemyId();
    if(subject.isActor())nActor++;else nFoe++;
    if(nActor+nFoe<=16)log('action turn='+$gameTroop.turnCount()+' '+who+' skill='+action.item().id+' target='+action._targetIndex+' rng='+draws);
  }
  return startAction.apply(this,arguments);
};
Game_Action.prototype.apply=function(target){
  var r=apply.apply(this,arguments);if(bt)applied++;return r;
};
log('armed MV input v3');
})(window);
