// Installs the native C versions of hot stock RPG Maker MV methods
// (see mv_natives.h). Runs after main.js, so game plugins are already loaded.
// A group is swapped in only when its function is exactly stock MV; helper
// functions are passed only when stock too (otherwise null), and the natives
// call the game's own JS whenever a helper differs at call time.
(function() {
    var N = window.__mvNatives;
    if (!N || typeof Game_Event === 'undefined' || typeof Game_Map === 'undefined') return;

    var STOCK = {
        eventRefresh: "function(){varnewPageIndex=this._erased?-1:this.findProperPageIndex();if(this._pageIndex!==newPageIndex){this._pageIndex=newPageIndex;this.setupPage();}}",
        findProperPageIndex: "function(){varpages=this.event().pages;for(vari=pages.length-1;i>=0;i--){varpage=pages[i];if(this.meetsConditions(page)){returni;}}return-1;}",
        meetsConditions: "function(page){varc=page.conditions;if(c.switch1Valid){if(!$gameSwitches.value(c.switch1Id)){returnfalse;}}if(c.switch2Valid){if(!$gameSwitches.value(c.switch2Id)){returnfalse;}}if(c.variableValid){if($gameVariables.value(c.variableId)<c.variableValue){returnfalse;}}if(c.selfSwitchValid){varkey=[this._mapId,this._eventId,c.selfSwitchCh];if($gameSelfSwitches.value(key)!==true){returnfalse;}}if(c.itemValid){varitem=$dataItems[c.itemId];if(!$gameParty.hasItem(item)){returnfalse;}}if(c.actorValid){varactor=$gameActors.actor(c.actorId);if(!$gameParty.members().contains(actor)){returnfalse;}}returntrue;}",
        event: "function(){return$dataMap.events[this._eventId];}",
        switchesValue: "function(switchId){return!!this._data[switchId];}",
        variablesValue: "function(variableId){returnthis._data[variableId]||0;}",
        selfSwitchesValue: "function(key){return!!this._data[key];}",
        mapRefresh: "function(){this.events().forEach(function(event){event.refresh();});this._commonEvents.forEach(function(event){event.refresh();});this.refreshTileEvents();this._needsRefresh=false;}",
        refreshTileEvents: "function(){this.tileEvents=this.events().filter(function(event){returnevent.isTile();});}",
        mapEvents: "function(){returnthis._events.filter(function(event){return!!event;});}",
        commonEventRefresh: "function(){if(this.isActive()){if(!this._interpreter){this._interpreter=newGame_Interpreter();}}else{this._interpreter=null;}}",
        commonEventIsActive: "function(){varevent=this.event();returnevent.trigger===2&&$gameSwitches.value(event.switchId);}",
        commonEventEvent: "function(){return$dataCommonEvents[this._commonEventId];}",
        isTile: "function(){returnthis._tileId>0&&this._priorityType===0;}"
    };

    var current = {
        eventRefresh: Game_Event.prototype.refresh,
        findProperPageIndex: Game_Event.prototype.findProperPageIndex,
        meetsConditions: Game_Event.prototype.meetsConditions,
        event: Game_Event.prototype.event,
        switchesValue: Game_Switches.prototype.value,
        variablesValue: Game_Variables.prototype.value,
        selfSwitchesValue: Game_SelfSwitches.prototype.value,
        mapRefresh: Game_Map.prototype.refresh,
        refreshTileEvents: Game_Map.prototype.refreshTileEvents,
        mapEvents: Game_Map.prototype.events,
        commonEventRefresh: Game_CommonEvent.prototype.refresh,
        commonEventIsActive: Game_CommonEvent.prototype.isActive,
        commonEventEvent: Game_CommonEvent.prototype.event,
        isTile: Game_CharacterBase.prototype.isTile
    };

    var stock = {}, changed = [];
    Object.keys(STOCK).forEach(function(k) {
        var fn = current[k];
        var ok = typeof fn === 'function' &&
                 Function.prototype.toString.call(fn).replace(/\s+/g, '') === STOCK[k];
        stock[k] = ok ? fn : null;
        if (!ok) changed.push(k + (typeof fn === 'function' ?
            '=' + Function.prototype.toString.call(fn).replace(/\s+/g, '').slice(0, 60) : ''));
    });

    // Plugin case: Olivia_MetaControls (Fear & Hunger) wraps the switch and
    // variable reads (see mv_natives.cpp). Its source is obfuscated, so the
    // string-table calls are resolved before comparing.
    var OLIVIA_SW = "function(_0x27e59f){if($dataSystem[\"switches\"][_0x27e59f][\"match\"](/<(?:Global|GlobalMeta)>/i)){var_0x9fdd86=!!ConfigManager['getMetaControlsData'](0x0)[\"switches\"][_0x27e59f];this[\"_data\"][_0x27e59f]=_0x9fdd86;return_0x9fdd86;}elseif($dataSystem[\"switches\"][_0x27e59f][\"match\"](/<(?:Local|LocalMeta|Meta)>/i)){var_0x9fdd86=!!ConfigManager[\"getMetaControlsData\"]($gameSystem[\"getMetaID\"]())[\"switches\"][_0x27e59f];this[\"_data\"][_0x27e59f]=_0x9fdd86;return_0x9fdd86;}else{returnOlivia[\"MetaControls\"][\"___Game_Switches_value___\"][\"call\"](this,_0x27e59f);}}";
    var OLIVIA_VAR = "function(_0x1fc040){if($dataSystem[\"variables\"][_0x1fc040][\"match\"](/<(?:Global|GlobalMeta)>/i)){var_0x262fcb=ConfigManager[\"getMetaControlsData\"](0x0)[\"variables\"][_0x1fc040]||0x0;this[\"_data\"][_0x1fc040]=_0x262fcb;return_0x262fcb;}elseif($dataSystem[\"variables\"][_0x1fc040][\"match\"](/<(?:Local|LocalMeta|Meta)>/i)){var_0x262fcb=ConfigManager[\"getMetaControlsData\"]($gameSystem[\"getMetaID\"]())[\"variables\"][_0x1fc040]||0x0;this[\"_data\"][_0x1fc040]=_0x262fcb;return_0x262fcb;}else{returnOlivia[\"MetaControls\"][\"___Game_Variables_value___\"][\"call\"](this,_0x1fc040);}}";
    function deobfuscated(fn) {
        return Function.prototype.toString.call(fn).replace(/(_0x[0-9a-f]+)\('(0x[0-9a-f]+)'\)/g, function(m, f, k) {
            try { return typeof window[f] === 'function' ? JSON.stringify(window[f](k)) : m; } catch (e) { return m; }
        }).replace(/\s+/g, '');
    }
    var meta = typeof Olivia !== 'undefined' && Olivia && Olivia.MetaControls;
    if (meta && !stock.switchesValue && !stock.variablesValue &&
        typeof current.switchesValue === 'function' && typeof current.variablesValue === 'function' &&
        typeof meta.___Game_Switches_value___ === 'function' &&
        typeof meta.___Game_Variables_value___ === 'function' &&
        deobfuscated(current.switchesValue) === OLIVIA_SW &&
        deobfuscated(current.variablesValue) === OLIVIA_VAR &&
        String(meta.___Game_Switches_value___).replace(/\s+/g, '') === STOCK.switchesValue &&
        String(meta.___Game_Variables_value___).replace(/\s+/g, '') === STOCK.variablesValue) {
        stock.oliviaMeta = {
            holder: meta,
            switchesValue: current.switchesValue,
            variablesValue: current.variablesValue,
            switchesOrig: meta.___Game_Switches_value___,
            variablesOrig: meta.___Game_Variables_value___,
            // 0 = untagged name (stock read), 1 = <Global>/<Local> tag, 2 = not a string
            classify: function(names) {
                var G = /<(?:Global|Global Meta)>/i, L = /<(?:Local|Local Meta|Meta)>/i, out = [];
                if (!names || typeof names.length !== 'number') return out;
                for (var i = 0; i < names.length; i++) {
                    var n = names[i];
                    out.push(typeof n !== 'string' ? 2 : (G.test(n) || L.test(n)) ? 1 : 0);
                }
                return out;
            }
        };
        changed = changed.filter(function(c) { return !/^(switches|variables)Value/.test(c); });
    }

    // Sprite_Character.update and everything it calls (stock MV 1.6).
    var SPRITE_STOCK = {
        "Sprite.update": "function(){this.children.forEach(function(child){if(child.update){child.update();}});}",
        "Sprite.setFrame": "function(x,y,width,height){this._refreshFrame=false;varframe=this._frame;if(x!==frame.x||y!==frame.y||width!==frame.width||height!==frame.height){frame.x=x;frame.y=y;frame.width=width;frame.height=height;this._refresh();}}",
        "Sprite_Base.update": "function(){Sprite.prototype.update.call(this);this.updateVisibility();this.updateAnimationSprites();}",
        "Sprite_Base.updateVisibility": "function(){this.visible=!this._hiding;}",
        "Sprite_Base.updateAnimationSprites": "function(){if(this._animationSprites.length>0){varsprites=this._animationSprites.clone();this._animationSprites=[];for(vari=0;i<sprites.length;i++){varsprite=sprites[i];if(sprite.isPlaying()){this._animationSprites.push(sprite);}else{sprite.remove();}}}}",
        "Sprite_Base.isAnimationPlaying": "function(){returnthis._animationSprites.length>0;}",
        "Sprite_Character.update": "function(){Sprite_Base.prototype.update.call(this);this.updateBitmap();this.updateFrame();this.updatePosition();this.updateAnimation();this.updateBalloon();this.updateOther();}",
        "Sprite_Character.updateVisibility": "function(){Sprite_Base.prototype.updateVisibility.call(this);if(this._character.isTransparent()){this.visible=false;}}",
        "Sprite_Character.updateBitmap": "function(){if(this.isImageChanged()){this._tilesetId=$gameMap.tilesetId();this._tileId=this._character.tileId();this._characterName=this._character.characterName();this._characterIndex=this._character.characterIndex();if(this._tileId>0){this.setTileBitmap();}else{this.setCharacterBitmap();}}}",
        "Sprite_Character.isImageChanged": "function(){return(this._tilesetId!==$gameMap.tilesetId()||this._tileId!==this._character.tileId()||this._characterName!==this._character.characterName()||this._characterIndex!==this._character.characterIndex());}",
        "Sprite_Character.updateFrame": "function(){if(this._tileId>0){this.updateTileFrame();}else{this.updateCharacterFrame();}}",
        "Sprite_Character.updateCharacterFrame": "function(){varpw=this.patternWidth();varph=this.patternHeight();varsx=(this.characterBlockX()+this.characterPatternX())*pw;varsy=(this.characterBlockY()+this.characterPatternY())*ph;this.updateHalfBodySprites();if(this._bushDepth>0){vard=this._bushDepth;this._upperBody.setFrame(sx,sy,pw,ph-d);this._lowerBody.setFrame(sx,sy+ph-d,pw,d);this.setFrame(sx,sy,0,ph);}else{this.setFrame(sx,sy,pw,ph);}}",
        "Sprite_Character.characterBlockX": "function(){if(this._isBigCharacter){return0;}else{varindex=this._character.characterIndex();returnindex%4*3;}}",
        "Sprite_Character.characterBlockY": "function(){if(this._isBigCharacter){return0;}else{varindex=this._character.characterIndex();returnMath.floor(index/4)*4;}}",
        "Sprite_Character.characterPatternX": "function(){returnthis._character.pattern();}",
        "Sprite_Character.characterPatternY": "function(){return(this._character.direction()-2)/2;}",
        "Sprite_Character.patternWidth": "function(){if(this._tileId>0){return$gameMap.tileWidth();}elseif(this._isBigCharacter){returnthis.bitmap.width/3;}else{returnthis.bitmap.width/12;}}",
        "Sprite_Character.patternHeight": "function(){if(this._tileId>0){return$gameMap.tileHeight();}elseif(this._isBigCharacter){returnthis.bitmap.height/4;}else{returnthis.bitmap.height/8;}}",
        "Sprite_Character.updateHalfBodySprites": "function(){if(this._bushDepth>0){this.createHalfBodySprites();this._upperBody.bitmap=this.bitmap;this._upperBody.visible=true;this._upperBody.y=-this._bushDepth;this._lowerBody.bitmap=this.bitmap;this._lowerBody.visible=true;this._upperBody.setBlendColor(this.getBlendColor());this._lowerBody.setBlendColor(this.getBlendColor());this._upperBody.setColorTone(this.getColorTone());this._lowerBody.setColorTone(this.getColorTone());}elseif(this._upperBody){this._upperBody.visible=false;this._lowerBody.visible=false;}}",
        "Sprite_Character.updatePosition": "function(){this.x=this._character.screenX();this.y=this._character.screenY();this.z=this._character.screenZ();}",
        "Sprite_Character.updateAnimation": "function(){this.setupAnimation();if(!this.isAnimationPlaying()){this._character.endAnimation();}if(!this.isBalloonPlaying()){this._character.endBalloon();}}",
        "Sprite_Character.setupAnimation": "function(){if(this._character.animationId()>0){varanimation=$dataAnimations[this._character.animationId()];this.startAnimation(animation,false,0);this._character.startAnimation();}}",
        "Sprite_Character.isBalloonPlaying": "function(){return!!this._balloonSprite;}",
        "Sprite_Character.updateBalloon": "function(){this.setupBalloon();if(this._balloonSprite){this._balloonSprite.x=this.x;this._balloonSprite.y=this.y-this.height;if(!this._balloonSprite.isPlaying()){this.endBalloon();}}}",
        "Sprite_Character.setupBalloon": "function(){if(this._character.balloonId()>0){this.startBalloon();this._character.startBalloon();}}",
        "Sprite_Character.updateOther": "function(){this.opacity=this._character.opacity();this.blendMode=this._character.blendMode();this._bushDepth=this._character.bushDepth();}",
        "Game_CharacterBase.isTransparent": "function(){returnthis._transparent;}",
        "Game_CharacterBase.tileId": "function(){returnthis._tileId;}",
        "Game_CharacterBase.characterName": "function(){returnthis._characterName;}",
        "Game_CharacterBase.characterIndex": "function(){returnthis._characterIndex;}",
        "Game_CharacterBase.pattern": "function(){returnthis._pattern<3?this._pattern:1;}",
        "Game_CharacterBase.direction": "function(){returnthis._direction;}",
        "Game_CharacterBase.screenX": "function(){vartw=$gameMap.tileWidth();returnMath.round(this.scrolledX()*tw+tw/2);}",
        "Game_CharacterBase.screenY": "function(){varth=$gameMap.tileHeight();returnMath.round(this.scrolledY()*th+th-this.shiftY()-this.jumpHeight());}",
        "Game_CharacterBase.screenZ": "function(){returnthis._priorityType*2+1;}",
        "Game_CharacterBase.scrolledX": "function(){return$gameMap.adjustX(this._realX);}",
        "Game_CharacterBase.scrolledY": "function(){return$gameMap.adjustY(this._realY);}",
        "Game_CharacterBase.shiftY": "function(){returnthis.isObjectCharacter()?0:6;}",
        "Game_CharacterBase.jumpHeight": "function(){return(this._jumpPeak*this._jumpPeak-Math.pow(Math.abs(this._jumpCount-this._jumpPeak),2))/2;}",
        "Game_CharacterBase.isObjectCharacter": "function(){returnthis._isObjectCharacter;}",
        "Game_CharacterBase.animationId": "function(){returnthis._animationId;}",
        "Game_CharacterBase.balloonId": "function(){returnthis._balloonId;}",
        "Game_CharacterBase.endAnimation": "function(){this._animationPlaying=false;}",
        "Game_CharacterBase.endBalloon": "function(){this._balloonPlaying=false;}",
        "Game_CharacterBase.opacity": "function(){returnthis._opacity;}",
        "Game_CharacterBase.blendMode": "function(){returnthis._blendMode;}",
        "Game_CharacterBase.bushDepth": "function(){returnthis._bushDepth;}",
        "Game_Map.tilesetId": "function(){returnthis._tilesetId;}",
        "Game_Map.tileWidth": "function(){return48;}",
        "Game_Map.tileHeight": "function(){return48;}",
        "Game_Map.adjustX": "function(x){if(this.isLoopHorizontal()&&x<this._displayX-(this.width()-this.screenTileX())/2){returnx-this._displayX+$dataMap.width;}else{returnx-this._displayX;}}",
        "Game_Map.adjustY": "function(y){if(this.isLoopVertical()&&y<this._displayY-(this.height()-this.screenTileY())/2){returny-this._displayY+$dataMap.height;}else{returny-this._displayY;}}",
        "Game_Map.isLoopHorizontal": "function(){return$dataMap.scrollType===2||$dataMap.scrollType===3;}",
        "Game_Map.isLoopVertical": "function(){return$dataMap.scrollType===1||$dataMap.scrollType===3;}"
    };
    var spriteStock = {spriteProto: Sprite.prototype, baseProto: Sprite_Base.prototype}, spriteChanged = [];
    Object.keys(SPRITE_STOCK).forEach(function(key) {
        var dot = key.indexOf('.'), cls = window[key.slice(0, dot)];
        var fn = cls && cls.prototype[key.slice(dot + 1)];
        var ok = typeof fn === 'function' &&
                 Function.prototype.toString.call(fn).replace(/\s+/g, '') === SPRITE_STOCK[key];
        spriteStock[key] = ok ? fn : null;
        if (!ok) spriteChanged.push(key);
    });
    if (spriteStock['Sprite_Character.update']) stock.sprite = spriteStock;
    changed = changed.concat(spriteChanged);

    // Game_Interpreter.update loop and requestImages (stock MV 1.6).
    var INTERP_STOCK = {
        "Game_Interpreter.prototype.update": "function(){while(this.isRunning()){if(this.updateChild()||this.updateWait()){break;}if(SceneManager.isSceneChanging()){break;}if(!this.executeCommand()){break;}if(this.checkFreeze()){break;}}}",
        "Game_Interpreter.prototype.isRunning": "function(){return!!this._list;}",
        "Game_Interpreter.prototype.updateChild": "function(){if(this._childInterpreter){this._childInterpreter.update();if(this._childInterpreter.isRunning()){returntrue;}else{this._childInterpreter=null;}}returnfalse;}",
        "Game_Interpreter.prototype.updateWait": "function(){returnthis.updateWaitCount()||this.updateWaitMode();}",
        "Game_Interpreter.prototype.updateWaitCount": "function(){if(this._waitCount>0){this._waitCount--;returntrue;}returnfalse;}",
        "Game_Interpreter.prototype.updateWaitMode": "function(){varwaiting=false;switch(this._waitMode){case'message':waiting=$gameMessage.isBusy();break;case'transfer':waiting=$gamePlayer.isTransferring();break;case'scroll':waiting=$gameMap.isScrolling();break;case'route':waiting=this._character.isMoveRouteForcing();break;case'animation':waiting=this._character.isAnimationPlaying();break;case'balloon':waiting=this._character.isBalloonPlaying();break;case'gather':waiting=$gamePlayer.areFollowersGathering();break;case'action':waiting=BattleManager.isActionForced();break;case'video':waiting=Graphics.isVideoPlaying();break;case'image':waiting=!ImageManager.isReady();break;}if(!waiting){this._waitMode='';}returnwaiting;}",
        "Game_Interpreter.prototype.executeCommand": "function(){varcommand=this.currentCommand();if(command){this._params=command.parameters;this._indent=command.indent;varmethodName='command'+command.code;if(typeofthis[methodName]==='function'){if(!this[methodName]()){returnfalse;}}this._index++;}else{this.terminate();}returntrue;}",
        "Game_Interpreter.prototype.currentCommand": "function(){returnthis._list[this._index];}",
        "Game_Interpreter.prototype.checkFreeze": "function(){if(this._frameCount!==Graphics.frameCount){this._frameCount=Graphics.frameCount;this._freezeChecker=0;}if(this._freezeChecker++>=100000){returntrue;}else{returnfalse;}}",
        "Game_Interpreter.prototype.skipBranch": "function(){while(this._list[this._index+1].indent>this._indent){this._index++;}}",
        "Game_Interpreter.prototype.command111": "function(){varresult=false;switch(this._params[0]){case0://Switchresult=($gameSwitches.value(this._params[1])===(this._params[2]===0));break;case1://Variablevarvalue1=$gameVariables.value(this._params[1]);varvalue2;if(this._params[2]===0){value2=this._params[3];}else{value2=$gameVariables.value(this._params[3]);}switch(this._params[4]){case0://Equaltoresult=(value1===value2);break;case1://GreaterthanorEqualtoresult=(value1>=value2);break;case2://LessthanorEqualtoresult=(value1<=value2);break;case3://Greaterthanresult=(value1>value2);break;case4://Lessthanresult=(value1<value2);break;case5://NotEqualtoresult=(value1!==value2);break;}break;case2://SelfSwitchif(this._eventId>0){varkey=[this._mapId,this._eventId,this._params[1]];result=($gameSelfSwitches.value(key)===(this._params[2]===0));}break;case3://Timerif($gameTimer.isWorking()){if(this._params[2]===0){result=($gameTimer.seconds()>=this._params[1]);}else{result=($gameTimer.seconds()<=this._params[1]);}}break;case4://Actorvaractor=$gameActors.actor(this._params[1]);if(actor){varn=this._params[3];switch(this._params[2]){case0://InthePartyresult=$gameParty.members().contains(actor);break;case1://Nameresult=(actor.name()===n);break;case2://Classresult=actor.isClass($dataClasses[n]);break;case3://Skillresult=actor.hasSkill(n);break;case4://Weaponresult=actor.hasWeapon($dataWeapons[n]);break;case5://Armorresult=actor.hasArmor($dataArmors[n]);break;case6://Stateresult=actor.isStateAffected(n);break;}}break;case5://Enemyvarenemy=$gameTroop.members()[this._params[1]];if(enemy){switch(this._params[2]){case0://Appearedresult=enemy.isAlive();break;case1://Stateresult=enemy.isStateAffected(this._params[3]);break;}}break;case6://Charactervarcharacter=this.character(this._params[1]);if(character){result=(character.direction()===this._params[2]);}break;case7://Goldswitch(this._params[2]){case0://Greaterthanorequaltoresult=($gameParty.gold()>=this._params[1]);break;case1://Lessthanorequaltoresult=($gameParty.gold()<=this._params[1]);break;case2://Lessthanresult=($gameParty.gold()<this._params[1]);break;}break;case8://Itemresult=$gameParty.hasItem($dataItems[this._params[1]]);break;case9://Weaponresult=$gameParty.hasItem($dataWeapons[this._params[1]],this._params[2]);break;case10://Armorresult=$gameParty.hasItem($dataArmors[this._params[1]],this._params[2]);break;case11://Buttonresult=Input.isPressed(this._params[1]);break;case12://Scriptresult=!!eval(this._params[1]);break;case13://Vehicleresult=($gamePlayer.vehicle()===$gameMap.vehicle(this._params[1]));break;}this._branch[this._indent]=result;if(this._branch[this._indent]===false){this.skipBranch();}returntrue;}",
        "Game_Interpreter.prototype.command411": "function(){if(this._branch[this._indent]!==false){this.skipBranch();}returntrue;}",
        "Game_Interpreter.requestImages": "function(list,commonList){if(!list)return;list.forEach(function(command){varparams=command.parameters;switch(command.code){//ShowTextcase101:ImageManager.requestFace(params[0]);break;//CommonEventcase117:varcommonEvent=$dataCommonEvents[params[0]];if(commonEvent){if(!commonList){commonList=[];}if(!commonList.contains(params[0])){commonList.push(params[0]);Game_Interpreter.requestImages(commonEvent.list,commonList);}}break;//ChangePartyMembercase129:varactor=$gameActors.actor(params[0]);if(actor&&params[1]===0){varname=actor.characterName();ImageManager.requestCharacter(name);}break;//SetMovementRoutecase205:if(params[1]){params[1].list.forEach(function(command){varparams=command.parameters;if(command.code===Game_Character.ROUTE_CHANGE_IMAGE){ImageManager.requestCharacter(params[0]);}});}break;//ShowAnimation,ShowBattleAnimationcase212:case337:if(params[1]){varanimation=$dataAnimations[params[1]];varname1=animation.animation1Name;varname2=animation.animation2Name;varhue1=animation.animation1Hue;varhue2=animation.animation2Hue;ImageManager.requestAnimation(name1,hue1);ImageManager.requestAnimation(name2,hue2);}break;//ChangePlayerFollowerscase216:if(params[0]===0){$gamePlayer.followers().forEach(function(follower){varname=follower.characterName();ImageManager.requestCharacter(name);});}break;//ShowPicturecase231:ImageManager.requestPicture(params[1]);break;//ChangeTilesetcase282:vartileset=$dataTilesets[params[0]];tileset.tilesetNames.forEach(function(tilesetName){ImageManager.requestTileset(tilesetName);});break;//ChangeBattleBackcase283:if($gameParty.inBattle()){ImageManager.requestBattleback1(params[0]);ImageManager.requestBattleback2(params[1]);}break;//ChangeParallaxcase284:if(!$gameParty.inBattle()){ImageManager.requestParallax(params[0]);}break;//ChangeActorImagescase322:ImageManager.requestCharacter(params[1]);ImageManager.requestFace(params[3]);ImageManager.requestSvActor(params[5]);break;//ChangeVehicleImagecase323:varvehicle=$gameMap.vehicle(params[0]);if(vehicle){ImageManager.requestCharacter(params[1]);}break;//EnemyTransformcase336:varenemy=$dataEnemies[params[1]];varname=enemy.battlerName;varhue=enemy.battlerHue;if($gameSystem.isSideView()){ImageManager.requestSvEnemy(name,hue);}else{ImageManager.requestEnemy(name,hue);}break;}});}",
        "SceneManager.isSceneChanging": "function(){returnthis._exiting||!!this._nextScene;}",
        "Game_SelfSwitches.prototype.value": "function(key){return!!this._data[key];}"
    };
    // Plugin case: YEP_GabWindow wraps updateWaitMode around the stock one.
    var GAB_WAIT_MODE = "function(){if(this._waitMode==='gab'){returnthis.isGabRunning();}else{returnYanfly.Gab.Game_Interpreter_updateWaitMode.call(this);}}";
    function lookup(path) {
        var v = window;
        path.split('.').forEach(function(p) { v = v == null ? undefined : v[p]; });
        return v;
    }
    function sameSource(fn, src) {
        return typeof fn === 'function' && Function.prototype.toString.call(fn).replace(/\s+/g, '') === src;
    }
    var interpStock = {}, interpChanged = [];
    Object.keys(INTERP_STOCK).forEach(function(key) {
        var fn = lookup(key), ok = sameSource(fn, INTERP_STOCK[key]);
        interpStock[key] = ok ? fn : null;
        if (!ok) interpChanged.push(key.replace('.prototype', ''));
    });
    var waitMode = Game_Interpreter.prototype.updateWaitMode;
    var gab = typeof Yanfly !== 'undefined' && Yanfly && Yanfly.Gab;
    if (!interpStock['Game_Interpreter.prototype.updateWaitMode'] && gab && sameSource(waitMode, GAB_WAIT_MODE) &&
        sameSource(gab.Game_Interpreter_updateWaitMode, INTERP_STOCK['Game_Interpreter.prototype.updateWaitMode'])) {
        interpStock['Game_Interpreter.prototype.updateWaitMode'] = gab.Game_Interpreter_updateWaitMode;
        interpStock.gabWaitMode = waitMode;
        interpStock.gabHolder = gab;
        interpChanged = interpChanged.filter(function(k) { return k !== 'Game_Interpreter.updateWaitMode'; });
    }
    stock.interp = interpStock;
    changed = changed.concat(interpChanged);

    var natives = N.install(stock);
    var installed = [];
    // Originals, for comparisons and debugging.
    N.replaced = {
        'Game_Event.refresh': current.eventRefresh, 'Game_CommonEvent.refresh': current.commonEventRefresh,
        'Game_Map.refresh': current.mapRefresh, 'Game_Switches.value': current.switchesValue,
        'Game_Variables.value': current.variablesValue
    };
    if (stock.eventRefresh) {
        Game_Event.prototype.refresh = natives.eventRefresh;
        installed.push('Game_Event.refresh');
    }
    if (stock.commonEventRefresh) {
        Game_CommonEvent.prototype.refresh = natives.commonEventRefresh;
        installed.push('Game_CommonEvent.refresh');
    }
    if (stock.oliviaMeta && natives.switchesValue) {
        Game_Switches.prototype.value = natives.switchesValue;
        Game_Variables.prototype.value = natives.variablesValue;
        installed.push('Olivia_MetaControls switch/variable value');
    }
    if (natives.interp) {
        N.interpStats = natives.interp.stats;
        if (natives.interp.update) {
            N.replaced['Game_Interpreter.update'] = Game_Interpreter.prototype.update;
            Game_Interpreter.prototype.update = natives.interp.update;
            installed.push('Game_Interpreter.update');
        }
        if (natives.interp.requestImages) {
            N.replaced['Game_Interpreter.requestImages'] = Game_Interpreter.requestImages;
            Game_Interpreter.requestImages = natives.interp.requestImages;
            installed.push('Game_Interpreter.requestImages');
        }
    }
    if (natives.sprite) {
        N.replaced['Sprite_Character.update'] = Sprite_Character.prototype.update;
        Sprite_Character.prototype.update = natives.sprite.update;
        N.spriteStats = natives.sprite.stats;
        installed.push('Sprite_Character.update');
    }
    if (stock.mapRefresh) {
        Game_Map.prototype.refresh = natives.mapRefresh;
        installed.push('Game_Map.refresh');
    }
    N.log('installed: ' + (installed.join(', ') || 'none') +
          (changed.length ? '; not stock: ' + changed.join(', ') : ''));
})();
