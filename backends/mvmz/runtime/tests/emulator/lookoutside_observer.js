(function() {
 let ticks=0,frames=0,last=0,reportedError=false;
 function observe(sm) {
  try {
   const s=sm._scene,p=globalThis.$gamePlayer,m=globalThis.$gameMap,msg=globalThis.$gameMessage;
   const wins=[];const children=s&&s._windowLayer?s._windowLayer.children:[];
   for(let i=0;i<children.length;i++) {
    const w=children[i];if(!w.active)continue;
    const data=[],list=[];
    if(Array.isArray(w._data))for(let j=0;j<w._data.length&&j<12;j++)data.push(w._data[j]&&w._data[j].name);
    if(Array.isArray(w._list))for(let j=0;j<w._list.length;j++)list.push(w._list[j].name);
    wins.push({name:w.constructor.name,index:typeof w.index==='function'?w.index():w._index,open:w.openness,data:data,list:list});
   }
   const result={tick:++ticks,frame:frames,keysDown:typeof Input!=='undefined'&&Input._currentState?Object.keys(Input._currentState).filter(k=>Input._currentState[k]):[],time:Date.now(),scene:s?s.constructor.name:'none',ready:!!(s&&s._started&&(!s.isFading||!s.isFading())),map:m?m._mapId:0,x:p?p.x:0,y:p?p.y:0,dir:p?p._direction:0,moving:p?p.isMoving():false,canMove:p?p.canMove():false,text:msg?msg._texts.join('\n'):'',choices:msg?msg._choices:[],windows:wins,interpreter:m&&m._interpreter?{event:m._interpreter._eventId,index:m._interpreter._index,wait:m._interpreter._waitMode}:null};
   if(result.scene==='Scene_Map'&&result.ready&&p&&m&&[2,3].includes(m._mapId)) {
    result.targets=(m._mapId===2?[[8,3],[7,3],[8,9]]:[[7,4]]).map(t=>({x:t[0],y:t[1],direction:p.findDirectionTo(t[0],t[1])}));
    const neighbor=m.event(12);if(m._mapId===2&&neighbor)result.targets.push({x:neighbor.x+1,y:neighbor.y,direction:p.findDirectionTo(neighbor.x+1,neighbor.y)});
    result.events=m.events().filter(e=>e.event()&&[1,3,7,12,55].includes(e.eventId())).map(e=>({id:e.eventId(),name:e.event().name,x:e.x,y:e.y,trigger:e._trigger,erased:e._erased}));
   }
   require('fs').writeFileSync('ux0:/data/look_state.json',JSON.stringify(result));

  } catch(e) {if(!reportedError){reportedError=true;console.log('[look-observer] error '+e);}}
 }
 const original=SceneManager.updateMain;
 SceneManager.updateMain=function(){const r=original.apply(this,arguments);frames++;if(Date.now()-last>=250){last=Date.now();observe(this);}return r;};
})();
