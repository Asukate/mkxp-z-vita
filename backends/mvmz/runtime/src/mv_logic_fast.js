// HardRPG MV logic speedups. Same game state, less repeated work.
// Applied once, after every plugin has loaded (the runtime calls
// __hrpgApplyLogicFast() from Scene_Boot.start).
function __hrpgApplyLogicFast() {
    if (window.__hrpgLogicFast) return;
    window.__hrpgLogicFast = true;

    var pureEpoch = 0;
    function src(f) { return f ? String(f).replace(/\s+/g, '') : ''; }
    function srcNoComments(f) {
        return f ? String(f).replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '').replace(/\s+/g, '') : '';
    }
    function srcLet(f) {
        return f ? String(f).replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '').replace(/\b(?:const|let)\b/g, 'var').replace(/\s+/g, '') : '';
    }
    function sameFn(a, b) {
        return a === b || !!(a && a.__profOriginal === b);
    }

    // A. Image preloading. MV re-scans an event's whole command list (and every
    // common event it calls) for images each time its interpreter starts, which
    // for parallel events is nearly every tick. Worse, stock requestImages walks
    // inside untaken `111` conditional branches, so parallel outfit common events
    // (e.g. F&H CE 39..65) queue 40+ huge character/face sheets for actors not in
    // the party (29 MB VRAM + 35 s of decode stalls on map entry). Scan each list
    // at most once, and for large branching lists only prefetch top-level images
    // before the first conditional branch (later branches load on demand).
    var requestImages = Game_Interpreter.requestImages;
    if (typeof requestImages === 'function') {
        var scanned = new WeakSet();
        var reqSrc = srcNoComments(requestImages);
        var stockReq = reqSrc === 'function(list,commonList){if(!list)return;list.forEach(function(command){varparams=command.parameters;switch(command.code){case101:ImageManager.requestFace(params[0]);break;case117:varcommonEvent=$dataCommonEvents[params[0]];if(commonEvent){if(!commonList){commonList=[];}if(!commonList.contains(params[0])){commonList.push(params[0]);Game_Interpreter.requestImages(commonEvent.list,commonList);}}break;case129:varactor=$gameActors.actor(params[0]);if(actor&&params[1]===0){varname=actor.characterName();ImageManager.requestCharacter(name);}break;case205:if(params[1]){params[1].list.forEach(function(command){varparams=command.parameters;if(command.code===Game_Character.ROUTE_CHANGE_IMAGE){ImageManager.requestCharacter(params[0]);}});}break;case212:case337:if(params[1]){varanimation=$dataAnimations[params[1]];varname1=animation.animation1Name;varname2=animation.animation2Name;varhue1=animation.animation1Hue;varhue2=animation.animation2Hue;ImageManager.requestAnimation(name1,hue1);ImageManager.requestAnimation(name2,hue2);}break;case216:if(params[0]===0){$gamePlayer.followers().forEach(function(follower){varname=follower.characterName();ImageManager.requestCharacter(name);});}break;case231:ImageManager.requestPicture(params[1]);break;case282:vartileset=$dataTilesets[params[0]];tileset.tilesetNames.forEach(function(tilesetName){ImageManager.requestTileset(tilesetName);});break;case283:if($gameParty.inBattle()){ImageManager.requestBattleback1(params[0]);ImageManager.requestBattleback2(params[1]);}break;case284:if(!$gameParty.inBattle()){ImageManager.requestParallax(params[0]);}break;case322:ImageManager.requestCharacter(params[1]);ImageManager.requestFace(params[3]);ImageManager.requestSvActor(params[5]);break;case323:varvehicle=$gameMap.vehicle(params[0]);if(vehicle){ImageManager.requestCharacter(params[1]);}break;case336:varenemy=$dataEnemies[params[1]];varname=enemy.battlerName;varhue=enemy.battlerHue;if($gameSystem.isSideView()){ImageManager.requestSvEnemy(name,hue);}else{ImageManager.requestEnemy(name,hue);}break;}});}' ||
                       reqSrc === 'function(list,commonList){if(!list)return;list.forEach(function(command){varparams=command.parameters;switch(command.code){case101:ImageManager.requestFace(params[0]);break;case117:varcommonEvent=$dataCommonEvents[params[0]];if(commonEvent){if(!commonList){commonList=[];}if(!commonList.contains(params[0])){commonList.push(params[0]);Game_Interpreter.requestImages(commonEvent.list,commonList);}}break;case205:params[1].list.forEach(function(command){varparams=command.parameters;if(command.code===Game_Character.ROUTE_CHANGE_IMAGE){ImageManager.requestCharacter(params[0]);}});break;case231:ImageManager.requestPicture(params[1]);break;case322:ImageManager.requestCharacter(params[1]);ImageManager.requestFace(params[3]);ImageManager.requestSvActor(params[5]);break;case323:varvehicle=$gameMap.vehicle(params[0]);if(vehicle){ImageManager.requestCharacter(params[1]);}break;case332:varanimation=$dataAnimations[params[1]];if(animation){if(animation.animation1Name){ImageManager.requestAnimation(animation.animation1Name,animation.animation1Hue);}if(animation.animation2Name){ImageManager.requestAnimation(animation.animation2Name,animation.animation2Hue);}}break;}});}';
        Game_Interpreter.requestImages = function(list, commonList) {
            if (!list) return;
            if (commonList === undefined) {
                if (scanned.has(list)) return;
                scanned.add(list);
            }
            if (stockReq && list.length > 32 &&
                !(typeof Utils !== 'undefined' && Utils.RPGMAKER_NAME === 'MZ')) {
                var head = [];
                for (var i = 0; i < list.length && head.length < 16; i++) {
                    var cmd = list[i];
                    if (!cmd || cmd.code === 111) break;
                    if (cmd.indent === 0) head.push(cmd);
                }
                if (head.length === 0) return;
                return requestImages.call(this, head, commonList);
            }
            return requestImages.call(this, list, commonList);
        };
    }

    // B. Event refresh. Every switch/variable/self switch write asks the map to
    // re-check every event's page conditions, even when the value did not
    // change. Skip writes that store exactly the value already stored; any real
    // change still goes through every plugin's setValue and refreshes.
    var metaRe = /<(?:Global|Global Meta|Local|Local Meta|Meta)>/i;
    function metaIds(names) {
        var out = [];
        for (var i = 0; i < names.length; i++) out[i] = !!(names[i] && metaRe.test(names[i]));
        return out;
    }
    var metaSw = null, metaVar = null;
    var swShadow = new Uint8Array(4096);
    var varShadow = new Float64Array(4096);
    var varTag = new Uint8Array(4096); // 0=unset/0, 1=finite number, 2=non-numeric
    var swShadowSrc = null, varShadowSrc = null;
    function growSwShadow(need) {
        var cap = swShadow.length;
        while (cap <= need) cap <<= 1;
        var next = new Uint8Array(cap);
        next.set(swShadow);
        swShadow = next;
    }
    function growVarShadow(need) {
        var cap = varShadow.length;
        while (cap <= need) cap <<= 1;
        var nv = new Float64Array(cap), nt = new Uint8Array(cap);
        nv.set(varShadow); nt.set(varTag);
        varShadow = nv; varTag = nt;
    }
    function syncShadows() {
        var gs = typeof $gameSwitches === 'object' && $gameSwitches ? $gameSwitches._data : null;
        if (gs && gs !== swShadowSrc) {
            swShadowSrc = gs;
            if (gs.length > swShadow.length) growSwShadow(gs.length);
            swShadow.fill(0);
            for (var si = 0, sl = gs.length; si < sl; si++) {
                if (gs[si]) swShadow[si] = 1;
            }
        }
        var gv = typeof $gameVariables === 'object' && $gameVariables ? $gameVariables._data : null;
        if (gv && gv !== varShadowSrc) {
            varShadowSrc = gv;
            if (gv.length > varShadow.length) growVarShadow(gv.length);
            varShadow.fill(0);
            varTag.fill(0);
            for (var vi = 0, vl = gv.length; vi < vl; vi++) {
                var val = gv[vi];
                if (typeof val === 'number' && val === val) {
                    varShadow[vi] = val; varTag[vi] = 1;
                } else if (val !== undefined && val !== null) {
                    varTag[vi] = 2;
                }
            }
        }
    }
    var sync = {
        swDirty: [],
        varDirty: [],
        ssDirty: [],
        inTrackedSet: 0,
        externalRefresh: true,
        actorEpoch: 1,
        metaSw: function() { if (!metaSw && typeof $dataSystem === 'object' && $dataSystem) metaSw = metaIds($dataSystem.switches); return metaSw; },
        metaVar: function() { if (!metaVar && typeof $dataSystem === 'object' && $dataSystem) metaVar = metaIds($dataSystem.variables); return metaVar; },
        syncShadows: syncShadows,
        getSwShadow: function() { return swShadow; },
        getVarShadow: function() { return varShadow; },
        getVarTag: function() { return varTag; },
        checkCeMemo: null,
        checkEvMemo: null
    };
    if (typeof Game_Map === 'function' && typeof Game_Map.prototype.requestRefresh === 'function') {
        var origReqRef = Game_Map.prototype.requestRefresh;
        Game_Map.prototype.requestRefresh = function() {
            if (!sync.inTrackedSet) sync.externalRefresh = true;
            return origReqRef.apply(this, arguments);
        };
    }
    var swClear = Game_Switches.prototype.clear;
    if (typeof swClear === 'function') {
        Game_Switches.prototype.clear = function() {
            swShadowSrc = null;
            return swClear.apply(this, arguments);
        };
    }
    var varClear = Game_Variables.prototype.clear;
    if (typeof varClear === 'function') {
        Game_Variables.prototype.clear = function() {
            varShadowSrc = null;
            return varClear.apply(this, arguments);
        };
    }
    var swSet = Game_Switches.prototype.setValue;
    Game_Switches.prototype.setValue = function(id, value) {
        if (!metaSw) metaSw = metaIds($dataSystem.switches);
        var bVal = !!value;
        var r;
        if (id > 0 && !metaSw[id]) {
            if (!!this._data[id] === bVal && this._data[id] === value) return;
            sync.swDirty.push(id);
            sync.inTrackedSet++;
            try { r = swSet.apply(this, arguments); }
            finally { sync.inTrackedSet--; }
        } else {
            sync.externalRefresh = true;
            r = swSet.apply(this, arguments);
        }
        if (this._data === swShadowSrc && id >= 0 && (id | 0) === id) {
            if (id >= swShadow.length) growSwShadow(id);
            swShadow[id] = this._data[id] ? 1 : 0;
        }
        return r;
    };
    var varSet = Game_Variables.prototype.setValue;
    Game_Variables.prototype.setValue = function(id, value) {
        if (!metaVar) metaVar = metaIds($dataSystem.variables);
        var r;
        if (id > 0 && !metaVar[id]) {
            if (this._data[id] === value) return;
            sync.varDirty.push(id);
            sync.inTrackedSet++;
            try { r = varSet.apply(this, arguments); }
            finally { sync.inTrackedSet--; }
        } else {
            sync.externalRefresh = true;
            r = varSet.apply(this, arguments);
        }
        if (this._data === varShadowSrc && id >= 0 && (id | 0) === id) {
            if (id >= varShadow.length) growVarShadow(id);
            var nv = this._data[id];
            if (typeof nv === 'number' && nv === nv) {
                varShadow[id] = nv; varTag[id] = 1;
            } else if (nv === undefined || nv === null) {
                varShadow[id] = 0; varTag[id] = 0;
            } else {
                varTag[id] = 2;
            }
        }
        return r;
    };
    var ssSet = Game_SelfSwitches.prototype.setValue;
    Game_SelfSwitches.prototype.setValue = function(key, value) {
        if (!!this._data[key] === !!value) return;
        sync.ssDirty.push(String(key));
        sync.inTrackedSet++;
        try { return ssSet.apply(this, arguments); }
        finally { sync.inTrackedSet--; }
    };
    // Check stock actor-image setters BEFORE hookActorEpoch wraps them.
    if (typeof Game_Actor === 'function') {
        var gap0 = Game_Actor.prototype;
        sync.setBattlerStock = srcLet(gap0.setBattlerImage) === 'function(battlerName){this._battlerName=battlerName;}';
        sync.setCharStock = srcLet(gap0.setCharacterImage) === 'function(characterName,characterIndex){this._characterName=characterName;this._characterIndex=characterIndex;}';
        sync.setFaceStock = srcLet(gap0.setFaceImage) === 'function(faceName,faceIndex){this._faceName=faceName;this._faceIndex=faceIndex;}';
    }
    // Track party/actor/equipment/skill/state/scene mutations for pure parallel CE memoization.
    (function hookActorEpoch() {
        function bump(obj, names) {
            if (!obj) return;
            for (var i = 0; i < names.length; i++) {
                var k = names[i], orig = obj[k];
                if (typeof orig !== 'function') continue;
                (function(fn, key) {
                    obj[key] = function() {
                        sync.actorEpoch++;
                        return fn.apply(this, arguments);
                    };
                })(orig, k);
            }
        }
        if (typeof Game_Party === 'function')
            bump(Game_Party.prototype, ['addActor', 'removeActor', 'gainItem', 'loseItem', 'setupStartingMembers', 'setupBattleTest', 'swapOrder']);
        if (typeof Game_Actor === 'function')
            bump(Game_Actor.prototype, ['initEquips', 'changeEquip', 'forceChangeEquip', 'clearEquipments', 'changeEquipById', 'learnSkill', 'forgetSkill', 'changeClass', 'setup', 'changeLevel', 'levelUp', 'levelDown', 'setCharacterImage', 'setFaceImage', 'setBattlerImage']);
        if (typeof Game_BattlerBase === 'function')
            bump(Game_BattlerBase.prototype, ['addNewState', 'eraseState', 'clearStates', 'die', 'revive', 'recoverAll', 'setHp', 'setMp', 'setTp', 'addParam', 'addBuff', 'removeBuff']);
        if (typeof Game_Battler === 'function')
            bump(Game_Battler.prototype, ['addState', 'removeState']);
        if (typeof DataManager !== 'undefined')
            bump(DataManager, ['extractSaveContents']);
        if (typeof SceneManager !== 'undefined')
            bump(SceneManager, ['goto', 'push', 'pop']);
        if (typeof BattleManager !== 'undefined')
            bump(BattleManager, ['setup', 'endBattle']);
        // Track $gamePlayer.refresh() so repeated no-op "$gamePlayer.refresh();"
        // calls inside parallel outfit common events can be skipped safely.
        sync.lastPlayerRefreshEpoch = -1;
        sync.lastPlayerObj = null;
        sync.wrappedPlayerRefresh = null;
        if (typeof Game_Player === 'function' && Game_Player.prototype &&
            typeof Game_Player.prototype.refresh === 'function') {
            var origPlayerRefresh = Game_Player.prototype.refresh;
            sync.wrappedPlayerRefresh = function() {
                var r = origPlayerRefresh.apply(this, arguments);
                sync.lastPlayerRefreshEpoch = sync.actorEpoch;
                sync.lastPlayerObj = this;
                return r;
            };
            Game_Player.prototype.refresh = sync.wrappedPlayerRefresh;
            var origSetImage = Game_Player.prototype.setImage;
            if (typeof origSetImage === 'function') {
                Game_Player.prototype.setImage = function() {
                    sync.lastPlayerRefreshEpoch = -1;
                    return origSetImage.apply(this, arguments);
                };
            }
        }
    })();

    // C. "Actor has skill" checks. Stock hasSkill builds the actor's whole skill
    // list (learned + every equipment/state/class trait) to test one id. Answer
    // the same question directly. Only when the functions it relies on are
    // still MV's/MZ's own, so plugins that change skills keep their behavior.
    var stock = {
        hasSkill: 'function(skillId){returnthis.skills().contains($dataSkills[skillId]);}',
        hasSkillMZ: 'function(skillId){returnthis.skills().includes($dataSkills[skillId]);}',
        skills: 'function(){varlist=[];this._skills.concat(this.addedSkills()).forEach(function(id){if(!list.contains($dataSkills[id])){list.push($dataSkills[id]);}});returnlist;}',
        skillsMZ: 'function(){varlist=[];for(varidofthis._skills.concat(this.addedSkills())){if(!list.includes($dataSkills[id])){list.push($dataSkills[id]);}}returnlist;}',
        addedSkills: 'function(){returnthis.traitsSet(Game_BattlerBase.TRAIT_SKILL_ADD);}',
        traitsSet: 'function(code){returnthis.traits(code).reduce(function(r,trait){returnr.concat(trait.dataId);},[]);}',
        traitsSetMZ: 'function(code){returnthis.traits(code).reduce((r,trait)=>r.concat(trait.dataId),[]);}',
        traits: 'function(code){returnthis.allTraits().filter(function(trait){returntrait.code===code;});}',
        traitsMZ: 'function(code){returnthis.allTraits().filter(trait=>trait.code===code);}',
        allTraits: 'function(){returnthis.traitObjects().reduce(function(r,obj){returnr.concat(obj.traits);},[]);}',
        allTraitsMZ: 'function(){returnthis.traitObjects().reduce((r,obj)=>r.concat(obj.traits),[]);}'
    };
    var A = Game_Actor.prototype;
    if ((srcLet(A.hasSkill) === stock.hasSkill || srcLet(A.hasSkill) === stock.hasSkillMZ) &&
        (srcLet(A.skills) === stock.skills || srcLet(A.skills) === stock.skillsMZ) &&
        srcLet(A.addedSkills) === stock.addedSkills &&
        (srcLet(A.traitsSet) === stock.traitsSet || srcLet(A.traitsSet) === stock.traitsSetMZ) &&
        (srcLet(A.traits) === stock.traits || srcLet(A.traits) === stock.traitsMZ) &&
        (srcLet(A.allTraits) === stock.allTraits || srcLet(A.allTraits) === stock.allTraitsMZ)) {
        var stockHasSkill = A.hasSkill;
        var ADD = Game_BattlerBase.TRAIT_SKILL_ADD;
        var BB = Game_BattlerBase.prototype;
        var toSrc = srcLet(A.traitObjects);
        var walkStock = (toSrc === 'function(){varobjects=Game_Battler.prototype.traitObjects.call(this);objects=objects.concat([this.actor(),this.currentClass()]);varequips=this.equips();for(vari=0;i<equips.length;i++){varitem=equips[i];if(item){objects.push(item);}}returnobjects;}' ||
                         toSrc === 'function(){varobjects=Game_Battler.prototype.traitObjects.call(this);objects.push(this.actor(),this.currentClass());for(varitemofthis.equips()){if(item){objects.push(item);}}returnobjects;}') &&
            Game_Battler.prototype.traitObjects === BB.traitObjects &&
            srcLet(BB.traitObjects) === 'function(){returnthis.states();}' &&
            (srcLet(BB.states) === 'function(){returnthis._states.map(function(id){return$dataStates[id];});}' ||
             srcLet(BB.states) === 'function(){returnthis._states.map(id=>$dataStates[id]);}') &&
            (srcLet(A.equips) === 'function(){returnthis._equips.map(function(item){returnitem.object();});}' ||
             srcLet(A.equips) === 'function(){returnthis._equips.map(item=>item.object());}') &&
            srcLet(A.actor) === 'function(){return$dataActors[this._actorId];}' &&
            srcLet(A.currentClass) === 'function(){return$dataClasses[this._classId];}';
        function adds(obj, target) {
            var traits = obj.traits;
            for (var k = 0; k < traits.length; k++) {
                var t = traits[k];
                if (t.code === ADD && $dataSkills[t.dataId] === target) return true;
            }
            return false;
        }
        var GIt = Game_Item.prototype;
        var memoOk = walkStock && typeof WeakMap === 'function' && typeof Set === 'function' &&
            !window.__hrpgNoSkillMemo &&
            srcLet(GIt.object) === 'function(){if(this.isSkill()){return$dataSkills[this._itemId];}elseif(this.isItem()){return$dataItems[this._itemId];}elseif(this.isWeapon()){return$dataWeapons[this._itemId];}elseif(this.isArmor()){return$dataArmors[this._itemId];}else{returnnull;}}' &&
            srcLet(GIt.isSkill).replace(/"/g, "'") === "function(){returnthis._dataClass==='skill';}" &&
            srcLet(GIt.isItem).replace(/"/g, "'") === "function(){returnthis._dataClass==='item';}" &&
            srcLet(GIt.isWeapon).replace(/"/g, "'") === "function(){returnthis._dataClass==='weapon';}" &&
            srcLet(GIt.isArmor).replace(/"/g, "'") === "function(){returnthis._dataClass==='armor';}";
        var FLs = window.__hrpgFlags || (window.__hrpgFlags = {});
        var addMemo = memoOk ? new WeakMap() : null, memoHits = 0, memoBuilds = 0;
        var lastSkillActor = null, lastSkillEpoch = 0, lastSkillAllSet = null;
        window.__hrpgSkillMemoStats = function() { return {hits: memoHits, builds: memoBuilds, on: memoOk}; };
        function memoValid(actor, m) {
            if (pureEpoch !== 0 && m.epoch === pureEpoch) return true;
            if (m.tables[0] !== $dataSkills || m.tables[1] !== $dataStates || m.tables[2] !== $dataActors ||
                m.tables[3] !== $dataClasses || m.tables[4] !== $dataItems || m.tables[5] !== $dataWeapons ||
                m.tables[6] !== $dataArmors) return false;
            if (actor._actorId !== m.actorId || actor._classId !== m.classId) return false;
            var sk = actor._skills, msk = m.skills;
            if (sk.length !== msk.length) return false;
            for (var s0 = 0; s0 < sk.length; s0++) if (sk[s0] !== msk[s0]) return false;
            var st = actor._states, ms = m.states;
            if (st.length !== ms.length) return false;
            for (var i = 0; i < st.length; i++) if (st[i] !== ms[i]) return false;
            var eq = actor._equips, me = m.equips;
            if (eq.length !== me.length) return false;
            for (i = 0; i < eq.length; i++) {
                var it = eq[i], e = me[i];
                if (it !== e.item || it._dataClass !== e.cls || it._itemId !== e.id) return false;
            }
            var objs = m.objs, trs = m.traits, lens = m.lens;
            for (i = 0; i < objs.length; i++) {
                var tr = objs[i].traits;
                if (tr !== trs[i] || tr.length !== lens[i]) return false;
            }
            m.epoch = pureEpoch;
            return true;
        }
        function buildMemo(actor) {
            var states = actor._states, eq = actor._equips, sk = actor._skills;
            if (!Array.isArray(states) || !Array.isArray(eq) || !Array.isArray(sk)) return null;
            var objs = [], i;
            for (i = 0; i < states.length; i++) { if (!$dataStates[states[i]]) return null; objs.push($dataStates[states[i]]); }
            var a = $dataActors[actor._actorId], c = $dataClasses[actor._classId];
            if (!a || !c) return null;
            objs.push(a, c);
            var equips = [];
            for (i = 0; i < eq.length; i++) {
                var it = eq[i];
                if (!it) return null;
                equips.push({item: it, cls: it._dataClass, id: it._itemId});
                var obj = it.object();
                if (obj) objs.push(obj);
            }
            var set = new Set(), traits = [], lens = [];
            for (i = 0; i < sk.length; i++) {
                var lsk = $dataSkills[sk[i]];
                if (lsk) set.add(lsk);
            }
            for (i = 0; i < objs.length; i++) {
                var tr = objs[i].traits;
                if (!Array.isArray(tr)) return null;
                traits.push(tr); lens.push(tr.length);
                for (var k = 0; k < tr.length; k++) {
                    var t = tr[k];
                    if (!t) return null;
                    if (t.code === ADD) set.add($dataSkills[t.dataId]);
                }
            }
            return {tables: [$dataSkills, $dataStates, $dataActors, $dataClasses, $dataItems, $dataWeapons, $dataArmors],
                actorId: actor._actorId, classId: actor._classId, skills: sk.slice(), states: states.slice(), equips: equips,
                objs: objs, traits: traits, lens: lens, set: set, epoch: pureEpoch};
        }
        A.hasSkill = function(skillId) {
            var target = $dataSkills[skillId];
            if (!target) return stockHasSkill.call(this, skillId);
            if (memoOk && !FLs.noSkillMemo) {
                if (pureEpoch !== 0 && this === lastSkillActor && pureEpoch === lastSkillEpoch) {
                    memoHits++;
                    return lastSkillAllSet.size !== 0 && lastSkillAllSet.has(target);
                }
                var m = addMemo.get(this);
                if (m === undefined || !memoValid(this, m)) {
                    m = buildMemo(this);
                    if (m === null) return stockHasSkill.call(this, skillId);
                    addMemo.set(this, m);
                    memoBuilds++;
                } else memoHits++;
                if (pureEpoch !== 0) {
                    lastSkillActor = this;
                    lastSkillEpoch = pureEpoch;
                    lastSkillAllSet = m.set;
                }
                return m.set.size !== 0 && m.set.has(target);
            }
            var learned = this._skills;
            for (var i = 0; i < learned.length; i++) if ($dataSkills[learned[i]] === target) return true;
            if (walkStock) {
                // A missing state/actor/class makes stock throw; let it.
                var states = this._states, a = $dataActors[this._actorId], c = $dataClasses[this._classId];
                for (var s = 0; s < states.length; s++) if (!$dataStates[states[s]]) return stockHasSkill.call(this, skillId);
                if (!a || !c) return stockHasSkill.call(this, skillId);
                for (s = 0; s < states.length; s++) if (adds($dataStates[states[s]], target)) return true;
                if (adds(a, target) || adds(c, target)) return true;
                var equips = this._equips;
                for (var e = 0; e < equips.length; e++) {
                    var item = equips[e].object();
                    if (item && adds(item, target)) return true;
                }
                return false;
            }
            var objs = this.traitObjects();
            for (var j = 0; j < objs.length; j++) if (adds(objs[j], target)) return true;
            return false;
        };
    }

    // D. Olivia_MetaControls reads. Its switch/variable value() runs two name
    // regexes on every read; for ids that are not meta it then calls the value()
    // it replaced. Call that one directly for those ids.
    var stockSwValSrc = 'function(switchId){return!!this._data[switchId];}';
    var stockVarValSrc = 'function(variableId){returnthis._data[variableId]||0;}';
    var O = window.Olivia && Olivia.MetaControls;
    if (O && O.___Game_Switches_value___ && O.___Game_Variables_value___) {
        var swValue = Game_Switches.prototype.value, swInner = O.___Game_Switches_value___;
        var swInnerStock = srcLet(swInner) === stockSwValSrc;
        Game_Switches.prototype.value = function(id) {
            if (!metaSw) metaSw = metaIds($dataSystem.switches);
            if (id > 0 && id < metaSw.length && !metaSw[id]) return swInnerStock ? !!this._data[id] : swInner.call(this, id);
            return swValue.call(this, id);
        };
        var varValue = Game_Variables.prototype.value, varInner = O.___Game_Variables_value___;
        var varInnerStock = srcLet(varInner) === stockVarValSrc;
        Game_Variables.prototype.value = function(id) {
            if (!metaVar) metaVar = metaIds($dataSystem.variables);
            if (id > 0 && id < metaVar.length && !metaVar[id]) return varInnerStock ? (this._data[id] || 0) : varInner.call(this, id);
            return varValue.call(this, id);
        };
    }

    // E. Off-screen character sprites. Stock MV updates every event's sprite on
    // every tick, wherever it is (F&H dungeon maps have 300+). The update is
    // stateless: it copies the character's image, frame, position and opacity,
    // so a sprite left alone while far off screen is fully correct after its
    // first update back. Skip only when nothing is pending: no animation or
    // balloon requested or running, normal zoom, and the sprite is more than
    // its own frame size plus two tiles outside the screen.
    var SC = Sprite_Character.prototype;
    var stockScUpdate = 'function(){Sprite_Base.prototype.update.call(this);this.updateBitmap();this.updateFrame();this.updatePosition();this.updateAnimation();this.updateBalloon();this.updateOther();}';
    if (src(SC.update) === stockScUpdate && typeof Game_CharacterBase.prototype.screenX === 'function') {
        var scUpdate = SC.update;
        SC.update = function() {
            var ch = this._character;
            if (this.__hrpgSeen && ch && this._animationSprites.length === 0 && !this._balloonSprite &&
                ch._animationId === 0 && ch._balloonId === 0 && this.children.length === 0 &&
                $gameScreen.zoomScale() === 1) {
                var margin = $gameMap.tileWidth() * 2 + Math.max(this._frame.width, this._frame.height);
                var x = ch.screenX(), y = ch.screenY();
                if (x < -margin || y < -margin || x > Graphics.width + margin || y > Graphics.height + margin)
                    return;
            }
            this.__hrpgSeen = true;
            return scUpdate.call(this);
        };
    }

    // F. Event interpreter. Parallel common events run their whole command
    // list every tick (F&H: ~45 of them, some 2000 commands of nested
    // conditional branches). Three pieces of stock work repeat each time:
    //  - executeCommand builds the string 'command' + code for every command
    //    and looks the method up by that fresh string;
    //  - skipBranch steps over a false branch one command at a time;
    //  - command355 evals the script text again.
    // Same results: the method name comes from a table, a branch's end is
    // found once per list and reused (re-checked at its edge, rescanned if the
    // list changed), and a script is compiled once as a function run with the
    // interpreter as `this`, which is what eval inside command355 sees too.
    var GI = Game_Interpreter.prototype;
    var stockExec = 'function(){varcommand=this.currentCommand();if(command){this._params=command.parameters;this._indent=command.indent;varmethodName=\'command\'+command.code;if(typeofthis[methodName]===\'function\'){if(!this[methodName]()){returnfalse;}}this._index++;}else{this.terminate();}returntrue;}';
    var stockExecMZ = 'function(){varcommand=this.currentCommand();if(command){this._indent=command.indent;varmethodName="command"+command.code;if(typeofthis[methodName]==="function"){if(!this[methodName](command.parameters)){returnfalse;}}this._index++;}else{this.terminate();}returntrue;}';
    // Only when currentCommand is stock too: the hot path reads the list
    // directly, which is all stock currentCommand does.
    var execFast = false, mzExec = false;   // section F replaced executeCommand (section G builds on it)
    if ((srcLet(GI.executeCommand) === stockExec || (mzExec = (srcLet(GI.executeCommand) === stockExecMZ))) &&
        srcLet(GI.currentCommand) === 'function(){returnthis._list[this._index];}') {
        execFast = true;
        var names = [];
        GI.executeCommand = function() {
            var command = this._list[this._index];
            if (command) {
                if (!mzExec) this._params = command.parameters;
                this._indent = command.indent;
                var code = command.code;
                var methodName = names[code];
                if (methodName === undefined) {
                    methodName = Object.keys({['command' + code]: 0})[0];
                    names[code] = methodName;
                }
                if (typeof this[methodName] === 'function') {
                    if (!(mzExec ? this[methodName](command.parameters) : this[methodName]())) {
                        return false;
                    }
                }
                this._index++;
            } else {
                this.terminate();
            }
            return true;
        };
    }
    var stockSkip = 'function(){while(this._list[this._index+1].indent>this._indent){this._index++;}}';
    var skipStock = srcLet(GI.skipBranch) === stockSkip;   // section G relies on stock skip rules
    if (skipStock) {
        var skipTables = new WeakMap();
        GI.skipBranch = function() {
            var list = this._list, i = this._index, indent = this._indent;
            var table = skipTables.get(list);
            if (!table || table.length !== list.length) {
                table = new Int32Array(list.length).fill(-1);
                skipTables.set(list, table);
            }
            var end = table[i];
            if (end >= 0 && list[end + 1].indent <= indent && (end === i || list[end].indent > indent)) {
                this._index = end;
                return;
            }
            var j = i;
            while (list[j + 1].indent > indent) j++;
            if (list[i].indent === indent) table[i] = j;
            this._index = j;
        };
    }
    var startCleanMap = null, startCleanEvs = null, startCleanLen = -1;
    var stock355 = 'function(){varscript=this.currentCommand().parameters[0]+\'\\n\';while(this.nextEventCode()===655){this._index++;script+=this.currentCommand().parameters[0]+\'\\n\';}eval(script);returntrue;}';
    if (srcLet(GI.command355).replace(/"/g, "'") === stock355) {
        var scripts = new Map();
        GI.command355 = function() {
            startCleanMap = null;
            var script = this.currentCommand().parameters[0] + '\n';
            while (this.nextEventCode() === 655) {
                this._index++;
                script += this.currentCommand().parameters[0] + '\n';
            }
            var fn = scripts.get(script);
            if (fn === undefined) {
                try {
                    fn = new Function(script);
                } catch (e) {
                    fn = null;   // let eval report it exactly as stock does
                }
                if (scripts.size < 4096) scripts.set(script, fn);
            }
            if (fn) fn.call(this);
            else eval(script);
            return true;
        };
    }
    var reVisRangeCmd = /^\s*VISRANGE\s+(\S+)\s*$/i;
    function isVisRangeNoop(img) {
        if (typeof Galv === 'undefined' || !Galv || !Galv.VR) return false;
        if (typeof $gameSystem === 'undefined' || !$gameSystem || $gameSystem.galvVis !== img) return false;
        if (typeof SceneManager === 'undefined' || !SceneManager._scene) return false;
        var sp = SceneManager._scene._spriteset;
        return !!(sp && sp._galvVisRange);
    }
    if (typeof GI.command356 === 'function') {
        var orig356 = GI.command356;
        GI.command356 = function() {
            var p0 = this._params && this._params[0];
            if (typeof p0 === 'string') {
                var vm = reVisRangeCmd.exec(p0);
                if (vm && isVisRangeNoop(vm[1])) return true;
            }
            startCleanMap = null;
            return orig356.apply(this, arguments);
        };
    }
    // Game_Map.events() is called several times per tick and filters with a
    // closure; same new array from a plain loop.
    var stockEvents = 'function(){returnthis._events.filter(function(event){return!!event;});}';
    var stockEventsMZ = 'function(){returnthis._events.filter(event=>!!event);}';
    var eventsSrc = srcLet(Game_Map.prototype.events);
    var eventsIsStock = eventsSrc === stockEvents || eventsSrc === stockEventsMZ;
    var eventsIsSafeEventCheck = !eventsIsStock && (
        eventsSrc === 'function(){returnthis._events.filter((event)=>event&&event.event());}' ||
        eventsSrc === 'function(){returnthis._events.filter(event=>event&&event.event());}' ||
        eventsSrc === 'function(){returnthis._events.filter(function(event){returnevent&&event.event();});}'
    );
    // "Is any event starting?" is asked 10-15 times per tick (player movement,
    // event movement, the map interpreter, Yanfly isEventRunQuick). Track a
    // module-local clean flag invalidated by Game_Event.prototype.start (and
    // script/plugin commands) so repeated checks return false in O(1) without
    // adding any property to $gameMap or Game_Event.
    var isStartingStock = typeof Game_Event === 'function' &&
        srcLet(Game_Event.prototype.isStarting) === 'function(){returnthis._starting;}';
    var clearStartingStock = typeof Game_Event === 'function' &&
        srcLet(Game_Event.prototype.clearStartingFlag) === 'function(){this._starting=false;}';
    if (typeof Game_Event === 'function' && typeof Game_Event.prototype.start === 'function') {
        var origGeStart = Game_Event.prototype.start;
        Game_Event.prototype.start = function() {
            startCleanMap = null;
            return origGeStart.apply(this, arguments);
        };
    }
    var stockAnyStart = 'function(){returnthis.events().some(function(event){returnevent.isStarting();});}';
    var stockAnyStartMZ = 'function(){returnthis.events().some(event=>event.isStarting());}';
    if (eventsIsStock && (srcLet(Game_Map.prototype.isAnyEventStarting) === stockAnyStart ||
                          srcLet(Game_Map.prototype.isAnyEventStarting) === stockAnyStartMZ)) {
        var stockIsStartingFn = isStartingStock ? Game_Event.prototype.isStarting : null;
        Game_Map.prototype.isAnyEventStarting = function() {
            var all = this._events;
            if (startCleanMap === this && startCleanEvs === all && startCleanLen === all.length &&
                (!stockIsStartingFn || Game_Event.prototype.isStarting === stockIsStartingFn)) return false;
            var fastSt = stockIsStartingFn && Game_Event.prototype.isStarting === stockIsStartingFn;
            for (var i = 0; i < all.length; i++) {
                var event = all[i];
                if (event && (fastSt ? event._starting : event.isStarting())) return true;
            }
            startCleanMap = this; startCleanEvs = all; startCleanLen = all.length;
            return false;
        };
    }
    if (typeof Game_Map.prototype.isAnyEventStartingQuick === 'function' &&
        srcLet(Game_Map.prototype.isAnyEventStartingQuick) ===
        'function(){varmax=this._events.length;for(vari=0;i<max;++i){varev=this._events[i];if(ev&&ev.isStarting())returntrue;}returnfalse;}') {
        var stockIsStartingQuickFn = isStartingStock ? Game_Event.prototype.isStarting : null;
        Game_Map.prototype.isAnyEventStartingQuick = function() {
            var all = this._events;
            if (startCleanMap === this && startCleanEvs === all && startCleanLen === all.length &&
                (!stockIsStartingQuickFn || Game_Event.prototype.isStarting === stockIsStartingQuickFn)) return false;
            var fastSt = stockIsStartingQuickFn && Game_Event.prototype.isStarting === stockIsStartingQuickFn;
            for (var i = 0, max = all.length; i < max; ++i) {
                var ev = all[i];
                if (ev && (fastSt ? ev._starting : ev.isStarting())) return true;
            }
            startCleanMap = this; startCleanEvs = all; startCleanLen = all.length;
            return false;
        };
    }
    var stockSetupStartMap = 'function(){varevents=this.events();for(vari=0;i<events.length;i++){varevent=events[i];if(event.isStarting()){event.clearStartingFlag();this._interpreter.setup(event.list(),event.eventId());returntrue;}}returnfalse;}';
    var stockSetupStartMapMZ = 'function(){for(vareventofthis.events()){if(event.isStarting()){event.clearStartingFlag();this._interpreter.setup(event.list(),event.eventId());returntrue;}}returnfalse;}';
    if (eventsIsStock && (srcLet(Game_Map.prototype.setupStartingMapEvent) === stockSetupStartMap ||
                          srcLet(Game_Map.prototype.setupStartingMapEvent) === stockSetupStartMapMZ)) {
        var stockIsStartingSetupFn = isStartingStock ? Game_Event.prototype.isStarting : null;
        Game_Map.prototype.setupStartingMapEvent = function() {
            var all = this._events;
            if (startCleanMap === this && startCleanEvs === all && startCleanLen === all.length &&
                (!stockIsStartingSetupFn || Game_Event.prototype.isStarting === stockIsStartingSetupFn)) return false;
            var fastSt = stockIsStartingSetupFn && Game_Event.prototype.isStarting === stockIsStartingSetupFn;
            for (var i = 0; i < all.length; i++) {
                var event = all[i];
                if (event && (fastSt ? event._starting : event.isStarting())) {
                    startCleanMap = null;
                    event.clearStartingFlag();
                    this._interpreter.setup(event.list(), event.eventId());
                    return true;
                }
            }
            startCleanMap = this; startCleanEvs = all; startCleanLen = all.length;
            return false;
        };
    }
    if (eventsIsStock || eventsIsSafeEventCheck) {
        var evListByMap = typeof WeakMap === 'function' ? new WeakMap() : null;
        var evCheckData = eventsIsSafeEventCheck;
        Game_Map.prototype.events = function() {
            var raw = this._events;
            if (!raw) return [];
            var len = raw.length;
            if (evListByMap && !window.__hrpgNoEventsCache) {
                var last = len > 0 ? raw[len - 1] : null;
                var dm = evCheckData && typeof $dataMap !== 'undefined' ? $dataMap : null;
                var dml = (dm && dm.events) ? dm.events.length : 0;
                var c = evListByMap.get(this);
                if (c && c.src === raw && c.len === len && c.last === last &&
                    c.dm === dm && c.dml === dml && c.list.length === c.count) {
                    return c.list;
                }
                var out = [];
                for (var i = 0; i < len; i++) {
                    var ev = raw[i];
                    if (ev && (!evCheckData || ev.event())) out.push(ev);
                }
                evListByMap.set(this, { src: raw, len: len, last: last, dm: dm, dml: dml, count: out.length, list: out });
                return out;
            }
            var out2 = [];
            for (var j = 0; j < len; j++) {
                var ev2 = raw[j];
                if (ev2 && (!evCheckData || ev2.event())) out2.push(ev2);
            }
            return out2;
        };
        Game_Map.prototype.events.__hrpgEventsFast = true;
        if (evListByMap && !window.__hrpgNoEventsCache) {
            console.log('[logic-fast] zero-alloc Game_Map.events cache on' + (evCheckData ? ' (event-check)' : ''));
        }
    }

    // F2. Autorun common events index. Stock MV scans all $dataCommonEvents
    // every tick; stock MZ allocates a fresh filtered array every tick.
    // Keep a module-local list of trigger===1 entries keyed by $dataCommonEvents.
    var stockAutorunMV = 'function(){for(vari=0;i<$dataCommonEvents.length;i++){varevent=$dataCommonEvents[i];if(event&&event.trigger===1&&$gameSwitches.value(event.switchId)){this._interpreter.setup(event.list);returntrue;}}returnfalse;}';
    var stockAutorunMZ = 'function(){for(varcommonEventofthis.autorunCommonEvents()){if($gameSwitches.value(commonEvent.switchId)){this._interpreter.setup(commonEvent.list);returntrue;}}returnfalse;}';
    var stockAutorunListMZ = 'function(){return$dataCommonEvents.filter(commonEvent=>commonEvent&&commonEvent.trigger===1);}';
    var arSrc = srcLet(Game_Map.prototype.setupAutorunCommonEvent);
    if (arSrc === stockAutorunMV ||
        (arSrc === stockAutorunMZ && srcLet(Game_Map.prototype.autorunCommonEvents) === stockAutorunListMZ)) {
        var arData = null, arLen = -1, arList = null;
        Game_Map.prototype.setupAutorunCommonEvent = function() {
            var all = $dataCommonEvents;
            if (!all) return false;
            if (all !== arData || all.length !== arLen) {
                arData = all;
                arLen = all.length;
                arList = [];
                for (var k = 0; k < arLen; k++) {
                    var ce = all[k];
                    if (ce && ce.trigger === 1) arList.push(ce);
                }
            }
            for (var i = 0; i < arList.length; i++) {
                var event = arList[i];
                if (event && event.trigger === 1 && $gameSwitches.value(event.switchId)) {
                    this._interpreter.setup(event.list);
                    return true;
                }
            }
            return false;
        };
        console.log('[logic-fast] autorun common event index on');
    }

    // G. Compiled event lists. Each command list is turned once into tables:
    // an opcode per command and, for branches, the index its false case jumps
    // to. Half of the commands an MV game runs are block ends (codes 0 and
    // 412, which have no method); a third are conditional branches, many of
    // them actor checks that build fresh arrays (members(), equips()) per
    // test. The compiled run steps over block ends, jumps branches straight
    // to their precomputed end, and answers the common branch conditions with
    // direct, allocation-free versions of MV's own code.
    //
    // Same results: interpreter state (_index, _branch, _indent, _params) is
    // set exactly as stock leaves it after each command. Only these commands
    // run back to back without returning to Game_Interpreter.update: block
    // ends, and branches/else whose condition kind is answered here. They
    // cannot start a wait, a child interpreter or a scene change, so the
    // checks update() makes between commands would pass anyway. Every other
    // command runs through its own (possibly plugin-replaced) method, one per
    // executeCommand call, as stock. A branch condition is answered here only
    // while the methods it would call are still MV's own; otherwise the
    // command's own method runs.
    if (execFast) applyCompiledEvents(GI, skipStock, mzExec, function() { return ++pureEpoch; }, function() { pureEpoch = 0; }, sync);
    applyUniversalRuntimeFast(srcLet, sameFn);

    // H. Map visuals once per drawn frame (ux0:/data/runtime_visuals_every_tick.flag
    // turns it off). The one part of this file that is visual, not logic.
    if (!window.__hrpgVisualsEveryTick) applyVisualsOncePerFrame(src);

    // I. Tilemap repaint, one layer at a time. The canvas tilemap paints each
    // tile into the lower layer and then the upper layer, so a full repaint
    // (every map load, ~285 tiles) switched GPU render targets about a
    // thousand times; on the Vita each switch reloads and stores the whole
    // 912x720 layer (~15 ms). Here the upper layer's draw calls are recorded
    // during the loop and replayed in the same order afterwards: the same
    // calls on the same bitmaps, only no longer interleaved.
    var stockPaintAll = 'function(startX,startY){vartileCols=Math.ceil(this._width/this._tileWidth)+1;vartileRows=Math.ceil(this._height/this._tileHeight)+1;for(vary=0;y<tileRows;y++){for(varx=0;x<tileCols;x++){this._paintTiles(startX,startY,x,y);}}}';
    if (typeof Tilemap !== 'undefined' && src(Tilemap.prototype._paintAllTiles) === stockPaintAll) {
        var paintAll = Tilemap.prototype._paintAllTiles;
        var drawNames = ['clearRect', 'clear', 'bltImage', 'blt', 'fillRect', 'fillAll', 'gradientFillRect',
                         'drawCircle', 'drawText', 'strokeRect', 'adjustTone', 'rotateHue', 'blur'];
        Tilemap.prototype._paintAllTiles = function(startX, startY) {
            var real = this._upperBitmap;
            if (!real || this._lowerBitmap === real) return paintAll.call(this, startX, startY);
            var ops = [], rec = Object.create(real);
            drawNames.forEach(function(name) {
                if (typeof real[name] === 'function')
                    rec[name] = function() { ops.push(name, arguments); };
            });
            this._upperBitmap = rec;
            try { paintAll.call(this, startX, startY); }
            finally { this._upperBitmap = real; }
            for (var i = 0; i < ops.length; i += 2) real[ops[i]].apply(real, ops[i + 1]);
        };
        console.log('[logic-fast] tilemap repaint per layer on');
    }

    // I2. Stale tile layers. Setting tilemap.width or .height (camera/zoom
    // plugins do, e.g. SRD_CameraCore on every map start) runs the canvas
    // tilemap's _createLayers again, which adds a new lower and upper layer
    // but leaves the old ones in the tilemap. Nothing positions them any more,
    // so each of their 4 quarter sprites draws its whole full-screen bitmap
    // every frame, under the live layers (A&L: 16 extra full-screen draws, the
    // GPU was the bottleneck). The PC's WebGL ShaderTilemap builds its layers
    // once, so it shows no stale layers: remove the old ones first.
    function srcNoComments(f) {
        return f ? String(f).replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '').replace(/\s+/g, '') : '';
    }
    var stockCreateLayers = 'function(){varwidth=this._width;varheight=this._height;varmargin=this._margin;vartileCols=Math.ceil(width/this._tileWidth)+1;vartileRows=Math.ceil(height/this._tileHeight)+1;varlayerWidth=tileCols*this._tileWidth;varlayerHeight=tileRows*this._tileHeight;this._lowerBitmap=newBitmap(layerWidth,layerHeight);this._upperBitmap=newBitmap(layerWidth,layerHeight);this._layerWidth=layerWidth;this._layerHeight=layerHeight;this._lowerLayer=newSprite();this._lowerLayer.move(-margin,-margin,width,height);this._lowerLayer.z=0;this._upperLayer=newSprite();this._upperLayer.move(-margin,-margin,width,height);this._upperLayer.z=4;for(vari=0;i<4;i++){this._lowerLayer.addChild(newSprite(this._lowerBitmap));this._upperLayer.addChild(newSprite(this._upperBitmap));}this.addChild(this._lowerLayer);this.addChild(this._upperLayer);}';
    if (typeof Tilemap !== 'undefined' && srcNoComments(Tilemap.prototype._createLayers) === stockCreateLayers) {
        var createLayers = Tilemap.prototype._createLayers;
        var staleRemoved = 0;
        Tilemap.prototype._createLayers = function() {
            var old = [this._lowerLayer, this._upperLayer];
            for (var i = 0; i < 2; i++) {
                if (old[i] && old[i].parent === this) {
                    this.removeChild(old[i]);
                    if (++staleRemoved <= 4) console.log('[logic-fast] stale tile layer removed (' + this._width + 'x' + this._height + ')');
                }
            }
            return createLayers.call(this);
        };
        console.log('[logic-fast] stale tile layer removal on');
    }

    // I3. Tile animation repaints that change nothing. Every 30 updates the
    // tilemap's animation frame ticks and the canvas tilemap runs _paintTiles
    // for every visible cell (~500 on a 1280x720 screen, a few ms on the
    // Vita, as a stutter about twice a second). With the same scroll position
    // and no repaint request, a cell is redrawn only when its map data
    // changed since the last paint or its bottom tile is an animated water
    // tile (A1). When the visible window's map data equals the snapshot of
    // the last paint and holds no A1 tile, stock draws nothing: skip it.
    var stockTm = {
        _paintTiles: "function(startX,startY,x,y){vartableEdgeVirtualId=10000;varmx=startX+x;varmy=startY+y;vardx=(mx*this._tileWidth).mod(this._layerWidth);vardy=(my*this._tileHeight).mod(this._layerHeight);varlx=dx/this._tileWidth;varly=dy/this._tileHeight;vartileId0=this._readMapData(mx,my,0);vartileId1=this._readMapData(mx,my,1);vartileId2=this._readMapData(mx,my,2);vartileId3=this._readMapData(mx,my,3);varshadowBits=this._readMapData(mx,my,4);varupperTileId1=this._readMapData(mx,my-1,1);varlowerTiles=[];varupperTiles=[];if(this._isHigherTile(tileId0)){upperTiles.push(tileId0);}else{lowerTiles.push(tileId0);}if(this._isHigherTile(tileId1)){upperTiles.push(tileId1);}else{lowerTiles.push(tileId1);}lowerTiles.push(-shadowBits);if(this._isTableTile(upperTileId1)&&!this._isTableTile(tileId1)){if(!Tilemap.isShadowingTile(tileId0)){lowerTiles.push(tableEdgeVirtualId+upperTileId1);}}if(this._isOverpassPosition(mx,my)){upperTiles.push(tileId2);upperTiles.push(tileId3);}else{if(this._isHigherTile(tileId2)){upperTiles.push(tileId2);}else{lowerTiles.push(tileId2);}if(this._isHigherTile(tileId3)){upperTiles.push(tileId3);}else{lowerTiles.push(tileId3);}}varlastLowerTiles=this._readLastTiles(0,lx,ly);if(!lowerTiles.equals(lastLowerTiles)||(Tilemap.isTileA1(tileId0)&&this._frameUpdated)){this._lowerBitmap.clearRect(dx,dy,this._tileWidth,this._tileHeight);for(vari=0;i<lowerTiles.length;i++){varlowerTileId=lowerTiles[i];if(lowerTileId<0){this._drawShadow(this._lowerBitmap,shadowBits,dx,dy);}elseif(lowerTileId>=tableEdgeVirtualId){this._drawTableEdge(this._lowerBitmap,upperTileId1,dx,dy);}else{this._drawTile(this._lowerBitmap,lowerTileId,dx,dy);}}this._writeLastTiles(0,lx,ly,lowerTiles);}varlastUpperTiles=this._readLastTiles(1,lx,ly);if(!upperTiles.equals(lastUpperTiles)){this._upperBitmap.clearRect(dx,dy,this._tileWidth,this._tileHeight);for(varj=0;j<upperTiles.length;j++){this._drawTile(this._upperBitmap,upperTiles[j],dx,dy);}this._writeLastTiles(1,lx,ly,upperTiles);}}",
        _readMapData: "function(x,y,z){if(this._mapData){varwidth=this._mapWidth;varheight=this._mapHeight;if(this.horizontalWrap){x=x.mod(width);}if(this.verticalWrap){y=y.mod(height);}if(x>=0&&x<width&&y>=0&&y<height){returnthis._mapData[(z*height+y)*width+x]||0;}else{return0;}}else{return0;}}",
        _isHigherTile: "function(tileId){returnthis.flags[tileId]&0x10;}",
        _isTableTile: "function(tileId){returnTilemap.isTileA2(tileId)&&(this.flags[tileId]&0x80);}",
        _isOverpassPosition: "function(mx,my){returnfalse;}"
    };
    var tmStock = typeof Tilemap !== 'undefined' && Tilemap.prototype._paintAllTiles !== undefined &&
        Object.keys(stockTm).every(function(k) { return srcNoComments(Tilemap.prototype[k]) === stockTm[k]; });
    if (tmStock && !window.__hrpgNoAnimSkip) {
        var paintAll2 = Tilemap.prototype._paintAllTiles;
        var tmFns = {};
        Object.keys(stockTm).forEach(function(k) { tmFns[k] = Tilemap.prototype[k]; });
        var snaps = new WeakMap(), animSkips = 0, animPaints = 0;
        var TA1 = Tilemap.TILE_ID_A1, TA2 = Tilemap.TILE_ID_A2;
        // The values _paintTiles reads for the window, in its read order.
        function readWindow(tm, startX, startY, out) {
            var cols = Math.ceil(tm._width / tm._tileWidth) + 1, rows = Math.ceil(tm._height / tm._tileHeight) + 1;
            var n = cols * rows * 6, a = out && out.length === n ? out : new Int32Array(n), k = 0, hasA1 = false;
            for (var y = 0; y < rows; y++) {
                for (var x = 0; x < cols; x++) {
                    var mx = startX + x, my = startY + y;
                    var t0 = tm._readMapData(mx, my, 0);
                    if (t0 >= TA1 && t0 < TA2) hasA1 = true;
                    a[k++] = t0;
                    a[k++] = tm._readMapData(mx, my, 1);
                    a[k++] = tm._readMapData(mx, my, 2);
                    a[k++] = tm._readMapData(mx, my, 3);
                    a[k++] = tm._readMapData(mx, my, 4);
                    a[k++] = tm._readMapData(mx, my - 1, 1);
                }
            }
            return {data: a, hasA1: hasA1};
        }
        // Everything else a paint depends on, compared by identity/value.
        function sameKey(s, tm, startX, startY) {
            return s.startX === startX && s.startY === startY && s.mapData === tm._mapData &&
                s.mapW === tm._mapWidth && s.mapH === tm._mapHeight && s.flags === tm.flags &&
                s.lastTiles === tm._lastTiles && s.w === tm._width && s.h === tm._height &&
                s.tw === tm._tileWidth && s.th === tm._tileHeight && s.lw === tm._layerWidth &&
                s.lh === tm._layerHeight && s.hw === tm.horizontalWrap && s.vw === tm.verticalWrap &&
                s.lower === tm._lowerBitmap && s.upper === tm._upperBitmap;
        }
        function stillStock(tm) {
            for (var k in tmFns) if (tm[k] !== tmFns[k]) return false;
            return Tilemap.TILE_ID_A1 === TA1 && Tilemap.TILE_ID_A2 === TA2;
        }
        Tilemap.prototype._paintAllTiles = function(startX, startY) {
            var s = snaps.get(this);
            if (s && !this._needsRepaint && this._frameUpdated && stillStock(this) && sameKey(s, this, startX, startY)) {
                var cur = readWindow(this, startX, startY, s.scratch);
                s.scratch = cur.data;
                var same = !cur.hasA1;
                if (same) {
                    var a = cur.data, b = s.data;
                    for (var i = 0; i < a.length; i++) if (a[i] !== b[i]) { same = false; break; }
                }
                if (same) { animSkips++; return; }
            }
            var r = paintAll2.call(this, startX, startY);
            animPaints++;
            if (stillStock(this)) {
                var w = readWindow(this, startX, startY, s && s.data);
                snaps.set(this, {startX: startX, startY: startY, mapData: this._mapData, mapW: this._mapWidth,
                    mapH: this._mapHeight, flags: this.flags, lastTiles: this._lastTiles, w: this._width,
                    h: this._height, tw: this._tileWidth, th: this._tileHeight, lw: this._layerWidth,
                    lh: this._layerHeight, hw: this.horizontalWrap, vw: this.verticalWrap,
                    lower: this._lowerBitmap, upper: this._upperBitmap, data: w.data,
                    scratch: s ? s.scratch : null});
            } else snaps.delete(this);
            return r;
        };
        window.__hrpgAnimSkipStats = function() { return {skips: animSkips, paints: animPaints}; };
        console.log('[logic-fast] tile animation repaint skip on');
    }

    // P. Picture sprites with no picture. MV keeps a sprite for each of the
    // 100 picture ids and updates every one each update; with no picture set
    // and the sprite already blank, stock update changes nothing beyond
    // calling picture(). Then only picture() is called.
    var stockPic = {
        update: "function(){Sprite.prototype.update.call(this);this.updateBitmap();if(this.visible){this.updateOrigin();this.updatePosition();this.updateScale();this.updateTone();this.updateOther();}}",
        updateMZ: "function(){Sprite_Clickable.prototype.update.call(this);this.updateBitmap();if(this.visible){this.updateOrigin();this.updatePosition();this.updateScale();this.updateTone();this.updateOther();}}",
        updateBitmap: "function(){varpicture=this.picture();if(picture){varpictureName=picture.name();if(this._pictureName!==pictureName){this._pictureName=pictureName;this.loadBitmap();}this.visible=true;}else{this._pictureName='';this.bitmap=null;this.visible=false;}}"
    };
    var stockSpriteUpdate = "function(){this.children.forEach(function(child){if(child.update){child.update();}});}",
        stockSpriteUpdateMZ = "function(){for(varchildofthis.children){if(child.update){child.update();}}}";
    if (typeof Sprite !== 'undefined' &&
        (srcLet(Sprite.prototype.update) === stockSpriteUpdate || srcLet(Sprite.prototype.update) === stockSpriteUpdateMZ)) {
        Sprite.prototype.update = function() {
            var ch = this.children, n = ch.length;
            for (var i = 0; i < n; i++) {
                var child = ch[i];
                if (child && child.update) child.update();
            }
        };
    }
    if (typeof WindowLayer !== 'undefined' &&
        (srcLet(WindowLayer.prototype.update) === stockSpriteUpdate || srcLet(WindowLayer.prototype.update) === stockSpriteUpdateMZ)) {
        WindowLayer.prototype.update = function() {
            var ch = this.children, n = ch.length;
            for (var i = 0; i < n; i++) {
                var child = ch[i];
                if (child && child.update) child.update();
            }
        };
    }
    if (typeof Window !== 'undefined' && Window.prototype) {
        var stockWinUpd = 'function(){if(this.active){this._animationCount++;}this.children.forEach(function(child){if(child.update){child.update();}});}';
        var stockWinUpdMZ = 'function(){if(this.active){this._animationCount++;}for(varchildofthis.children){if(child.update){child.update();}}}';
        if (srcLet(Window.prototype.update) === stockWinUpd || srcLet(Window.prototype.update) === stockWinUpdMZ) {
            Window.prototype.update = function() {
                if (this.active) this._animationCount++;
                var ch = this.children, n = ch.length;
                for (var i = 0; i < n; i++) {
                    var child = ch[i];
                    if (child && child.update) child.update();
                }
            };
        }
        var lazyWinSkin = false;
        var origWinRefreshBack = null, origWinRefreshFrame = null;
        if (typeof Window.prototype._refreshBack === 'function' &&
            typeof Window.prototype._refreshFrame === 'function' &&
            !window.__hrpgNoLazyWindowSkin) {
            var rbSrc = srcLet(Window.prototype._refreshBack);
            var rfSrc = srcLet(Window.prototype._refreshFrame);
            if (rbSrc.indexOf('this._windowBackSprite.bitmap=') !== -1 &&
                rbSrc.indexOf('newBitmap(') !== -1 &&
                rfSrc.indexOf('this._windowFrameSprite.bitmap=') !== -1 &&
                rfSrc.indexOf('newBitmap(') !== -1) {
                origWinRefreshBack = Window.prototype._refreshBack;
                origWinRefreshFrame = Window.prototype._refreshFrame;
                // GPU-scaled MV Window._refreshBack: cache one 96x96 toned gradient +
                // one 96x96 toned pattern per (windowskin, tone) instead of allocating a
                // full WxH mutable canvas for every window (~10-15 MB RAM saved in menus/battles).
                var stockRefreshBackMv = 'function(){varm=this._margin;varw=this._width-m*2;varh=this._height-m*2;varbitmap=newBitmap(w,h);this._windowBackSprite.bitmap=bitmap;this._windowBackSprite.setFrame(0,0,w,h);this._windowBackSprite.move(m,m);if(w>0&&h>0&&this._windowskin){varp=96;bitmap.blt(this._windowskin,0,0,p,p,0,0,w,h);for(vary=0;y<h;y+=p){for(varx=0;x<w;x+=p){bitmap.blt(this._windowskin,0,p,p,p,x,y,p,p);}}vartone=this._colorTone;bitmap.adjustTone(tone[0],tone[1],tone[2]);}}';
                var TilingCtor = (typeof PIXI !== 'undefined') && ((PIXI.extras && PIXI.extras.TilingSprite) || PIXI.TilingSprite);
                var gpuWinBack = (rbSrc === stockRefreshBackMv && typeof TilingCtor === 'function' &&
                                  typeof Bitmap === 'function' && !window.__hrpgNoGpuWinBack);
                if (gpuWinBack) {
                    var wbSkinCache = typeof WeakMap === 'function' ? new WeakMap() : null;
                    var getGpuWinBackEntry = function(skin, r, g, b) {
                        if (!skin || !skin.isReady() || !wbSkinCache) return null;
                        var byTone = wbSkinCache.get(skin);
                        if (!byTone) { byTone = Object.create(null); wbSkinCache.set(skin, byTone); }
                        var key = (r | 0) + ',' + (g | 0) + ',' + (b | 0);
                        var ent = byTone[key];
                        if (ent) return ent;
                        var keys = Object.keys(byTone);
                        if (keys.length >= 16) delete byTone[keys[0]];
                        var p = 96;
                        var bg = new Bitmap(p, p);
                        bg.__hrpgShared = true;
                        if (bg._canvas) bg._canvas.__hrpgShared = true;
                        if (bg.__canvas) bg.__canvas.__hrpgShared = true;
                        bg.blt(skin, 0, 0, p, p, 0, 0, p, p);
                        if (r || g || b) bg.adjustTone(r, g, b);
                        var pat = new Bitmap(p, p);
                        pat.__hrpgShared = true;
                        if (pat._canvas) pat._canvas.__hrpgShared = true;
                        if (pat.__canvas) pat.__canvas.__hrpgShared = true;
                        pat.blt(skin, 0, p, p, p, 0, 0, p, p);
                        if (r || g || b) pat.adjustTone(r, g, b);
                        var patTex = new PIXI.Texture(pat._baseTexture, new PIXI.Rectangle(0, 0, p, p));
                        ent = { bg: bg, pat: pat, patTex: patTex };
                        byTone[key] = ent;
                        return ent;
                    };
                    var origBackRef = origWinRefreshBack;
                    origWinRefreshBack = function() {
                        var m = this._margin;
                        var w = this._width - m * 2;
                        var h = this._height - m * 2;
                        var spr = this._windowBackSprite;
                        if (!spr) return origBackRef.call(this);
                        if (w <= 0 || h <= 0 || !this._windowskin || !this._windowskin.isReady()) {
                            if (spr._hrpgBackPat) spr._hrpgBackPat.visible = false;
                            spr.scale.set(1, 1);
                            return origBackRef.call(this);
                        }
                        var tone = this._colorTone || [0, 0, 0];
                        var ent = getGpuWinBackEntry(this._windowskin, tone[0] || 0, tone[1] || 0, tone[2] || 0);
                        if (!ent) {
                            if (spr._hrpgBackPat) spr._hrpgBackPat.visible = false;
                            spr.scale.set(1, 1);
                            return origBackRef.call(this);
                        }
                        spr.bitmap = ent.bg;
                        spr.setFrame(0, 0, 96, 96);
                        spr.move(m, m);
                        spr.scale.set(w / 96, h / 96);
                        var patSpr = spr._hrpgBackPat;
                        if (!patSpr) {
                            patSpr = new TilingCtor(ent.patTex, w, h);
                            spr._hrpgBackPat = patSpr;
                            spr.addChild(patSpr);
                        } else {
                            if (patSpr.texture !== ent.patTex) patSpr.texture = ent.patTex;
                            patSpr.width = w;
                            patSpr.height = h;
                            patSpr.visible = true;
                        }
                        patSpr.scale.set(96 / w, 96 / h);
                    };
                }
                lazyWinSkin = true;
                Window.prototype._refreshBack = function() {
                    if (this._windowBackSprite && !this._hrpgFlushingWin) {
                        this._hrpgBackDirty = true;
                        return;
                    }
                    this._hrpgBackDirty = false;
                    return origWinRefreshBack.call(this);
                };
                Window.prototype._refreshFrame = function() {
                    if (this._windowFrameSprite && !this._hrpgFlushingWin) {
                        this._hrpgFrameDirty = true;
                        return;
                    }
                    this._hrpgFrameDirty = false;
                    return origWinRefreshFrame.call(this);
                };
                console.log('[logic-fast] lazy MV Window skin painting on' + (gpuWinBack ? ' (GPU back)' : ''));
            }
        }
        var stockWinUT = 'function(){this._updateCursor();this._updateArrows();this._updatePauseSign();this._updateContents();PIXI.Container.prototype.updateTransform.call(this);}';
        var isStockWinUT = srcLet(Window.prototype.updateTransform) === stockWinUT;
        if (isStockWinUT || lazyWinSkin) {
            var origWinUT = Window.prototype.updateTransform;
            Window.prototype.updateTransform = function() {
                if (lazyWinSkin && this._openness > 0 && this.visible &&
                    (this._hrpgBackDirty || this._hrpgFrameDirty)) {
                    this._hrpgFlushingWin = true;
                    window.__hrpgInWinSkin = (window.__hrpgInWinSkin || 0) + 1;
                    try {
                        if (this._hrpgBackDirty) {
                            this._hrpgBackDirty = false;
                            var prevBack = this._windowBackSprite && this._windowBackSprite.bitmap;
                            origWinRefreshBack.call(this);
                            var nextBack = this._windowBackSprite && this._windowBackSprite.bitmap;
                            if (nextBack && nextBack !== prevBack) {
                                if (!nextBack.__hrpgShared) nextBack.__hrpgWindowPart = this;
                                if (prevBack && !prevBack.__hrpgShared && prevBack.__hrpgWindowPart === this) {
                                    prevBack.__hrpgWindowPart = null;
                                    var prevBc = !prevBack._url && (prevBack.__canvas || prevBack._canvas);
                                    if (prevBc && !prevBc.__hrpgShared && typeof prevBc.__hrpgRelease === 'function') prevBc.__hrpgRelease();
                                }
                            }
                        }
                        if (this._hrpgFrameDirty) {
                            this._hrpgFrameDirty = false;
                            var prevFrame = this._windowFrameSprite && this._windowFrameSprite.bitmap;
                            origWinRefreshFrame.call(this);
                            var nextFrame = this._windowFrameSprite && this._windowFrameSprite.bitmap;
                            if (nextFrame && nextFrame !== prevFrame) {
                                nextFrame.__hrpgWindowPart = this;
                                if (prevFrame && prevFrame.__hrpgWindowPart === this) {
                                    prevFrame.__hrpgWindowPart = null;
                                    var prevFc = !prevFrame._url && (prevFrame.__canvas || prevFrame._canvas);
                                    if (prevFc && typeof prevFc.__hrpgRelease === 'function') prevFc.__hrpgRelease();
                                }
                            }
                        }
                    } finally {
                        window.__hrpgInWinSkin--;
                        this._hrpgFlushingWin = false;
                    }
                }
                if (isStockWinUT && this._openness <= 0 &&
                    this._windowSpriteContainer && this._windowSpriteContainer.scale.y === 0 &&
                    this._windowSpriteContainer.worldTransform &&
                    this._windowSpriteContainer.worldTransform.d === 0 &&
                    this._windowContentsSprite && !this._windowContentsSprite.visible &&
                    this._windowCursorSprite && !this._windowCursorSprite.visible &&
                    this._downArrowSprite && !this._downArrowSprite.visible &&
                    this._upArrowSprite && !this._upArrowSprite.visible &&
                    this._windowPauseSignSprite && !this._windowPauseSignSprite.visible &&
                    this.children.length === 6) {
                    this._boundsID++;
                    this.transform.updateTransform(this.parent.transform);
                    this.worldAlpha = this.alpha * this.parent.worldAlpha;
                    return;
                }
                return origWinUT.call(this);
            };
        }
    }
    // MV clears and paints the entire party status once for each battler
    // (enemies included) inside a single synchronous endTurn. Only the last
    // paint reaches the renderer. Keep YEP's outer turn handling and the
    // per-battler status and log effects. Leave custom refresh hooks alone.
    if (window.Yanfly && Yanfly.BEC && window.BattleManager && window.Window_BattleStatus &&
        __hrpgFnv(srcLet(Yanfly.BEC.BattleManager_endTurn)) === 881388613 &&
        srcLet(BattleManager.refreshStatus) === 'function(){this._statusWindow.refresh();}') {
        (function() {
            var proto = Window_BattleStatus.prototype;
            var paint = BattleManager.refreshStatus;
            var members = BattleManager.allBattleMembers;
            if (!window.Window_BattleLog ||
                srcLet(members) !== "function(){return$gameParty.members().concat($gameTroop.members());}") return;
            var affected = Window_BattleLog.prototype.displayAutoAffectedStatus;
            var regen = Window_BattleLog.prototype.displayRegeneration;
            if (srcLet(affected) !== "function(target){if(target.result().isStatusAffected()){this.displayAffectedStatus(target,null);this.push('clear');}}" ||
                srcLet(regen) !== "function(subject){this.push('popupDamage',subject);}") return;
            var original = Yanfly.BEC.BattleManager_endTurn;
            // Normalized MV methods shared by the stock HUD and the
            // OctoBattle / PrettySleekGauges layout.
            var expected = {
                refresh: 2408499148, drawAllItems: 2013803949, drawItem: 4147158392,
                drawGaugeArea: 3499960246, drawGaugeAreaWithTp: 2923421246,
                drawGaugeAreaWithoutTp: 485953160, drawActorIcons: 982068441,
                drawActorName: 4011525584, drawGauge: 1633846103, drawIcon: 1863845466,
                drawBasicArea: 3962025079, drawActorHp: 614840120,
                drawActorMp: 846796945, drawActorTp: 1702761060
            };
            if (__hrpgFnv(srcLet(proto.drawBasicArea)) === 4158236362) {
                expected.drawBasicArea = 4158236362;
                expected.drawBoostIcons = 659849314;
                expected.drawSmallBoostIcon = 1622661096;
                expected.drawActorHp = 1542877336;
                expected.drawActorMp = 3687314661;
                expected.drawActorTp = 569087358;
                expected.drawAnimatedGauge = 2598155776;
            }
            var keys = Object.keys(expected), refs = [];
            for (var i = 0; i < keys.length; ++i) {
                var fn = proto[keys[i]];
                if (__hrpgFnv(srcLet(fn)) !== expected[keys[i]]) return;
                refs.push(fn);
            }
            function canBatch(bm) {
                var w = bm._statusWindow;
                if (!w || w.constructor !== Window_BattleStatus || bm.refreshStatus !== paint ||
                    bm.allBattleMembers !== members || !bm._logWindow ||
                    bm._logWindow.displayAutoAffectedStatus !== affected ||
                    bm._logWindow.displayRegeneration !== regen) return false;
                for (var i = 0; i < keys.length; ++i)
                    if (w[keys[i]] !== refs[i]) return false;
                return true;
            }
            Yanfly.BEC.BattleManager_endTurn = function() {
                if (!canBatch(this)) return original.apply(this, arguments);
                this._phase = 'turnEnd';
                this._preemptive = false;
                this._surprise = false;
                this.allBattleMembers().forEach(function(battler, index, members) {
                    battler.onTurnEnd();
                    if (index === members.length - 1 || !canBatch(this)) this.refreshStatus();
                    this._logWindow.displayAutoAffectedStatus(battler);
                    this._logWindow.displayRegeneration(battler);
                }, this);
                if (this.isForcedTurn()) this._turnForced = false;
            };
            console.log('[logic-fast] batched MV turn-end status on');
        })();
    }
    // YEP attaches an always-open selection window per enemy directly to
    // Scene_Battle. A fully faded selector draws nothing, even though its
    // openness is 255. Only skip traversal for the stock six-part layout.
    // Resume layout on the first active tick, before any fade-in or drawing.
    if (typeof Window_EnemyVisualSelect === 'function' &&
        typeof Scene_Battle === 'function' && typeof Window === 'function' &&
        typeof PIXI !== 'undefined' && PIXI.Container && window.Yanfly && Yanfly.BEC) {
        var ep = Window_EnemyVisualSelect.prototype;
        var renderSelection = ep.renderCanvas, transformSelection = ep.updateTransform;
        if (typeof renderSelection === 'function' && renderSelection === PIXI.Container.prototype.renderCanvas &&
            transformSelection === Window.prototype.updateTransform && isStockWinUT &&
            srcLet(ep.update) === 'function(){Window_Base.prototype.update.call(this);if(!this._battler)return;this.updateWindowAspects();}') {
            function transparentSelector(w) {
                return w.parent instanceof Scene_Battle && !w._mask && w.children.length === 6 &&
                    w._windowSpriteContainer && w._windowSpriteContainer.alpha === 0 &&
                    w._windowContentsSprite && w._windowContentsSprite.alpha === 0 &&
                    w._cursorRect && !w._cursorRect.width && !w._cursorRect.height &&
                    !w.pause && !w.downArrowVisible && !w.upArrowVisible;
            }
            var aspects = ep.updateWindowAspects;
            if (srcLet(aspects) === 'function(){this.updateBattlerName();this.updateWindowSize();this.updateWindowPosition();this.updateOpacity();this.updateRefresh();this.updateCursor();}' &&
                srcLet(ep.isShowWindow) === 'function(){varscene=SceneManager._scene;if(!scene._enemyWindow)returnfalse;varenemyWindow=scene._enemyWindow;if(!enemyWindow.active)returnfalse;if(!this._battler.isAppeared())returnfalse;if(this._battler.isDead()){returnenemyWindow._selectDead;}returnenemyWindow._enemies.contains(this._battler);}' &&
                srcLet(ep.updateOpacity) === 'function(){if(this.isShowWindow()){this.contentsOpacity+=32;}else{this.contentsOpacity-=32;}}') {
                var showTarget = ep.isShowWindow, fadeTarget = ep.updateOpacity;
                ep.updateWindowAspects = function() {
                    var scene = SceneManager._scene;
                    if (scene && scene === this.parent && scene._enemyWindow && !scene._enemyWindow.active &&
                        this.isShowWindow === showTarget && this.updateOpacity === fadeTarget &&
                        transparentSelector(this)) return;
                    return aspects.call(this);
                };
                console.log('[logic-fast] deferred YEP target layout on');
            }
            ep.updateTransform = function() {
                if (!transparentSelector(this)) return transformSelection.call(this);
                this._boundsID++;
                this.transform.updateTransform(this.parent.transform);
                this.worldAlpha = this.alpha * this.parent.worldAlpha;
            };
            ep.renderCanvas = function(renderer) {
                if (!transparentSelector(this)) return renderSelection.call(this, renderer);
            };
            ep.renderCanvas.__hrpgBatchSafe = true;
            console.log('[logic-fast] transparent YEP target windows on');
        }
    }
    if (typeof Tilemap !== 'undefined') {
        var stockTmUpdate = "function(){this.animationCount++;this.animationFrame=Math.floor(this.animationCount/30);this.children.forEach(function(child){if(child.update){child.update();}});for(vari=0;i<this.bitmaps.length;i++){if(this.bitmaps[i]){this.bitmaps[i].touch();}}}";
        var stockTmUpdateMZ = "function(){this.animationCount++;this.animationFrame=Math.floor(this.animationCount/30);for(varchildofthis.children){if(child.update){child.update();}}}";
        var canParkEmpty = typeof Sprite_Character === 'function' && typeof WeakMap === 'function' &&
            !window.__hrpgNoParkEmptyChars && window.__hrpgWalkFast && window.__hrpgWalkFast.offscreen;
        var canParkOff = canParkEmpty && !window.__hrpgNoParkOffscreenChars &&
            typeof Game_Event === 'function' && typeof Game_CharacterBase === 'function' &&
            typeof Graphics !== 'undefined' &&
            (srcLet(Game_CharacterBase.prototype.screenX) === 'function(){vartw=$gameMap.tileWidth();returnMath.round(this.scrolledX()*tw+tw/2);}' ||
             srcLet(Game_CharacterBase.prototype.screenX) === 'function(){vartw=$gameMap.tileWidth();returnMath.floor(this.scrolledX()*tw+tw/2);}') &&
            (srcLet(Game_CharacterBase.prototype.screenY) === 'function(){varth=$gameMap.tileHeight();returnMath.round(this.scrolledY()*th+th-this.shiftY()-this.jumpHeight());}' ||
             srcLet(Game_CharacterBase.prototype.screenY) === 'function(){varth=$gameMap.tileHeight();returnMath.floor(this.scrolledY()*th+th-this.shiftY()-this.jumpHeight());}') &&
            srcLet(Game_CharacterBase.prototype.scrolledX) === 'function(){return$gameMap.adjustX(this._realX);}' &&
            srcLet(Game_CharacterBase.prototype.scrolledY) === 'function(){return$gameMap.adjustY(this._realY);}';
        var parkedMap = canParkEmpty ? new WeakMap() : null;
        var parkStats = { parked: 0, woke: 0, offParked: 0, offWoke: 0 };
        var scUpdRef = canParkEmpty ? Sprite_Character.prototype.update : null;
        var FLp = window.__hrpgFlags || (window.__hrpgFlags = {});
        if (canParkEmpty) window.__hrpgParkStats = function() { return parkStats; };
        function updateTilemapChildren(tm) {
            var ch = tm.children, n = ch.length;
            if (!canParkEmpty || FLp.skipScUpdate || FLp.noPark || Sprite_Character.prototype.update !== scUpdRef) {
                var st0 = parkedMap ? parkedMap.get(tm) : null;
                if (st0) {
                    while (st0.empty.length) tm.addChild(st0.empty.pop());
                    while (st0.off.length) tm.addChild(st0.off.pop());
                    ch = tm.children; n = ch.length;
                }
                for (var i0 = 0; i0 < n; i0++) {
                    var c0 = ch[i0];
                    if (c0 && c0.update) c0.update();
                }
                return;
            }
            var st = parkedMap.get(tm);
            if (!st) { st = { empty: [], off: [] }; parkedMap.set(tm, st); }
            var parked = st.empty, off = st.off;
            var gm = typeof $gameMap !== 'undefined' ? $gameMap : null;
            var gs = typeof $gameScreen !== 'undefined' ? $gameScreen : null;
            var dm = typeof $dataMap !== 'undefined' ? $dataMap : null;
            var gt = typeof $gameTemp !== 'undefined' ? $gameTemp : null;
            var hasAnimQ = gt && gt._animationQueue && gt._animationQueue.length > 0;
            var offOk = canParkOff && gm && dm && (dm.scrollType | 0) === 0 &&
                (!gs || gs._zoomScale >= 1);
            var minTx = 0, maxTx = 0, minTy = 0, maxTy = 0;
            if (offOk) {
                var tw = gm.tileWidth(), th = gm.tileHeight();
                var dx = gm._displayX, dy = gm._displayY;
                var mTx = 320 / tw, mTy = 320 / th;
                minTx = dx - mTx;
                maxTx = dx + (Graphics.width + 320) / tw;
                minTy = dy - mTy;
                maxTy = dy + (Graphics.height + 320) / th;
            }
            for (var p = parked.length - 1; p >= 0; p--) {
                var sp = parked[p], chr = sp._character;
                if (!chr || chr._characterName || chr._tileId || chr._animationId > 0 || chr._balloonId > 0 ||
                    chr._animationPlaying || chr._balloonPlaying || sp.children.length !== 0 || sp._mask || hasAnimQ) {
                    parked[p] = parked[parked.length - 1];
                    parked.pop();
                    tm.addChild(sp);
                    parkStats.woke++;
                }
            }
            if (off.length) {
                if (!offOk || hasAnimQ) {
                    for (var q0 = off.length - 1; q0 >= 0; q0--) {
                        tm.addChild(off[q0]);
                        parkStats.offWoke++;
                    }
                    off.length = 0;
                } else {
                    for (var q = off.length - 1; q >= 0; q--) {
                        var osp = off[q], ochr = osp._character;
                        if (!ochr ||
                            (ochr._realX >= minTx && ochr._realX <= maxTx && ochr._realY >= minTy && ochr._realY <= maxTy) ||
                            ochr._animationId > 0 || ochr._balloonId > 0 ||
                            ochr._animationPlaying || ochr._balloonPlaying ||
                            ochr._jumpCount > 0 || osp.children.length !== 0 || osp._mask) {
                            off[q] = off[off.length - 1];
                            off.pop();
                            tm.addChild(osp);
                            parkStats.offWoke++;
                        }
                    }
                }
            }
            ch = tm.children; n = ch.length;
            var toParkEmpty = null, toParkOff = null;
            for (var i = 0; i < n; i++) {
                var child = ch[i];
                if (!child) continue;
                if (child.update) child.update();
                if (child.constructor === Sprite_Character && child.update === scUpdRef &&
                    child.children.length === 0 && !child._mask && !child._upperBody && !child._balloonSprite &&
                    (!child._animationSprites || child._animationSprites.length === 0)) {
                    var cch = child._character;
                    if (!cch || cch._animationId > 0 || cch._balloonId > 0 ||
                        cch._animationPlaying || cch._balloonPlaying || hasAnimQ) continue;
                    var cbm = child._bitmap;
                    if (!child._tileId && !child._characterName && !cch._tileId && !cch._characterName &&
                        (!cbm || (cbm.width <= 1 && cbm.height <= 1 && cbm._url === ''))) {
                        if (!toParkEmpty) toParkEmpty = [];
                        toParkEmpty.push(child);
                    } else if (offOk && cch.constructor === Game_Event && !(cch._jumpCount > 0) &&
                        cbm !== null && child._characterName === cch._characterName && child._tileId === cch._tileId &&
                        (!child._frame || (child._frame.width <= 224 && child._frame.height <= 224)) &&
                        (cch._realX < minTx || cch._realX > maxTx || cch._realY < minTy || cch._realY > maxTy)) {
                        if (!toParkOff) toParkOff = [];
                        toParkOff.push(child);
                    }
                }
            }
            if (toParkEmpty) {
                for (var k = 0; k < toParkEmpty.length; k++) {
                    var pk = toParkEmpty[k];
                    tm.removeChild(pk);
                    parked.push(pk);
                    parkStats.parked++;
                }
            }
            if (toParkOff) {
                for (var k2 = 0; k2 < toParkOff.length; k2++) {
                    var pk2 = toParkOff[k2];
                    tm.removeChild(pk2);
                    off.push(pk2);
                    parkStats.offParked++;
                }
            }
        }
        if (srcLet(Tilemap.prototype.update) === stockTmUpdate) {
            Tilemap.prototype.update = function() {
                this.animationCount++;
                this.animationFrame = Math.floor(this.animationCount / 30);
                updateTilemapChildren(this);
                var bms = this.bitmaps;
                for (var j = 0; j < bms.length; j++) {
                    if (bms[j]) bms[j].touch();
                }
            };
            if (canParkEmpty) console.log('[logic-fast] Sprite_Character parking on (offscreen=' + canParkOff + ')');
        } else if (srcLet(Tilemap.prototype.update) === stockTmUpdateMZ) {
            Tilemap.prototype.update = function() {
                this.animationCount++;
                this.animationFrame = Math.floor(this.animationCount / 30);
                updateTilemapChildren(this);
            };
            if (canParkEmpty) console.log('[logic-fast] Sprite_Character parking on (offscreen=' + canParkOff + ')');
        }
        var stockSort = "function(){this.children.sort(this._compareChildOrder.bind(this));}";
        var stockCmp = "function(a,b){if(a.z!==b.z){returna.z-b.z;}elseif(a.y!==b.y){returna.y-b.y;}else{returna.spriteId-b.spriteId;}}";
        var veFogCmp = "function(a,b){if((a.z||0)!==(b.z||0)){return(a.z||0)-(b.z||0);}elseif((a.y||0)!==(b.y||0)){return(a.y||0)-(b.y||0);}else{returna.spriteId-b.spriteId;}}";
        var yepGfdCmp = "function(a,b){if(a.z!==b.z){returna.z-b.z;}elseif(a.y!==b.y){returna.y-b.y;}elseif(a.x!==b.x){returna.x-b.x;}else{returna.spriteId-b.spriteId;}}";
        var cmpSrc = srcLet(Tilemap.prototype._compareChildOrder);
        if ((Tilemap.prototype._sortChildren.__hrpgSortHelper ||
             srcLet(Tilemap.prototype._sortChildren) === stockSort) &&
            (cmpSrc === stockCmp || cmpSrc === veFogCmp || cmpSrc === yepGfdCmp)) {
            var stockCmpFn = Tilemap.prototype._compareChildOrder;
            var cmpZeroDefault = (cmpSrc === veFogCmp);
            var cmpWithX = (cmpSrc === yepGfdCmp);
            Tilemap.prototype._sortChildren = function() {
                if (this._compareChildOrder !== stockCmpFn) {
                    this.children.sort(this._compareChildOrder.bind(this));
                    return;
                }
                var ch = this.children, n = ch.length;
                if (n <= 1) return;
                // Inlined insertion sort: O(N) with zero comparator calls when
                // 0-few sprites moved; falls back to Array.sort if >64 shifts.
                var shifts = 0;
                if (cmpZeroDefault) {
                    for (var i = 1; i < n; i++) {
                        var cur = ch[i], cz = cur.z || 0, cy = cur.y || 0, cs = cur.spriteId;
                        var prev = ch[i - 1], pz = prev.z || 0, py = prev.y || 0;
                        if (pz < cz || (pz === cz && (py < cy || (py === cy && prev.spriteId <= cs)))) continue;
                        var j = i - 1;
                        while (j >= 0) {
                            var p = ch[j], jz = p.z || 0, jy = p.y || 0;
                            if (jz < cz || (jz === cz && (jy < cy || (jy === cy && p.spriteId <= cs)))) break;
                            ch[j + 1] = p;
                            j--;
                            if (++shifts > 64) {
                                ch[j + 1] = cur;
                                ch.sort(stockCmpFn);
                                return;
                            }
                        }
                        ch[j + 1] = cur;
                    }
                } else if (cmpWithX) {
                    for (var i3 = 1; i3 < n; i3++) {
                        var cur3 = ch[i3], cz3 = cur3.z, cy3 = cur3.y, cx3 = cur3.x, cs3 = cur3.spriteId;
                        var prev3 = ch[i3 - 1];
                        if (prev3.z < cz3 || (prev3.z === cz3 && (prev3.y < cy3 || (prev3.y === cy3 && (prev3.x < cx3 || (prev3.x === cx3 && prev3.spriteId <= cs3)))))) continue;
                        var j3 = i3 - 1;
                        while (j3 >= 0) {
                            var p3 = ch[j3];
                            if (p3.z < cz3 || (p3.z === cz3 && (p3.y < cy3 || (p3.y === cy3 && (p3.x < cx3 || (p3.x === cx3 && p3.spriteId <= cs3)))))) break;
                            ch[j3 + 1] = p3;
                            j3--;
                            if (++shifts > 64) {
                                ch[j3 + 1] = cur3;
                                ch.sort(stockCmpFn);
                                return;
                            }
                        }
                        ch[j3 + 1] = cur3;
                    }
                } else {
                    for (var i2 = 1; i2 < n; i2++) {
                        var cur2 = ch[i2], cz2 = cur2.z, cy2 = cur2.y, cs2 = cur2.spriteId;
                        var prev2 = ch[i2 - 1];
                        if (prev2.z < cz2 || (prev2.z === cz2 && (prev2.y < cy2 || (prev2.y === cy2 && prev2.spriteId <= cs2)))) continue;
                        var j2 = i2 - 1;
                        while (j2 >= 0) {
                            var p2 = ch[j2];
                            if (p2.z < cz2 || (p2.z === cz2 && (p2.y < cy2 || (p2.y === cy2 && p2.spriteId <= cs2)))) break;
                            ch[j2 + 1] = p2;
                            j2--;
                            if (++shifts > 64) {
                                ch[j2 + 1] = cur2;
                                ch.sort(stockCmpFn);
                                return;
                            }
                        }
                        ch[j2 + 1] = cur2;
                    }
                }
            };
            console.log('[logic-fast] Tilemap._sortChildren insertion sort on' + (cmpZeroDefault ? ' (VE_Fog)' : (cmpWithX ? ' (YEP_GFD)' : '')));
        }
        var stockUpdLayerPos = "function(startX,startY){varm=this._margin;varox=Math.floor(this.origin.x);varoy=Math.floor(this.origin.y);varx2=(ox-m).mod(this._layerWidth);vary2=(oy-m).mod(this._layerHeight);varw1=this._layerWidth-x2;varh1=this._layerHeight-y2;varw2=this._width-w1;varh2=this._height-h1;for(vari=0;i<2;i++){varchildren;if(i===0){children=this._lowerLayer.children;}else{children=this._upperLayer.children;}children[0].move(0,0,w1,h1);children[0].setFrame(x2,y2,w1,h1);children[1].move(w1,0,w2,h1);children[1].setFrame(0,y2,w2,h1);children[2].move(0,h1,w1,h2);children[2].setFrame(x2,0,w1,h2);children[3].move(w1,h1,w2,h2);children[3].setFrame(0,0,w2,h2);}}";
        if (typeof WeakMap === 'function' && srcLet(Tilemap.prototype._updateLayerPositions) === stockUpdLayerPos) {
            var origUpdLayerPos = Tilemap.prototype._updateLayerPositions;
            var lpMemo = new WeakMap();
            Tilemap.prototype._updateLayerPositions = function(startX, startY) {
                var ox = Math.floor(this.origin.x), oy = Math.floor(this.origin.y);
                var s = lpMemo.get(this);
                if (s && s.ox === ox && s.oy === oy && s.m === this._margin &&
                    s.lw === this._layerWidth && s.lh === this._layerHeight &&
                    s.w === this._width && s.h === this._height &&
                    s.lo === this._lowerLayer && s.up === this._upperLayer) {
                    return;
                }
                origUpdLayerPos.call(this, startX, startY);
                lpMemo.set(this, {
                    ox: ox, oy: oy, m: this._margin, lw: this._layerWidth, lh: this._layerHeight,
                    w: this._width, h: this._height, lo: this._lowerLayer, up: this._upperLayer
                });
            };
        }
    }
    var picUpdNorm = typeof Sprite_Picture !== 'undefined' ? srcLet(Sprite_Picture.prototype.update).replace(/"/g, "'") : '';
    var picUpdPcc = picUpdNorm === "function(){_Sprite_update.apply(this,arguments);if(this.picture()&&this._touch&&!$gameSwitches.value(param.InvalidSwitchId)){this._touch.update();}}";
    var picUpdPcb = picUpdNorm === "function(){_Sprite_Picture_update.call(this);if(this.visible){varnewZ=this.picture().z;if(newZ!=this.z){this.z=newZ;$gameScreen.needsSortPictures=true;}this.updateFrame();}}";
    var picUbNorm = typeof Sprite_Picture !== 'undefined' ? srcLet(Sprite_Picture.prototype.updateBitmap).replace(/"/g, "'") : '';
    var picUbOlivia = (typeof Olivia === 'object' && Olivia && Olivia.HorrorEffects &&
        typeof Olivia.HorrorEffects.___Sprite_Picture_updateBitmap___ === 'function' &&
        srcLet(Olivia.HorrorEffects.___Sprite_Picture_updateBitmap___).replace(/"/g, "'") === stockPic.updateBitmap &&
        picUbNorm === 'function(){Olivia.HorrorEffects.___Sprite_Picture_updateBitmap___.call(this);if(this.visible&&!this._horrorFiltersSource){this._horrorFiltersSource=this.picture();}else{this._horrorFiltersSource=undefined;}}');
    var picUbText = picUbNorm === "function(){_Sprite_Picture_updateBitmap.apply(this,arguments);if(this.visible&&this._pictureName===''){varpicture=this.picture();vartext=picture?picture.mzkp_text||'':'';vartextChanged=picture&&picture.mzkp_textChanged;if(this.mzkp_text!==text||textChanged){this.mzkp_text=text;destroyTextPictureBitmap(this.bitmap);this.bitmap=createTextPictureBitmap(text);picture.mzkp_textChanged=false;}}else{this.mzkp_text='';}}";
    var picUbApng = picUbNorm === "function(){_Sprite_Picture_updateBitmap.apply(this,arguments);varpicture=this.picture();if(!picture&&this._apngSprite){this.destroyApngIfNeed();}}";
    if (typeof Sprite_Picture !== 'undefined' && !window.__hrpgNoPicSkip &&
        (picUpdNorm === stockPic.update || picUpdNorm === stockPic.updateMZ || picUpdPcc || picUpdPcb) &&
        (picUbNorm === stockPic.updateBitmap || picUbOlivia || picUbText || picUbApng)) {
        var origPicUpdateBitmap = Sprite_Picture.prototype.updateBitmap;
        var canHoldPicSwap = !window.__hrpgNoAsyncSwapHold &&
            !picUbText && !picUbApng &&
            typeof ImageManager !== 'undefined' && typeof ImageManager.loadPicture === 'function' &&
            typeof Sprite_Picture.prototype.loadBitmap === 'function' &&
            srcLet(Sprite_Picture.prototype.loadBitmap).indexOf('ImageManager.loadPicture(') !== -1;
        if (canHoldPicSwap) {
            Sprite_Picture.prototype.updateBitmap = function() {
                var picture = this.picture();
                if (picture) {
                    var pictureName = picture.name();
                    if (pictureName && this._pictureName && this._pictureName !== pictureName &&
                        this._bitmap && typeof this._bitmap.isReady === 'function' && this._bitmap.isReady()) {
                        var pending = ImageManager.loadPicture(pictureName);
                        if (pending && !pending.isReady() &&
                            !(typeof pending.isError === 'function' && pending.isError())) {
                            this._hrpgPendingPicBmp = pending;
                            this.visible = true;
                            return;
                        }
                        this._hrpgPendingPicBmp = null;
                    }
                } else {
                    this._hrpgPendingPicBmp = null;
                }
                return origPicUpdateBitmap.call(this);
            };
        }
        var picUpdate = Sprite_Picture.prototype.update, picUpdateBitmap = Sprite_Picture.prototype.updateBitmap;
        var spriteUpdate = Sprite.prototype.update;
        var picDirect = typeof Game_Screen === 'function' && typeof Game_Party === 'function' &&
            srcLet(Sprite_Picture.prototype.picture) === 'function(){return$gameScreen.picture(this._pictureId);}' &&
            srcLet(Game_Screen.prototype.picture) === 'function(pictureId){varrealPictureId=this.realPictureId(pictureId);returnthis._pictures[realPictureId];}' &&
            srcLet(Game_Screen.prototype.realPictureId) === 'function(pictureId){if($gameParty.inBattle()){returnpictureId+this.maxPictures();}else{returnpictureId;}}' &&
            srcLet(Game_Screen.prototype.maxPictures) === 'function(){return100;}' &&
            srcLet(Game_Party.prototype.inBattle) === 'function(){returnthis._inBattle;}';
        var f_spPic = picDirect ? Sprite_Picture.prototype.picture : null,
            f_gsPic = picDirect ? Game_Screen.prototype.picture : null,
            f_gsReal = picDirect ? Game_Screen.prototype.realPictureId : null,
            f_gsMax = picDirect ? Game_Screen.prototype.maxPictures : null,
            f_gpBat = picDirect ? Game_Party.prototype.inBattle : null;
        var picFastUpdate = function() {
            if (this._pictureName === '' && this._bitmap === null && this.visible === false &&
                this.children.length === 0 && !this._apngSprite && !this.mzkp_text &&
                !this._pressed && !this._hovered &&
                this.updateBitmap === picUpdateBitmap &&
                Sprite.prototype.update === spriteUpdate &&
                (!picUbOlivia || (!this._horrorFiltersSource && (!this._horrorFilters ||
                 (!this._horrorFilters.noiseFilter && !this._horrorFilters.glitchFilter && !this._horrorFilters.tvFilter))))) {
                if (picDirect && this.picture === f_spPic && $gameScreen.picture === f_gsPic &&
                    $gameScreen.realPictureId === f_gsReal && $gameScreen.maxPictures === f_gsMax &&
                    $gameParty.inBattle === f_gpBat) {
                    if (!$gameScreen._pictures[$gameParty._inBattle ? this._pictureId + 100 : this._pictureId]) return;
                } else if (!this.picture()) {
                    return;
                }
            }
            return picUpdate.call(this);
        };
        Sprite_Picture.prototype.update = picFastUpdate;
        if (picDirect && typeof Spriteset_Base === 'function' &&
            typeof Spriteset_Base.prototype.createPictures === 'function') {
            var origCreatePictures = Spriteset_Base.prototype.createPictures;
            Spriteset_Base.prototype.createPictures = function() {
                origCreatePictures.apply(this, arguments);
                var pc = this._pictureContainer;
                if (!pc || pc.constructor !== Sprite || Object.prototype.hasOwnProperty.call(pc, 'update')) return;
                var selfHidden = false;
                pc.update = function() {
                    if (Sprite.prototype.update !== spriteUpdate ||
                        Sprite_Picture.prototype.update !== picFastUpdate ||
                        $gameScreen.picture !== f_gsPic || $gameScreen.realPictureId !== f_gsReal ||
                        $gameScreen.maxPictures !== f_gsMax || $gameParty.inBattle !== f_gpBat) {
                        if (selfHidden) { this.visible = true; selfHidden = false; }
                        return Sprite.prototype.update.call(this);
                    }
                    var ch = this.children, n = ch.length;
                    var pics = $gameScreen._pictures;
                    var off = $gameParty._inBattle ? 100 : 0;
                    var active = 0;
                    for (var i = 0; i < n; i++) {
                        var sp = ch[i];
                        if (!sp) continue;
                        if (sp.constructor === Sprite_Picture && sp.update === picFastUpdate &&
                            sp.updateBitmap === picUpdateBitmap && sp.picture === f_spPic &&
                            sp._pictureName === '' && sp._bitmap === null && sp.visible === false &&
                            sp.children.length === 0 && !sp._apngSprite && !sp.mzkp_text &&
                            !sp._pressed && !sp._hovered && !pics[off + sp._pictureId] &&
                            (!picUbOlivia || (!sp._horrorFiltersSource && (!sp._horrorFilters ||
                             (!sp._horrorFilters.noiseFilter && !sp._horrorFilters.glitchFilter && !sp._horrorFilters.tvFilter))))) {
                            continue;
                        }
                        if (sp.update) sp.update();
                        if (sp.visible || sp._pictureName !== '' || sp._bitmap !== null || sp.children.length !== 0 || sp._apngSprite) active++;
                    }
                    if (active === 0 && !this._mask && (!this.filters || this.filters.length === 0)) {
                        if (this.visible) { this.visible = false; selfHidden = true; }
                    } else if (selfHidden) {
                        this.visible = true; selfHidden = false;
                    }
                };
            };
        }
        console.log('[logic-fast] empty picture skip on');
    }

    // P1b. MPP_MapLight dirty-state skip & O(n) sort (Saihate Station & MZ/MV maps with MPP_MapLight).
    // Stock _paintDarknessLayer redraws _darknessLayer (and _additiveLayer) with
    // createRadialGradient + drawCircle every frame even when neither the camera
    // nor any light moved/flickered, and sorts via O(n^2 log n) indexOf().
    if (typeof Tilemap === 'function' && typeof Game_MapLight === 'function' &&
        typeof Tilemap.prototype._paintDarknessLayer === 'function' &&
        typeof Tilemap.prototype._paintDarknessAllLight === 'function' &&
        !window.__hrpgNoMppLightSkip) {
        var origMppPaintLayer = Tilemap.prototype._paintDarknessLayer;
        var origMppPaintAll = Tilemap.prototype._paintDarknessAllLight;
        var mppLightBuf = new Float32Array(64 * 12);
        var mppRgbCache = Object.create(null);
        function parseMppRgb(s) {
            var c = mppRgbCache[s];
            if (c) return c;
            var p = String(s).split(',');
            c = [(+p[0] || 0) / 255, (+p[1] || 0) / 255, (+p[2] || 0) / 255];
            mppRgbCache[s] = c;
            return c;
        }
        function paintMppLayerFast(layer, all, sx, sy, size) {
            var bmp = layer && layer.bitmap;
            var ctx = bmp && bmp._context;
            if (!ctx || typeof ctx.__hrpgDrawRadialLights !== 'function') return false;
            var n = all.length, cnt = 0, fronts = null;
            for (var i = 0; i < n; i++) {
                var l = all[i];
                if (!l || !l.isValid()) continue;
                if (l.isFront()) {
                    if (!fronts) fronts = [];
                    fronts.push(l);
                    continue;
                }
                var dr = l.radius * size;
                if (!(dr > 0)) continue;
                var alpha = l.opacity / 255;
                if (!(alpha > 0)) continue;
                var dx = (l.scrolledX() - sx + 0.5) * size;
                var dy = (l.scrolledY() - sy + 0.4) * size;
                var rgb = parseMppRgb(l.rgb());
                if ((cnt + 1) * 12 > mppLightBuf.length) {
                    var nb = new Float32Array(mppLightBuf.length * 2);
                    nb.set(mppLightBuf);
                    mppLightBuf = nb;
                }
                var o = cnt * 12;
                mppLightBuf[o] = dx; mppLightBuf[o + 1] = dy;
                mppLightBuf[o + 2] = 0; mppLightBuf[o + 3] = dr;
                mppLightBuf[o + 4] = rgb[0]; mppLightBuf[o + 5] = rgb[1]; mppLightBuf[o + 6] = rgb[2];
                mppLightBuf[o + 7] = alpha;
                mppLightBuf[o + 8] = dx - dr; mppLightBuf[o + 9] = dy - dr;
                mppLightBuf[o + 10] = dx + dr; mppLightBuf[o + 11] = dy + dr;
                cnt++;
            }
            if (!ctx.__hrpgDrawRadialLights(0, 0, 0, mppLightBuf, cnt)) return false;
            if (fronts) {
                for (var fi = 0; fi < fronts.length; fi++) {
                    var fl = fronts[fi];
                    layer._paintFrontLight(fl.scrolledX() - sx + 0.5, fl.scrolledY() - sy + 0.4, fl.rgb(), fl.angle, fl.opacity / 255);
                }
            }
            if (bmp._setDirty) bmp._setDirty();
            else if (bmp._baseTexture && typeof bmp._baseTexture.update === 'function') bmp._baseTexture.update();
            return true;
        }
        Tilemap.prototype._paintDarknessAllLight = function(layer, sx, sy) {
            var all = $gameMap.allMapLights();
            var n = all.length;
            if (n > 1) {
                var p0 = all[0].priority();
                var needSort = false;
                for (var i = 1; i < n; i++) {
                    if (all[i].priority() !== p0) { needSort = true; break; }
                }
                if (needSort) {
                    for (var j = 0; j < n; j++) all[j]._hrpgMppIdx = j;
                    all.sort(function(a, b) {
                        return (a.priority() - b.priority()) || (a._hrpgMppIdx - b._hrpgMppIdx);
                    });
                }
            }
            for (var k = 0; k < n; k++) {
                layer.paintMapLight(all[k], sx, sy);
            }
        };
        Tilemap.prototype._paintDarknessLayer = function(startX, startY) {
            var dl = this._darknessLayer;
            var al = this._additiveLayer;
            if (!dl || !dl.bitmap || typeof $gameMap === 'undefined' || !$gameMap ||
                typeof $gameMap.allMapLights !== 'function') {
                return origMppPaintLayer.call(this, startX, startY);
            }
            var sx = startX - this.origin.x / this.tileWidth;
            var sy = startY - this.origin.y / this.tileHeight;
            var all = $gameMap.allMapLights();
            var n = all.length;
            var st = this._hrpgMppState;
            var same = !!st && st.dlBmp === dl.bitmap && st.alBmp === (al ? al.bitmap : null) &&
                st.sx === sx && st.sy === sy && st.n === n;
            var cur = same ? st.vals : (st ? st.vals : []);
            var idx = 0;
            for (var i = 0; i < n; i++) {
                var l = all[i];
                var v = l && l.isValid() ? 1 : 0;
                if (same && cur[idx] !== v) same = false;
                cur[idx++] = v;
                if (!v) continue;
                var lx = l.scrolledX(), ly = l.scrolledY(), lr = l.radius,
                    lo = l.opacity, lc = l.colorIndex, lf = l.isFront() ? 1 : 0,
                    la = lf ? l.angle : 0, lp = l.priority();
                if (same && (cur[idx] !== lx || cur[idx + 1] !== ly || cur[idx + 2] !== lr ||
                    cur[idx + 3] !== lo || cur[idx + 4] !== lc || cur[idx + 5] !== lf ||
                    cur[idx + 6] !== la || cur[idx + 7] !== lp)) {
                    same = false;
                }
                cur[idx] = lx; cur[idx + 1] = ly; cur[idx + 2] = lr;
                cur[idx + 3] = lo; cur[idx + 4] = lc; cur[idx + 5] = lf;
                cur[idx + 6] = la; cur[idx + 7] = lp;
                idx += 8;
            }
            if (same && st.len === idx) return;
            if (!st) st = this._hrpgMppState = { vals: cur };
            st.dlBmp = dl.bitmap;
            st.alBmp = al ? al.bitmap : null;
            st.sx = sx;
            st.sy = sy;
            st.n = n;
            st.len = idx;
            var size = (dl.scale && dl.scale.x > 0) ? (this.tileWidth / dl.scale.x) : 0;
            if (size > 0 && paintMppLayerFast(dl, all, sx, sy, size)) {
                if (al && al.bitmap && !paintMppLayerFast(al, all, sx, sy, size)) {
                    al.clear();
                    this._paintDarknessAllLight(al, sx, sy);
                }
                return;
            }
            origMppPaintLayer.call(this, startX, startY);
        };
        console.log('[logic-fast] MPP_MapLight dirty-skip & native radial batch on');
    }

    // P2. WindowLayer.renderCanvas & ToneSprite._renderCanvas.
    // Stock WindowLayer.renderCanvas resizes and clears _tempCanvas 3 times
    // every frame even when 0 windows are open (causing 100% of per-frame GPU
    // clearRects and forcing a second GXM render target scene). Skip _tempCanvas
    // when 0 windows are open, draw directly when open windows do not overlap,
    // and only resize _tempCanvas when Graphics.width/height changes.
    var stockWlRender = "function(renderer){if(!this.visible||!this.renderable){return;}if(!this._tempCanvas){this._tempCanvas=document.createElement('canvas');}this._tempCanvas.width=Graphics.width;this._tempCanvas.height=Graphics.height;varrealCanvasContext=renderer.context;varcontext=this._tempCanvas.getContext('2d');context.save();context.clearRect(0,0,Graphics.width,Graphics.height);context.beginPath();context.rect(this.x,this.y,this.width,this.height);context.closePath();context.clip();renderer.context=context;for(vari=0;i<this.children.length;i++){varchild=this.children[i];if(child._isWindow&&child.visible&&child.openness>0){this._canvasClearWindowRect(renderer,child);context.save();child.renderCanvas(renderer);context.restore();}}context.restore();renderer.context=realCanvasContext;renderer.context.setTransform(1,0,0,1,0,0);renderer.context.globalCompositeOperation='source-over';renderer.context.globalAlpha=1;renderer.context.drawImage(this._tempCanvas,0,0);for(varj=0;j<this.children.length;j++){if(!this.children[j]._isWindow){this.children[j].renderCanvas(renderer);}}}";
    var stockWlClear = "function(renderSession,window){varrx=this.x+window.x;varry=this.y+window.y+window.height/2*(1-window._openness/255);varrw=window.width;varrh=window.height*window._openness/255;renderSession.context.clearRect(rx,ry,rw,rh);}";
    if (typeof WindowLayer !== 'undefined' && !window.__hrpgNoFastWindowLayer &&
        srcLet(WindowLayer.prototype.renderCanvas) === stockWlRender) {
        var wlClearSrc = srcLet(WindowLayer.prototype._canvasClearWindowRect);
        var stockClearFn = (wlClearSrc === stockWlClear) ? WindowLayer.prototype._canvasClearWindowRect : null;
        var mppClearFn = (!stockClearFn && wlClearSrc.indexOf('isClearWindowRect') !== -1) ? WindowLayer.prototype._canvasClearWindowRect : null;
        var mvWlWins = [], mvWlRects = [], mvStripsA = [], mvStripsB = [];
        function mvWlVisibleStrips(idx, count, rects, maxStrips) {
            var cur = mvStripsA, nxt = mvStripsB;
            cur.length = 0;
            var bx0 = rects[idx * 4], by0 = rects[idx * 4 + 1];
            var bx1 = rects[idx * 4 + 2], by1 = rects[idx * 4 + 3];
            cur.push(bx0, by0, bx1, by1);
            for (var j = idx + 1; j < count; j++) {
                var ox0 = rects[j * 4], oy0 = rects[j * 4 + 1];
                var ox1 = rects[j * 4 + 2], oy1 = rects[j * 4 + 3];
                if (ox0 >= bx1 || ox1 <= bx0 || oy0 >= by1 || oy1 <= by0) continue;
                nxt.length = 0;
                for (var k = 0; k < cur.length; k += 4) {
                    var x0 = cur[k], y0 = cur[k + 1], x1 = cur[k + 2], y1 = cur[k + 3];
                    if (ox0 >= x1 || ox1 <= x0 || oy0 >= y1 || oy1 <= y0) {
                        nxt.push(x0, y0, x1, y1);
                        continue;
                    }
                    var cx0 = ox0 > x0 ? ox0 : x0, cx1 = ox1 < x1 ? ox1 : x1;
                    var cy0 = oy0 > y0 ? oy0 : y0, cy1 = oy1 < y1 ? oy1 : y1;
                    if (cy0 > y0) nxt.push(x0, y0, x1, cy0);
                    if (cy1 < y1) nxt.push(x0, cy1, x1, y1);
                    if (cx0 > x0) nxt.push(x0, cy0, cx0, cy1);
                    if (cx1 < x1) nxt.push(cx1, cy0, x1, cy1);
                    if (nxt.length > maxStrips * 4) return null;
                }
                var tmp = cur; cur = nxt; nxt = tmp;
                if (cur.length === 0) break;
            }
            return cur;
        }
        var fastWlRender = function(renderer) {
            if (!this.visible || !this.renderable) return;
            var children = this.children, len = children.length;
            var openCount = 0;
            for (var i = 0; i < len; i++) {
                var ch = children[i];
                if (ch._isWindow && ch.visible && ch.openness > 0) openCount++;
            }
            if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
            var realCanvasContext = renderer.context;
            if (openCount === 0) {
                realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                realCanvasContext.globalCompositeOperation = 'source-over';
                realCanvasContext.globalAlpha = 1;
                for (var j = 0; j < len; j++) {
                    if (!children[j]._isWindow) children[j].renderCanvas(renderer);
                }
                return;
            }
            var stockClear = stockClearFn !== null && this._canvasClearWindowRect === stockClearFn;
            var safeClear = stockClear || (mppClearFn !== null && this._canvasClearWindowRect === mppClearFn);
            var canDirect = safeClear;
            var canDirectOverlap = false;
            mvWlWins.length = 0;
            mvWlRects.length = 0;
            if (safeClear && openCount > 1) {
                var lx0 = this.x, ly0 = this.y, lx1 = this.x + this.width, ly1 = this.y + this.height;
                for (var a = 0; a < len; a++) {
                    var wa = children[a];
                    if (!(wa._isWindow && wa.visible && wa.openness > 0)) continue;
                    var ax0 = this.x + wa.x, aw = wa.width;
                    var ay0 = this.y + wa.y + wa.height / 2 * (1 - wa._openness / 255), ah = wa.height * wa._openness / 255;
                    mvWlWins.push(wa);
                    mvWlRects.push(ax0, ay0, ax0 + aw, ay0 + ah);
                }
                for (var a2 = 0; a2 < mvWlWins.length && canDirect; a2++) {
                    var r0x0 = mvWlRects[a2 * 4], r0y0 = mvWlRects[a2 * 4 + 1], r0x1 = mvWlRects[a2 * 4 + 2], r0y1 = mvWlRects[a2 * 4 + 3];
                    if (r0x1 <= r0x0 || r0y1 <= r0y0) continue;
                    for (var b2 = a2 + 1; b2 < mvWlWins.length; b2++) {
                        var r1x0 = mvWlRects[b2 * 4], r1y0 = mvWlRects[b2 * 4 + 1], r1x1 = mvWlRects[b2 * 4 + 2], r1y1 = mvWlRects[b2 * 4 + 3];
                        if (r1x1 <= r1x0 || r1y1 <= r1y0) continue;
                        if (r0x0 < r1x1 && r0x1 > r1x0 && r0y0 < r1y1 && r0y1 > r1y0) {
                            canDirect = false;
                            break;
                        }
                    }
                }
                if (!canDirect && stockClear && !window.__hrpgForceWlTempCanvas && this.worldAlpha >= 0.999) {
                    canDirectOverlap = true;
                    for (var oi = 0; oi < mvWlWins.length; oi++) {
                        if (mvWlVisibleStrips(oi, mvWlWins.length, mvWlRects, 8) === null) {
                            canDirectOverlap = false;
                            break;
                        }
                    }
                }
            }
            if (canDirect) {
                var needClip = this.x !== 0 || this.y !== 0 || this.width !== Graphics.width || this.height !== Graphics.height;
                if (needClip) {
                    realCanvasContext.save();
                    realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                    realCanvasContext.beginPath();
                    realCanvasContext.rect(this.x, this.y, this.width, this.height);
                    realCanvasContext.closePath();
                    realCanvasContext.clip();
                }
                realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                realCanvasContext.globalCompositeOperation = 'source-over';
                realCanvasContext.globalAlpha = 1;
                renderer.blendMode = 0;
                for (var k = 0; k < len; k++) {
                    var wk = children[k];
                    if (wk._isWindow && wk.visible && wk.openness > 0) {
                        wk.renderCanvas(renderer);
                    }
                }
                if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                if (needClip) realCanvasContext.restore();
                realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                realCanvasContext.globalCompositeOperation = 'source-over';
                realCanvasContext.globalAlpha = 1;
                renderer.blendMode = 0;
                for (var m = 0; m < len; m++) {
                    if (!children[m]._isWindow) children[m].renderCanvas(renderer);
                }
                if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                return;
            }
            if (canDirectOverlap) {
                var lx0o = this.x, ly0o = this.y, lx1o = this.x + this.width, ly1o = this.y + this.height;
                var needLayerClip = lx0o !== 0 || ly0o !== 0 || this.width !== Graphics.width || this.height !== Graphics.height;
                for (var wi = 0; wi < mvWlWins.length; wi++) {
                    var wv = mvWlWins[wi];
                    var strips = mvWlVisibleStrips(wi, mvWlWins.length, mvWlRects, 8);
                    if (!strips || strips.length === 0) continue;
                    var wx0 = mvWlRects[wi * 4], wy0 = mvWlRects[wi * 4 + 1], wx1 = mvWlRects[wi * 4 + 2], wy1 = mvWlRects[wi * 4 + 3];
                    var fullVis = !needLayerClip && strips.length === 4 &&
                        strips[0] === wx0 && strips[1] === wy0 && strips[2] === wx1 && strips[3] === wy1;
                    if (fullVis) {
                        realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                        realCanvasContext.globalCompositeOperation = 'source-over';
                        realCanvasContext.globalAlpha = 1;
                        renderer.blendMode = 0;
                        wv.renderCanvas(renderer);
                    } else {
                        for (var sk = 0; sk < strips.length; sk += 4) {
                            var sx0 = strips[sk] > lx0o ? strips[sk] : lx0o;
                            var sy0 = strips[sk + 1] > ly0o ? strips[sk + 1] : ly0o;
                            var sx1 = strips[sk + 2] < lx1o ? strips[sk + 2] : lx1o;
                            var sy1 = strips[sk + 3] < ly1o ? strips[sk + 3] : ly1o;
                            if (sx1 <= sx0 || sy1 <= sy0) continue;
                            if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                            realCanvasContext.save();
                            realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                            realCanvasContext.beginPath();
                            realCanvasContext.rect(sx0, sy0, sx1 - sx0, sy1 - sy0);
                            realCanvasContext.closePath();
                            realCanvasContext.clip();
                            realCanvasContext.globalCompositeOperation = 'source-over';
                            realCanvasContext.globalAlpha = 1;
                            renderer.blendMode = 0;
                            wv.renderCanvas(renderer);
                            if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                            realCanvasContext.restore();
                        }
                    }
                }
                if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
                realCanvasContext.globalCompositeOperation = 'source-over';
                realCanvasContext.globalAlpha = 1;
                renderer.blendMode = 0;
                for (var mo = 0; mo < len; mo++) {
                    if (!children[mo]._isWindow) children[mo].renderCanvas(renderer);
                }
                if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                return;
            }
            if (!this._tempCanvas) this._tempCanvas = document.createElement('canvas');
            if (this._tempCanvas.width !== Graphics.width) this._tempCanvas.width = Graphics.width;
            if (this._tempCanvas.height !== Graphics.height) this._tempCanvas.height = Graphics.height;
            // Compute tight union bounding box of visible windows so we only
            // clear and blit the covered strip (e.g. Coffin textbox+namebox)
            // instead of the full 1280x720 framebuffer on every frame.
            var bx0 = Graphics.width, by0 = Graphics.height, bx1 = 0, by1 = 0;
            for (var q = 0; q < len; q++) {
                var wq = children[q];
                if (wq._isWindow && wq.visible && wq.openness > 0) {
                    var wx0 = Math.floor(this.x + wq.x) - 4;
                    var wy0 = Math.floor(this.y + wq.y) - 4;
                    var wx1 = Math.ceil(this.x + wq.x + wq.width) + 4;
                    var wy1 = Math.ceil(this.y + wq.y + wq.height) + 4;
                    if (wx0 < bx0) bx0 = wx0;
                    if (wy0 < by0) by0 = wy0;
                    if (wx1 > bx1) bx1 = wx1;
                    if (wy1 > by1) by1 = wy1;
                }
            }
            if (bx0 < 0) bx0 = 0;
            if (by0 < 0) by0 = 0;
            if (bx1 > Graphics.width) bx1 = Graphics.width;
            if (by1 > Graphics.height) by1 = Graphics.height;
            var bw = bx1 - bx0, bh = by1 - by0;
            if (bw <= 0 || bh <= 0) {
                bx0 = 0; by0 = 0; bw = Graphics.width; bh = Graphics.height;
            }
            var context = this._tempCanvas.getContext('2d');
            context.save();
            context.setTransform(1, 0, 0, 1, 0, 0);
            context.globalCompositeOperation = 'source-over';
            context.globalAlpha = 1;
            renderer.blendMode = 0;
            context.clearRect(bx0, by0, bw, bh);
            context.beginPath();
            context.rect(this.x, this.y, this.width, this.height);
            context.closePath();
            context.clip();
            renderer.context = context;
            for (var n = 0; n < len; n++) {
                var child = children[n];
                if (child._isWindow && child.visible && child.openness > 0) {
                    this._canvasClearWindowRect(renderer, child);
                    context.save();
                    context.setTransform(1, 0, 0, 1, 0, 0);
                    context.globalCompositeOperation = 'source-over';
                    context.globalAlpha = 1;
                    renderer.blendMode = 0;
                    child.renderCanvas(renderer);
                    if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                    context.restore();
                }
            }
            context.restore();
            renderer.context = realCanvasContext;
            realCanvasContext.setTransform(1, 0, 0, 1, 0, 0);
            realCanvasContext.globalCompositeOperation = 'source-over';
            realCanvasContext.globalAlpha = 1;
            renderer.blendMode = 0;
            realCanvasContext.drawImage(this._tempCanvas, bx0, by0, bw, bh, bx0, by0, bw, bh);
            for (var p = 0; p < len; p++) {
                if (!children[p]._isWindow) children[p].renderCanvas(renderer);
            }
            if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
        };
        WindowLayer.prototype.renderCanvas.__hrpgBatchSafe = true;
        fastWlRender.__hrpgBatchSafe = true;
        WindowLayer.prototype.renderCanvas = fastWlRender;
        console.log('[logic-fast] WindowLayer tempCanvas skip on');
    }

    var stockToneSprite = "function(renderer){if(this.visible){varcontext=renderer.context;vart=this.worldTransform;varr=renderer.resolution;varwidth=Graphics.width;varheight=Graphics.height;context.save();context.setTransform(t.a,t.b,t.c,t.d,t.tx*r,t.ty*r);if(Graphics.canUseSaturationBlend()&&this._gray>0){context.globalCompositeOperation='saturation';context.globalAlpha=this._gray/255;context.fillStyle='#ffffff';context.fillRect(0,0,width,height);}context.globalAlpha=1;varr1=Math.max(0,this._red);varg1=Math.max(0,this._green);varb1=Math.max(0,this._blue);if(r1||g1||b1){context.globalCompositeOperation='lighter';context.fillStyle=Utils.rgbToCssColor(r1,g1,b1);context.fillRect(0,0,width,height);}if(Graphics.canUseDifferenceBlend()){varr2=Math.max(0,-this._red);varg2=Math.max(0,-this._green);varb2=Math.max(0,-this._blue);if(r2||g2||b2){context.globalCompositeOperation='difference';context.fillStyle='#ffffff';context.fillRect(0,0,width,height);context.globalCompositeOperation='lighter';context.fillStyle=Utils.rgbToCssColor(r2,g2,b2);context.fillRect(0,0,width,height);context.globalCompositeOperation='difference';context.fillStyle='#ffffff';context.fillRect(0,0,width,height);}}context.restore();}}";
    if (typeof ToneSprite !== 'undefined' && !window.__hrpgNoFastToneSprite &&
        srcLet(ToneSprite.prototype._renderCanvas) === stockToneSprite) {
        var origToneRC = ToneSprite.prototype._renderCanvas;
        var fastToneRC = function(renderer) {
            if (!this.visible) return;
            if (!(this._gray > 0) && !this._red && !this._green && !this._blue) return;
            if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
            var context = renderer.context;
            var t = this.worldTransform;
            var r = renderer.resolution;
            var width = Graphics.width;
            var height = Graphics.height;
            if (Graphics.canUseSaturationBlend() && this._gray > 0 &&
                typeof context.__hrpgTintBlit === 'function' && context.canvas &&
                t.a === 1 && t.b === 0 && t.c === 0 && t.d === 1 && t.tx === 0 && t.ty === 0 && r === 1) {
                context.__hrpgTintBlit(
                    context.canvas, 0, 0, width | 0, height | 0,
                    0, 0, 0, 0,
                    this._red | 0, this._green | 0, this._blue | 0, this._gray | 0
                );
                return;
            }
            context.save();
            context.setTransform(t.a, t.b, t.c, t.d, t.tx * r, t.ty * r);
            if (Graphics.canUseSaturationBlend() && this._gray > 0) {
                context.globalCompositeOperation = 'saturation';
                context.globalAlpha = this._gray / 255;
                context.fillStyle = '#ffffff';
                context.fillRect(0, 0, width, height);
            }
            context.globalAlpha = 1;
            var r1 = Math.max(0, this._red);
            var g1 = Math.max(0, this._green);
            var b1 = Math.max(0, this._blue);
            if (r1 || g1 || b1) {
                context.globalCompositeOperation = 'lighter';
                context.fillStyle = Utils.rgbToCssColor(r1, g1, b1);
                context.fillRect(0, 0, width, height);
            }
            if (Graphics.canUseDifferenceBlend()) {
                var r2 = Math.max(0, -this._red);
                var g2 = Math.max(0, -this._green);
                var b2 = Math.max(0, -this._blue);
                if (r2 || g2 || b2) {
                    context.globalCompositeOperation = '__hrpg-subtract';
                    context.fillStyle = Utils.rgbToCssColor(r2, g2, b2);
                    context.fillRect(0, 0, width, height);
                }
            }
            context.restore();
        };
        fastToneRC.__hrpgBatchSafe = true;
        ToneSprite.prototype._renderCanvas = fastToneRC;
        if (ToneSprite.prototype.renderCanvas === origToneRC) {
            ToneSprite.prototype.renderCanvas = fastToneRC;
        }
        console.log('[logic-fast] ToneSprite single-pass subtract & zero-skip on');
    }

    // Fast GPU-friendly Bitmap.prototype.blur(): stock MV allocates two
    // (w+2)x(h+2) canvases and runs 28 full-screen passes on every pause menu
    // open. Reuse one GPU scratch canvas and run a 2-pass 5-tap separable box
    // blur using running-average source-over (10 GPU draws, zero ghosting,
    // zero dark edges, 0 new FBO allocations after first use).
    if (typeof Bitmap !== 'undefined' && typeof Bitmap.prototype.blur === 'function' &&
        !window.__hrpgNoFastBlur) {
        var origBlur = Bitmap.prototype.blur;
        if (srcLet(origBlur).indexOf("globalCompositeOperation='lighter'") >= 0) {
            var blurScratch = null;
            Bitmap.prototype.blur = function() {
                var w = this.width, h = this.height;
                if (w <= 0 || h <= 0) return;
                if (w * h < 262144) return origBlur.call(this);
                if (!blurScratch) blurScratch = document.createElement('canvas');
                if (blurScratch.width !== w) blurScratch.width = w;
                if (blurScratch.height !== h) blurScratch.height = h;
                // Exact separable 2-pass 3x3 tent kernel [1, 2, 3, 2, 1] / 9,
                // matching stock MV's two 3x3 box-blur passes in 10 GPU draws.
                // Drawing offset 0 first keeps border pixels opaque with zero dark edge.
                var sctx = blurScratch.getContext('2d');
                sctx.save();
                sctx.setTransform(1, 0, 0, 1, 0, 0);
                sctx.globalCompositeOperation = 'copy';
                sctx.globalAlpha = 1;
                sctx.drawImage(this._canvas, 0, 0, w, h, 0, 0, w, h);
                sctx.globalCompositeOperation = 'source-over';
                sctx.globalAlpha = 2 / 5;
                sctx.drawImage(this._canvas, 0, 0, w, h, -1, 0, w, h);
                sctx.globalAlpha = 2 / 7;
                sctx.drawImage(this._canvas, 0, 0, w, h,  1, 0, w, h);
                sctx.globalAlpha = 1 / 8;
                sctx.drawImage(this._canvas, 0, 0, w, h, -2, 0, w, h);
                sctx.globalAlpha = 1 / 9;
                sctx.drawImage(this._canvas, 0, 0, w, h,  2, 0, w, h);
                sctx.restore();
                var ctx = this._context;
                ctx.save();
                ctx.setTransform(1, 0, 0, 1, 0, 0);
                ctx.globalCompositeOperation = 'copy';
                ctx.globalAlpha = 1;
                ctx.drawImage(blurScratch, 0, 0, w, h, 0, 0, w, h);
                ctx.globalCompositeOperation = 'source-over';
                ctx.globalAlpha = 2 / 5;
                ctx.drawImage(blurScratch, 0, 0, w, h, 0, -1, w, h);
                ctx.globalAlpha = 2 / 7;
                ctx.drawImage(blurScratch, 0, 0, w, h, 0,  1, w, h);
                ctx.globalAlpha = 1 / 8;
                ctx.drawImage(blurScratch, 0, 0, w, h, 0, -2, w, h);
                ctx.globalAlpha = 1 / 9;
                ctx.drawImage(blurScratch, 0, 0, w, h, 0,  2, w, h);
                ctx.restore();
                this._setDirty();
            };
            console.log('[logic-fast] fast separable 5x5 Bitmap.blur on');
        }
    }

    // Q. Events standing still. Each update every map event runs the stock
    // character update: about 15 small calls (stop counter, self movement,
    // screen-distance check, animation counter). For an event that is not
    // moving, jumping, locked or on a forced route, has the fixed move type,
    // no step animation and its page's standing pattern, all of that only adds 1 to
    // its stop counter. Installed as Game_Character.prototype.update (stock
    // MV has none there; Game_Event.update calls it), so plugins that wrap
    // Game_Event.update keep working. Every function involved must be MV's
    // own (source at install, identity per call); otherwise stock runs.
    var stockEv = {
        "Game_CharacterBase.prototype.update": "function(){if(this.isStopping()){this.updateStop();}if(this.isJumping()){this.updateJump();}elseif(this.isMoving()){this.updateMove();}this.updateAnimation();}",
        "Game_Event.prototype.updateStop": "function(){if(this._locked){this.resetStopCount();}Game_Character.prototype.updateStop.call(this);if(!this.isMoveRouteForcing()){this.updateSelfMovement();}}",
        "Game_Character.prototype.updateStop": "function(){Game_CharacterBase.prototype.updateStop.call(this);if(this._moveRouteForcing){this.updateRoutineMove();}}",
        "Game_CharacterBase.prototype.updateStop": "function(){this._stopCount++;}",
        "Game_Event.prototype.updateSelfMovement": "function(){if(!this._locked&&this.isNearTheScreen()&&this.checkStop(this.stopCountThreshold())){switch(this._moveType){case1:this.moveTypeRandom();break;case2:this.moveTypeTowardPlayer();break;case3:this.moveTypeCustom();break;}}}",
        "Game_CharacterBase.prototype.updateAnimation": "function(){this.updateAnimationCount();if(this._animationCount>=this.animationWait()){this.updatePattern();this._animationCount=0;}}",
        "Game_CharacterBase.prototype.updateAnimationCount": "function(){if(this.isMoving()&&this.hasWalkAnime()){this._animationCount+=1.5;}elseif(this.hasStepAnime()||!this.isOriginalPattern()){this._animationCount++;}}",
        "Game_CharacterBase.prototype.isStopping": "function(){return!this.isMoving()&&!this.isJumping();}",
        "Game_CharacterBase.prototype.isMoving": "function(){returnthis._realX!==this._x||this._realY!==this._y;}",
        "Game_CharacterBase.prototype.isJumping": "function(){returnthis._jumpCount>0;}",
        "Game_Character.prototype.isMoveRouteForcing": "function(){returnthis._moveRouteForcing;}",
        "Game_CharacterBase.prototype.hasStepAnime": "function(){returnthis._stepAnime;}",
        "Game_Event.prototype.isOriginalPattern": "function(){returnthis.pattern()===this._originalPattern;}",
        "Game_CharacterBase.prototype.pattern": "function(){returnthis._pattern<3?this._pattern:1;}",
        "Game_CharacterBase.prototype.isNearTheScreen": "function(){vargw=Graphics.width;vargh=Graphics.height;vartw=$gameMap.tileWidth();varth=$gameMap.tileHeight();varpx=this.scrolledX()*tw+tw/2-gw/2;varpy=this.scrolledY()*th+th/2-gh/2;returnpx>=-gw&&px<=gw&&py>=-gh&&py<=gh;}",
        "Game_CharacterBase.prototype.checkStop": "function(threshold){returnthis._stopCount>threshold;}",
        "Game_Event.prototype.stopCountThreshold": "function(){return30*(5-this.moveFrequency());}"
    };
    var evOk = typeof Game_Character !== 'undefined' && typeof Game_Event !== 'undefined' &&
        !Object.prototype.hasOwnProperty.call(Game_Character.prototype, 'update') && !window.__hrpgNoIdleEvents;
    var evFns = {};
    var evClasses = evOk ? {Game_CharacterBase: Game_CharacterBase, Game_Character: Game_Character, Game_Event: Game_Event} : {};
    // YEP_StopMapMovement wraps updateSelfMovement; its preventSelfMovement
    // returns true at once for the fixed move type, so for these events the
    // wrapped call does nothing either.
    var yepUsm = 'function(){if(this.preventSelfMovement())return;Yanfly.Stop.Game_Event_updateSelfMovement.call(this);}';
    var yepPrevent = 'function(){if(this._moveType===0)returntrue;if($gameTemp.isStopMapEventMovement())returntrue;if(Yanfly.Param.StopMsg&&$gameMessage.isBusy())returntrue;if(Yanfly.Param.StopEvent&&$gameMap.isEventRunQuick())returntrue;returnfalse;}';
    var loUsm = 'function(){if(!this._locked&&this.isNearTheScreen()&&!gSw(300)&&this.checkStop(this.stopCountThreshold())){switch(this._moveType){case1:this.moveTypeRandom();break;case2:this.moveTypeTowardPlayer();break;case3:this.moveTypeCustom();break;}}}';
    var f_prevent = null;
    if (evOk) Object.keys(stockEv).forEach(function(spec) {
        var parts = spec.split('.'), f = evClasses[parts[0]] && evClasses[parts[0]].prototype[parts[2]];
        var ok = srcLet(f) === stockEv[spec];
        if (!ok && spec === 'Game_Event.prototype.updateSelfMovement') {
            if (srcLet(f) === yepUsm && srcLet(Game_Event.prototype.preventSelfMovement) === yepPrevent) {
                ok = true; f_prevent = Game_Event.prototype.preventSelfMovement;
            } else if (srcLet(f) === loUsm) {
                ok = true;
            }
        }
        if (!ok) evOk = false;
        evFns[parts[0] + '.' + parts[2]] = f;
    });
    if (evOk) {
        var CB = Game_CharacterBase.prototype, GC = Game_Character.prototype, GE = Game_Event.prototype;
        var cbUpdate = CB.update;
        var f_updateStop = GE.updateStop, f_gcUpdateStop = GC.updateStop, f_cbUpdateStop = CB.updateStop,
            f_usm = GE.updateSelfMovement, f_anim = CB.updateAnimation, f_animCount = CB.updateAnimationCount,
            f_isStopping = CB.isStopping, f_isMoving = CB.isMoving, f_isJumping = CB.isJumping,
            f_forcing = GC.isMoveRouteForcing, f_step = CB.hasStepAnime, f_orig = GE.isOriginalPattern,
            f_pattern = CB.pattern, f_near = CB.isNearTheScreen, f_checkStop = CB.checkStop,
            f_threshold = GE.stopCountThreshold;
        var idleHits = 0, idleMiss = 0;
        var FLi = window.__hrpgFlags || (window.__hrpgFlags = {});
        function protoIdleValid() {
            return sameFn(CB.update, cbUpdate) && !FLi.noIdle &&
                sameFn(GE.updateSelfMovement, f_usm) && sameFn(GE.updateStop, f_updateStop) &&
                sameFn(CB.isStopping, f_isStopping) && sameFn(CB.isMoving, f_isMoving) &&
                sameFn(CB.isJumping, f_isJumping) && sameFn(CB.updateAnimation, f_anim) &&
                sameFn(CB.updateAnimationCount, f_animCount) && sameFn(GC.isMoveRouteForcing, f_forcing) &&
                sameFn(CB.hasStepAnime, f_step) && sameFn(GE.isOriginalPattern, f_orig) &&
                sameFn(CB.pattern, f_pattern) && sameFn(CB.isNearTheScreen, f_near) &&
                sameFn(CB.checkStop, f_checkStop) && sameFn(GE.stopCountThreshold, f_threshold) &&
                sameFn(GC.updateStop, f_gcUpdateStop) && sameFn(CB.updateStop, f_cbUpdateStop) &&
                (f_prevent === null || sameFn(GE.preventSelfMovement, f_prevent));
        }
        GC.update = function() {
            var base = Game_CharacterBase.prototype.update;
            if (base === cbUpdate && !FLi.noIdle && this.updateSelfMovement === f_usm && this.updateStop === f_updateStop &&
                    this._realX === this._x && this._realY === this._y && !(this._jumpCount > 0) &&
                    !this._locked && !this._moveRouteForcing && this._moveType === 0 && !this._stepAnime &&
                    this._pattern < 3 && this._pattern === this._originalPattern && this.isStopping === f_isStopping && this.isMoving === f_isMoving &&
                    this.isJumping === f_isJumping && this.updateAnimation === f_anim &&
                    this.updateAnimationCount === f_animCount && this.isMoveRouteForcing === f_forcing &&
                    this.hasStepAnime === f_step && this.isOriginalPattern === f_orig && this.pattern === f_pattern &&
                    this.isNearTheScreen === f_near && this.checkStop === f_checkStop &&
                    this.stopCountThreshold === f_threshold && GC.updateStop === f_gcUpdateStop &&
                    (f_prevent === null || this.preventSelfMovement === f_prevent) &&
                    CB.updateStop === f_cbUpdateStop &&
                    this._animationCount < this.animationWait()) {
                this._stopCount++;
                idleHits++;
                return;
            }
            idleMiss++;
            return base.call(this);
        };
        var gcUpdate = GC.update;
        // Also inline idle event checks directly into Game_Map.prototype.updateEvents
        // when updateEvents and Game_Event.prototype.update are stock (or Yanfly Core/ECP, SRD_CameraCore, MZ PluginCommonBase).
        var gmUpdSrc = srcLet(Game_Map.prototype.updateEvents);
        var gmUpdStock = gmUpdSrc === 'function(){this.events().forEach(function(event){event.update();});this._commonEvents.forEach(function(event){event.update();});}' ||
                         gmUpdSrc === 'function(){for(vareventofthis.events()){event.update();}for(varcommonEventofthis._commonEvents){commonEvent.update();}}' ||
                         gmUpdSrc === 'function(){vargroup=this.events();varlength=group.length;for(vari=0;i<length;++i){varev=group[i];if(ev)ev.update();}vargroup=this._commonEvents;varlength=group.length;for(vari=0;i<length;++i){varev=group[i];if(ev)ev.update();}}';
        var gmUpdPcb = gmUpdSrc === 'function(){_Game_Map_updateEvents.apply(this,arguments);this._dynamicEvents.forEach(interpreter=>interpreter.update());}';
        var geUpdSrc = srcLet(GE.update);
        var geStock = geUpdSrc === 'function(){Game_Character.prototype.update.call(this);this.checkEventTriggerAuto();this.updateParallel();}';
        var geSrdCam = geUpdSrc === 'function(){varlastScrolledX=this.scrolledX();varlastScrolledY=this.scrolledY();_Game_Event_update.apply(this,arguments);this.updateScroll(lastScrolledX,lastScrolledY);}' &&
            srcLet(GE.updateScroll) === 'function(lastScrolledX,lastScrolledY){if($gameScreen.focusEvent===this._eventId){Game_Character.prototype.updateScroll.apply(this,arguments);}}';
        var geYepEcp = geUpdSrc === 'function(){Yanfly.ECP.Game_Event_update.call(this);this.updateAlert();this.updateReturnPhase();}' &&
            typeof Yanfly !== 'undefined' && Yanfly.ECP &&
            srcLet(Yanfly.ECP.Game_Event_update) === 'function(){Game_Character.prototype.update.call(this);this.checkEventTriggerAuto();this.updateParallel();}' &&
            srcLet(GE.updateAlert) === 'function(){if(this._erased)return;this._alertLock--;if(this.alertConditions())this.activateAlert();if(this._alertPlayer)this._alertTimer--;}' &&
            srcLet(GE.alertConditions) === 'function(){return(this._chasePlayer||this._fleePlayer)&&!this._alertPlayer;}' &&
            srcLet(GE.updateReturnPhase) === 'function(){if(this._returnPhase)this._returnFrames--;}';
        var trigStock = srcLet(GE.checkEventTriggerAuto) === 'function(){if(this._trigger===3){this.start();}}';
        var parStock = srcLet(GE.updateParallel) === 'function(){if(this._interpreter){if(!this._interpreter.isRunning()){this._interpreter.setup(this.list(),this._eventId);}this._interpreter.update();}}';
        var GCE = typeof Game_CommonEvent === 'function' ? Game_CommonEvent.prototype : null;
        var ceUpdStock = GCE &&
            srcLet(GCE.update) === 'function(){if(this._interpreter){if(!this._interpreter.isRunning()){this._interpreter.setup(this.list());}this._interpreter.update();}}' &&
            srcLet(GCE.list) === 'function(){returnthis.event().list;}' &&
            srcLet(GCE.event) === 'function(){return$dataCommonEvents[this._commonEventId];}' &&
            srcLet(GI.isRunning) === 'function(){return!!this._list;}';
        var f_ceUpdate = ceUpdStock ? GCE.update : null, f_ceList = ceUpdStock ? GCE.list : null,
            f_ceEvent = ceUpdStock ? GCE.event : null, f_giRunning = ceUpdStock ? GI.isRunning : null;
        if (eventsIsStock && (gmUpdStock || gmUpdPcb) && (geStock || geYepEcp || geSrdCam) && trigStock && parStock) {
            var f_geUpdate = GE.update, f_trig = GE.checkEventTriggerAuto, f_par = GE.updateParallel;
            var f_alert = geYepEcp ? GE.updateAlert : null, f_alertCond = geYepEcp ? GE.alertConditions : null, f_ret = geYepEcp ? GE.updateReturnPhase : null;
            var f_updScroll = geSrdCam ? GE.updateScroll : null;
            var animInlineStock =
                srcLet(CB.animationWait) === 'function(){return(9-this.realMoveSpeed())*3;}' &&
                srcLet(CB.realMoveSpeed) === 'function(){returnthis._moveSpeed+(this.isDashing()?1:0);}' &&
                srcLet(CB.isDashing) === 'function(){returnfalse;}' &&
                srcLet(CB.updatePattern) === 'function(){if(!this.hasStepAnime()&&this._stopCount>0){this.resetPattern();}else{this._pattern=(this._pattern+1)%this.maxPattern();}}' &&
                srcLet(CB.maxPattern) === 'function(){return4;}';
            // A stepping event always advances its frame and never runs
            // resetPattern. Only the non-stepping path needs that guard.
            var resetInlineStock =
                srcLet(CB.resetPattern) === 'function(){this.setPattern(this._originalPattern);}' &&
                srcLet(CB.setPattern) === 'function(pattern){this._pattern=pattern;}';
            var f_animWait = CB.animationWait, f_realSpd = CB.realMoveSpeed, f_isDash = CB.isDashing,
                f_updPat = CB.updatePattern, f_maxPat = CB.maxPattern;
            function canCycleStandingEvent(ev) {
                return ev.animationWait === f_animWait && ev.realMoveSpeed === f_realSpd &&
                    ev.isDashing === f_isDash && ev.updatePattern === f_updPat &&
                    ev.maxPattern === f_maxPat && ev.hasStepAnime === f_step &&
                    ev.updateAnimation === f_anim && ev.updateAnimationCount === f_animCount &&
                    ev.updateStop === f_updateStop && ev.updateSelfMovement === f_usm &&
                    ev.isStopping === f_isStopping && ev.isMoving === f_isMoving &&
                    ev.isJumping === f_isJumping && ev.isMoveRouteForcing === f_forcing &&
                    ev.checkEventTriggerAuto === f_trig && ev.updateParallel === f_par &&
                    f_prevent && ev.preventSelfMovement === f_prevent &&
                    (!geYepEcp || (ev.updateAlert === f_alert && ev.alertConditions === f_alertCond &&
                        ev.updateReturnPhase === f_ret));
            }
            // Active-event partition: completely inert fixed events (stopCount>=2,
            // no movement/route/stepAnime/interpreter/auto-trigger/chase/flee/alert)
            // are removed from the per-tick scan list and woken on any mutating method.
            // Stored in a WeakMap/WeakSet so Game_Map and Game_Event gain zero own properties.
            var activeMap = typeof WeakMap === 'function' && typeof WeakSet === 'function' ? new WeakMap() : null;
            function wakeEvent(ev) {
                if (!activeMap || !ev || typeof $gameMap === 'undefined' || !$gameMap) return;
                var st = activeMap.get($gameMap);
                if (st && st.inert.has(ev)) {
                    st.inert.delete(ev);
                    st.active.push(ev);
                }
            }
            if (activeMap) {
                var hookWake = function(proto, names) {
                    if (!proto) return;
                    for (var hi = 0; hi < names.length; hi++) {
                        var hk = names[hi], horig = proto[hk];
                        if (typeof horig !== 'function') continue;
                        (function(fn, key) {
                            proto[key] = function() {
                                if (this && this.constructor === Game_Event) wakeEvent(this);
                                return fn.apply(this, arguments);
                            };
                        })(horig, hk);
                    }
                };
                // Do not wrap 'refresh': stock Game_Event.refresh() only mutates
                // an event by calling setupPage() (already hooked here), and
                // wrapping refresh() both broke applyIncrementalMapRefresh's
                // stock check and woke every inert event on every map refresh.
                hookWake(GE, ['setupPage', 'start', 'erase', 'lock', 'unlock',
                    'setAlertLock', 'chasePlayer', 'fleePlayer', 'activateAlert', 'returnToOrigin']);
                hookWake(GC, ['forceMoveRoute', 'setMoveRoute']);
                hookWake(CB, ['setPosition', 'locate', 'jump', 'moveStraight', 'moveDiagonally',
                    'setStepAnime', 'setMoveType', 'setMoveSpeed', 'setPattern', 'setDirection', 'setPriorityType']);
                // Refresh our saved references if any hooked method was one of them.
                f_geUpdate = GE.update;
            }
            var origGmUpdateEvents = Game_Map.prototype.updateEvents;
            Game_Map.prototype.updateEvents = function() {
                if (FLi.noIdle || !protoIdleValid() || !sameFn(GC.update, gcUpdate) || !sameFn(GE.update, f_geUpdate) ||
                    !sameFn(GE.checkEventTriggerAuto, f_trig) || !sameFn(GE.updateParallel, f_par) ||
                    (geYepEcp && (!sameFn(GE.updateAlert, f_alert) || !sameFn(GE.alertConditions, f_alertCond) || !sameFn(GE.updateReturnPhase, f_ret))) ||
                    (geSrdCam && !sameFn(GE.updateScroll, f_updScroll))) {
                    return origGmUpdateEvents.call(this);
                }
                var evs = this._events;
                var focusId = geSrdCam && typeof $gameScreen !== 'undefined' && $gameScreen ? $gameScreen.focusEvent : -1;
                var checkEvMemo = sync.checkEvMemo;
                var canStepInline = animInlineStock && sameFn(CB.animationWait, f_animWait) &&
                    sameFn(CB.realMoveSpeed, f_realSpd) && sameFn(CB.isDashing, f_isDash) &&
                    sameFn(CB.updatePattern, f_updPat) && sameFn(CB.maxPattern, f_maxPat);
                var st = null, list = evs, useActive = activeMap && !FLi.noActiveEvents && !geSrdCam;
                if (useActive) {
                    st = activeMap.get(this);
                    if (!st || st.evs !== evs || st.len !== evs.length) {
                        var act = [];
                        for (var ai = 0, al = evs.length; ai < al; ai++) {
                            if (evs[ai]) act.push(evs[ai]);
                        }
                        st = { evs: evs, len: evs.length, active: act, inert: new WeakSet() };
                        activeMap.set(this, st);
                    }
                    list = st.active;
                }
                for (var i = 0; i < list.length; i++) {
                    var ev = list[i];
                    if (!ev) continue;
                    if (ev.constructor === Game_Event && sameFn(ev.update, f_geUpdate) && ev._trigger !== 3 &&
                        ev._moveType === 0 && ev._realX === ev._x && ev._realY === ev._y &&
                        !(ev._jumpCount > 0) && !ev._locked && !ev._moveRouteForcing &&
                        (!geSrdCam || ev._eventId !== focusId) &&
                        (!geYepEcp || (!ev._chasePlayer && !ev._fleePlayer && !ev._alertPlayer && !ev._returnPhase))) {
                        var evInterp = ev._interpreter;
                        var interpOk = !evInterp || (checkEvMemo && !evInterp._list && !evInterp._childInterpreter &&
                            !(evInterp._waitCount > 0) && !evInterp._waitMode && checkEvMemo(evInterp, ev.list()));
                        if (interpOk) {
                            if (!ev._stepAnime && ev._pattern < 3 && ev._pattern === ev._originalPattern && ev._animationCount === 0) {
                                ev._stopCount++;
                                if (geYepEcp && !ev._erased) ev._alertLock--;
                                idleHits++;
                                if (useActive && !evInterp && ev._stopCount >= 2 && (!geYepEcp || ev._alertLock <= 0)) {
                                    st.inert.add(ev);
                                    var lastEv = list.pop();
                                    if (i < list.length) { list[i] = lastEv; i--; }
                                }
                                continue;
                            }
                            if (canStepInline && (resetInlineStock || (ev._stepAnime && !evInterp &&
                                !geSrdCam && canCycleStandingEvent(ev)))) {
                                ev._stopCount++;
                                if (ev._stepAnime || (ev._pattern < 3 ? ev._pattern : 1) !== ev._originalPattern) {
                                    ev._animationCount++;
                                }
                                if (ev._animationCount >= (9 - ev._moveSpeed) * 3) {
                                    if (!ev._stepAnime && ev._stopCount > 0) ev._pattern = ev._originalPattern;
                                    else ev._pattern = (ev._pattern + 1) % 4;
                                    ev._animationCount = 0;
                                }
                                if (geYepEcp && !ev._erased) ev._alertLock--;
                                idleHits++;
                                continue;
                            }
                        }
                    }
                    ev.update();
                }
                var ces = this._commonEvents, cn = ces.length;
                var ceInline = ceUpdStock && sameFn(GCE.update, f_ceUpdate) && sameFn(GCE.list, f_ceList) &&
                    sameFn(GCE.event, f_ceEvent) && sameFn(GI.isRunning, f_giRunning);
                if (ceInline) {
                    var dce = $dataCommonEvents;
                    var checkCeMemo = sync.checkCeMemo;
                    for (var j = 0; j < cn; j++) {
                        var ce = ces[j];
                        if (!ce) continue;
                        var interp = ce._interpreter;
                        if (interp) {
                            if (!interp._list) {
                                var clist = dce[ce._commonEventId].list;
                                if (checkCeMemo && !interp._childInterpreter && !(interp._waitCount > 0) && !interp._waitMode &&
                                    checkCeMemo(clist)) {
                                    continue;
                                }
                                interp.setup(clist);
                            }
                            interp.update();
                        }
                    }
                } else {
                    for (var j2 = 0; j2 < cn; j2++) {
                        var ce2 = ces[j2];
                        if (ce2) ce2.update();
                    }
                }
                if (gmUpdPcb && this._dynamicEvents) {
                    var dyn = this._dynamicEvents;
                    for (var d = 0; d < dyn.length; d++) dyn[d].update();
                }
            };
        }
        window.__hrpgIdleEventStats = function() { return {idle: idleHits, full: idleMiss}; };
        console.log('[logic-fast] idle event update on (inlined=' + (eventsIsStock && (gmUpdStock || gmUpdPcb) && (geStock || geYepEcp || geSrdCam)) + ')');
    }

    // Stale caches in saves. Runtime builds from November 2026 kept event
    // memos and the spatial grid as own properties of $gameMap, its events
    // and interpreters, so MV wrote them into save files (a Fear & Hunger 2
    // save: 470 KB of the 1.8 MB), and builds up to 0.7.5 kept VE_BasicModule
    // page notes with a copy of the page's command list on each event (another
    // 40 KB per noted event). Nothing reads these names any more, but a
    // loaded save keeps them and writes them back at every save and crash
    // rescue snapshot. Set them to undefined after a load: the object keeps
    // its shape (no delete, see issue 50) and JSON leaves undefined out.
    if (typeof DataManager !== 'undefined' && typeof DataManager.extractSaveContents === 'function' &&
        !DataManager.__hrpgStaleScrub) {
        DataManager.__hrpgStaleScrub = true;
        var STALE_KEYS = ['_hrpgMemo', '_hrpgSegMemo', '_hrpgGrid', '_hrpgGMap', '_hrpgGGen', '_hrpgGKey',
            '_hrpgGridOob', '_hrpgGW', '_hrpgGH', '_hrpgGEvs', '_hrpgGLen', '_hrpgGTick', '_hrpgGridGen',
            '__hrpgPnList', '__hrpgPnVal'];
        var scrubStale = function(o) {
            if (!o || typeof o !== 'object') return 0;
            var n = 0;
            for (var k = 0; k < STALE_KEYS.length; k++) {
                if (o[STALE_KEYS[k]] !== undefined && Object.prototype.hasOwnProperty.call(o, STALE_KEYS[k])) {
                    o[STALE_KEYS[k]] = undefined;
                    n++;
                }
            }
            return n;
        };
        var scrubInterp = function(it) {
            var n = 0;
            for (var d = 0; it && d < 64; d++) { n += scrubStale(it); it = it._childInterpreter; }
            return n;
        };
        var origExtract = DataManager.extractSaveContents;
        DataManager.extractSaveContents = function(contents) {
            var r = origExtract.apply(this, arguments);
            try {
                var gm = typeof $gameMap !== 'undefined' ? $gameMap : null, n = 0;
                if (gm) {
                    n += scrubStale(gm) + scrubInterp(gm._interpreter);
                    var evs = gm._events, ces = gm._commonEvents, i;
                    if (evs) for (i = 0; i < evs.length; i++) if (evs[i]) n += scrubStale(evs[i]) + scrubInterp(evs[i]._interpreter);
                    if (ces) for (i = 0; i < ces.length; i++) if (ces[i]) n += scrubStale(ces[i]) + scrubInterp(ces[i]._interpreter);
                }
                if (typeof $gamePlayer !== 'undefined') n += scrubStale($gamePlayer);
                if (n) console.log('[logic-fast] dropped ' + n + ' stale cache fields from the loaded save');
            } catch (e) {}
            return r;
        };
    }

    // Native single-pass C++ JsonEx.stringify + non-deleting fast JsonEx.parse
    // (both MV @c/@r/@a and MZ @ formats). Eliminates MV's 4-pass live-object
    // mutation + delete (which de-optimizes $game* objects into V8 dictionary
    // mode) and Object.setPrototypeOf de-opts on load.
    if (typeof JsonEx !== 'undefined' && typeof JsonEx.stringify === 'function' &&
        !window.__hrpgNoNativeJsonEx && !JsonEx.__hrpgFastInstalled) {
        var jeStrSrc = srcLet(JsonEx.stringify);
        var jeEncSrc = srcLet(JsonEx._encode);
        var jeParseSrc = srcLet(JsonEx.parse);
        var jeDecSrc = srcLet(JsonEx._decode);
        var isMvJe = jeStrSrc === 'function(object){varcircular=[];JsonEx._id=1;varjson=JSON.stringify(this._encode(object,circular,0));this._cleanMetadata(object);this._restoreCircularReference(circular);returnjson;}' &&
            jeEncSrc.indexOf("value['@c']=JsonEx._generateId()") !== -1;
        var isMzJe = jeStrSrc === 'function(object){returnJSON.stringify(this._encode(object,0));}' &&
            (jeEncSrc.indexOf('value["@"]=constructorName') !== -1 || jeEncSrc.indexOf("value['@']=constructorName") !== -1);
        if (!isMvJe && !isMzJe) {
            console.log('[logic-fast] JsonEx not stock, native stringify off (' + jeStrSrc.length + '/' + jeEncSrc.length + ')');
        }
        if (isMvJe || isMzJe) {
            JsonEx.__hrpgFastInstalled = true;
            if (typeof window.__hrpgJsonExStringify === 'function') {
                var origJsonExStringify = JsonEx.stringify;
                JsonEx.stringify = function(object) {
                    if (!window.__hrpgNoNativeJsonEx && object && typeof object === 'object') {
                        var res = window.__hrpgJsonExStringify(object, isMvJe, this.maxDepth || 100);
                        if (typeof res === 'string') return res;
                    }
                    return origJsonExStringify.call(this, object);
                };
                console.log('[logic-fast] native C++ JsonEx.stringify on (' + (isMvJe ? 'MV' : 'MZ') + ')');
            }
            var isMvParse = isMvJe &&
                jeParseSrc === 'function(json){varcircular=[];varregistry={};varcontents=this._decode(JSON.parse(json),circular,registry);this._cleanMetadata(contents);this._linkCircularReference(contents,circular,registry);returncontents;}' &&
                jeDecSrc.indexOf("value[key]['@a']") !== -1 && jeDecSrc.indexOf("value[key]['@r']") !== -1;
            var isMzParse = isMzJe &&
                jeParseSrc === 'function(json){returnthis._decode(JSON.parse(json));}' &&
                (jeDecSrc.indexOf('value["@"]') !== -1 || jeDecSrc.indexOf("value['@']") !== -1);
            // Revived save objects must stay fast V8 objects. Copying the
            // saved properties with a computed key (dst[k] = ...) turns an
            // object into a dictionary (hash table) object after about a
            // dozen properties. A Game_Event has ~80, so after a load every
            // event, the player and the map were dictionary objects and map
            // logic ran ~1.8x slower per event (issue 50: Noelle Does Her
            // Best! map 3, 60 fps on a new game, 30-49 after a load or crash
            // rescue resume). One compiled builder per class and key list
            // stores the properties by name, in the saved order, the way a
            // constructor does. Hash-like plain objects (self switch tables,
            // id-keyed maps) keep the keyed copy.
            var shapeBuilders = new Map(), shapeBuilderCount = 0, shapeBuilderOff = false;
            var shapeIdentRe = /^[A-Za-z_$][\w$]*$/;
            var shapeBuilderFor = function(cls, keys, plain) {
                if (shapeBuilderOff || keys.length === 0 || keys.length > 120) return null;
                if (plain && keys.length < 8) return null;   // small: already fast
                var sig = cls + '|' + keys.join('\u0001');
                var b = shapeBuilders.get(sig);
                if (b !== undefined) return b;
                b = null;
                var ok = true;
                for (var i = 0; i < keys.length && ok; i++) {
                    var key = keys[i];
                    if (key === '__proto__' || /^(0|[1-9][0-9]*)$/.test(key)) ok = false;
                    else if (plain && !shapeIdentRe.test(key)) ok = false;
                }
                if (ok && shapeBuilderCount < 4096) {
                    var body = '';
                    for (var j = 0; j < keys.length; j++) {
                        var q = JSON.stringify(keys[j]);
                        body += 'd[' + q + ']=f(o[' + q + '],d,' + q + ');';
                    }
                    try { b = new Function('d', 'o', 'f', body); ++shapeBuilderCount; }
                    catch (e) { b = null; }
                    if (shapeBuilderCount >= 4096) console.log('[logic-fast] JsonEx shape builder cap reached');
                }
                shapeBuilders.set(sig, b);
                return b;
            };
            if (window.__hrpgNoShapeBuilders) shapeBuilderOff = true;
            if (isMvParse) {
                var origJsonExParseMv = JsonEx.parse;
                var decodeMvNode = function(val, circular, registry) {
                    if (!val || typeof val !== 'object') return val;
                    if (Array.isArray(val)) {
                        for (var i = 0, n = val.length; i < n; i++) {
                            var el = val[i];
                            if (el && typeof el === 'object') {
                                if (el['@a']) {
                                    var body = el['@a'];
                                    if (el['@c'] !== undefined) registry[el['@c']] = body;
                                    val[i] = decodeMvNode(body, circular, registry);
                                } else if (el['@r'] !== undefined) {
                                    circular.push([i, val, el['@r']]);
                                } else {
                                    val[i] = decodeMvNode(el, circular, registry);
                                }
                            }
                        }
                        return val;
                    }
                    var cid = val['@c'];
                    var ctorName = val['@'];
                    var ctor = ctorName ? window[ctorName] : null;
                    var dst = (ctor && ctor.prototype) ? Object.create(ctor.prototype) : {};
                    if (cid !== undefined) registry[cid] = dst;
                    var mvKeys = [];
                    for (var kk in val) {
                        if (kk !== '@' && kk !== '@c' && Object.prototype.hasOwnProperty.call(val, kk)) mvKeys.push(kk);
                    }
                    var mvBuild = shapeBuilderFor((ctor && ctor.prototype) ? ctorName : '', mvKeys, !(ctor && ctor.prototype));
                    if (mvBuild) {
                        mvBuild(dst, val, function(child, d, key) {
                            if (!child || typeof child !== 'object') return child;
                            if (child['@a']) {
                                var abody2 = child['@a'];
                                if (child['@c'] !== undefined) registry[child['@c']] = abody2;
                                return decodeMvNode(abody2, circular, registry);
                            }
                            if (child['@r'] !== undefined) { circular.push([key, d, child['@r']]); return null; }
                            return decodeMvNode(child, circular, registry);
                        });
                        return dst;
                    }
                    for (var k in val) {
                        if (k === '@' || k === '@c' || !Object.prototype.hasOwnProperty.call(val, k)) continue;
                        var child = val[k];
                        if (child && typeof child === 'object') {
                            if (child['@a']) {
                                var abody = child['@a'];
                                if (child['@c'] !== undefined) registry[child['@c']] = abody;
                                dst[k] = decodeMvNode(abody, circular, registry);
                            } else if (child['@r'] !== undefined) {
                                circular.push([k, dst, child['@r']]);
                                dst[k] = null;
                            } else {
                                dst[k] = decodeMvNode(child, circular, registry);
                            }
                        } else {
                            dst[k] = child;
                        }
                    }
                    return dst;
                };
                JsonEx.parse = function(json) {
                    if (window.__hrpgNoNativeJsonEx) return origJsonExParseMv.call(this, json);
                    var raw = JSON.parse(json);
                    if (!raw || typeof raw !== 'object') return raw;
                    var circular = [];
                    var registry = Object.create(null);
                    var out;
                    if (raw['@a']) {
                        var rbody = raw['@a'];
                        if (raw['@c'] !== undefined) registry[raw['@c']] = rbody;
                        out = decodeMvNode(rbody, circular, registry);
                    } else {
                        out = decodeMvNode(raw, circular, registry);
                    }
                    for (var c = 0, cn = circular.length; c < cn; c++) {
                        var rec = circular[c];
                        rec[1][rec[0]] = registry[rec[2]];
                    }
                    return out;
                };
                console.log('[logic-fast] non-deleting fast JsonEx.parse on (MV)');
            } else if (isMzParse) {
                var origJsonExParseMz = JsonEx.parse;
                var mzChild = function(child) {
                    return (child && typeof child === 'object') ? decodeMzNode(child) : child;
                };
                var decodeMzNode = function(val) {
                    if (!val || typeof val !== 'object') return val;
                    if (Array.isArray(val)) {
                        for (var i = 0, n = val.length; i < n; i++) {
                            var el = val[i];
                            if (el && typeof el === 'object') val[i] = decodeMzNode(el);
                        }
                        return val;
                    }
                    var ctorName = val['@'];
                    if (ctorName) {
                        var ctor = window[ctorName];
                        if (ctor && ctor.prototype) {
                            var dst = Object.create(ctor.prototype);
                            var mzKeys = [];
                            for (var kk in val) {
                                if (kk !== '@' && Object.prototype.hasOwnProperty.call(val, kk)) mzKeys.push(kk);
                            }
                            var mzBuild = shapeBuilderFor(ctorName, mzKeys, false);
                            if (mzBuild) {
                                mzBuild(dst, val, mzChild);
                                return dst;
                            }
                            for (var k in val) {
                                if (k === '@' || !Object.prototype.hasOwnProperty.call(val, k)) continue;
                                var child = val[k];
                                dst[k] = (child && typeof child === 'object') ? decodeMzNode(child) : child;
                            }
                            return dst;
                        }
                    }
                    for (var k2 in val) {
                        if (!Object.prototype.hasOwnProperty.call(val, k2)) continue;
                        var ch2 = val[k2];
                        if (ch2 && typeof ch2 === 'object') val[k2] = decodeMzNode(ch2);
                    }
                    return val;
                };
                JsonEx.parse = function(json) {
                    if (window.__hrpgNoNativeJsonEx) return origJsonExParseMz.call(this, json);
                    var raw = JSON.parse(json);
                    return (raw && typeof raw === 'object') ? decodeMzNode(raw) : raw;
                };
                console.log('[logic-fast] non-deleting fast JsonEx.parse on (MZ)');
            }
        }
    }

    // Window palette reads consume exactly one pixel. The native scalar
    // helper follows the same getImageData path without creating an array.
    var stockGetPixel = "function(x,y){vardata=this._context.getImageData(x,y,1,1).data;varresult='#';for(vari=0;i<3;i++){result+=data[i].toString(16).padZero(2);}returnresult;}";
    if (typeof Bitmap !== 'undefined' && srcLet(Bitmap.prototype.getPixel) === stockGetPixel &&
        srcLet(String.prototype.padZero) === "function(length){vars=this;while(s.length<length){s='0'+s;}returns;}") {
        var originalPixel = Bitmap.prototype.getPixel;
        var nativeImageData = null;
        Bitmap.prototype.getPixel = function(x, y) {
            var context = this._context;
            if (context && typeof context.__hrpgReadRGB === 'function' &&
                typeof x === 'number' && typeof y === 'number') {
                if (!nativeImageData && typeof context.getImageData === 'function' &&
                    Function.prototype.toString.call(context.getImageData).indexOf('[native code]') >= 0)
                    nativeImageData = context.getImageData;
                if (nativeImageData && context.getImageData === nativeImageData) {
                    var rgb = context.__hrpgReadRGB(x, y);
                    if (rgb >= 0) return '#' + (rgb + 0x1000000).toString(16).slice(1);
                }
            }
            return originalPixel.call(this, x, y);
        };
        console.log('[logic-fast] scalar MV palette reads on');
    }

    // Keep the YEP wrapper's own position rounding. Fuse only the exact
    // stock text sequence, and honor plugins overriding either drawing pass.
    if (typeof Bitmap !== 'undefined') {
        var textOwner = Bitmap.prototype, textKey = 'drawText';
        if (typeof Yanfly !== 'undefined' && Yanfly && Yanfly.Core &&
            srcLet(textOwner.drawText) === 'function(text,x,y,mW,l,align){x=Math.floor(x);y=Math.floor(y);if(mW<0)mW=0;mW=Math.floor(mW);l=Math.floor(l);Yanfly.Core.Bitmap_drawText.call(this,text,x,y,mW,l,align);}') {
            textOwner = Yanfly.Core;
            textKey = 'Bitmap_drawText';
        }
        var drawStock = textOwner[textKey];
        var outlineStock = Bitmap.prototype._drawTextOutline, bodyStock = Bitmap.prototype._drawTextBody;
        if (srcLet(drawStock) === "function(text,x,y,maxWidth,lineHeight,align){if(text!==undefined){vartx=x;varty=y+lineHeight-(lineHeight-this.fontSize*0.7)/2;varcontext=this._context;varalpha=context.globalAlpha;maxWidth=maxWidth||0xffffffff;if(align==='center'){tx+=maxWidth/2;}if(align==='right'){tx+=maxWidth;}context.save();context.font=this._makeFontNameText();context.textAlign=align;context.textBaseline='alphabetic';context.globalAlpha=1;this._drawTextOutline(text,tx,ty,maxWidth);context.globalAlpha=alpha;this._drawTextBody(text,tx,ty,maxWidth);context.restore();this._setDirty();}}" &&
            srcLet(outlineStock) === "function(text,tx,ty,maxWidth){varcontext=this._context;context.strokeStyle=this.outlineColor;context.lineWidth=this.outlineWidth;context.lineJoin='round';context.strokeText(text,tx,ty,maxWidth);}" &&
            srcLet(bodyStock) === 'function(text,tx,ty,maxWidth){varcontext=this._context;context.fillStyle=this.textColor;context.fillText(text,tx,ty,maxWidth);}') {
            var textMethods = null;
            function nativeTextMethods(c) {
                if (!textMethods) {
                    var f = [c.save, c.restore, c.strokeText, c.fillText];
                    for (var j = 0; j < f.length; ++j)
                        if (typeof f[j] !== 'function' ||
                            Function.prototype.toString.call(f[j]).indexOf('[native code]') < 0) return false;
                    textMethods = f;
                }
                return c.save === textMethods[0] && c.restore === textMethods[1] &&
                    c.strokeText === textMethods[2] && c.fillText === textMethods[3];
            }
            textOwner[textKey] = function(text, x, y, maxWidth, lineHeight, align) {
                if (text === undefined) return;
                var c = this._context;
                if (this._drawTextOutline !== outlineStock || this._drawTextBody !== bodyStock ||
                    !c || typeof c.__hrpgBitmapText !== 'function' ||
                    (typeof text !== 'string' && typeof text !== 'number') ||
                    typeof x !== 'number' || typeof y !== 'number' || typeof lineHeight !== 'number' ||
                    (maxWidth !== undefined && typeof maxWidth !== 'number') ||
                    (align !== undefined && typeof align !== 'string') ||
                    typeof this.textColor !== 'string' || typeof this.outlineColor !== 'string' ||
                    typeof this.outlineWidth !== 'number' || !nativeTextMethods(c))
                    return drawStock.apply(this, arguments);
                var tx = x, ty = y + lineHeight - (lineHeight - this.fontSize * 0.7) / 2;
                maxWidth = maxWidth || 0xffffffff;
                if (align === 'center') tx += maxWidth / 2;
                if (align === 'right') tx += maxWidth;
                c.__hrpgBitmapText(text, tx, ty, maxWidth, this._makeFontNameText(), align,
                                   this.outlineColor, this.outlineWidth, this.textColor);
                this._setDirty();
            };
            console.log('[logic-fast] stock MV text in one canvas call on');
        }
    }

    if (typeof Bitmap !== 'undefined' && srcLet(Bitmap.prototype.measureTextWidth) ===
        'function(text){varcontext=this._context;context.save();context.font=this._makeFontNameText();varwidth=context.measureText(text).width;context.restore();returnwidth;}') {
        var measureStock = Bitmap.prototype.measureTextWidth;
        var measureMethods = null;
        Bitmap.prototype.measureTextWidth = function(text) {
            var c = this._context;
            if (!c || typeof c.__hrpgMeasureWidth !== 'function' ||
                (typeof text !== 'string' && typeof text !== 'number'))
                return measureStock.call(this, text);
            if (!measureMethods) {
                var f = [c.save, c.restore, c.measureText];
                for (var j = 0; j < f.length; ++j)
                    if (typeof f[j] !== 'function' ||
                        Function.prototype.toString.call(f[j]).indexOf('[native code]') < 0)
                        return measureStock.call(this, text);
                measureMethods = f;
            }
            if (c.save !== measureMethods[0] || c.restore !== measureMethods[1] ||
                c.measureText !== measureMethods[2]) return measureStock.call(this, text);
            return c.__hrpgMeasureWidth(this._makeFontNameText(), text);
        };
        console.log('[logic-fast] scalar MV text width on');
    }

    // J. Bitmap.adjustTone in C. Every window tints its background with it
    // (getImageData, a JS loop over every pixel, putImageData: ~40 ms per
    // window on the Vita). The native call gives the same pixels; see
    // canvas2d::adjustTone.
    var stockTone = 'function(r,g,b){if((r||g||b)&&this.width>0&&this.height>0){varcontext=this._context;varimageData=context.getImageData(0,0,this.width,this.height);varpixels=imageData.data;for(vari=0;i<pixels.length;i+=4){pixels[i+0]+=r;pixels[i+1]+=g;pixels[i+2]+=b;}context.putImageData(imageData,0,0);this._setDirty();}}';
    if (typeof Bitmap !== 'undefined' && src(Bitmap.prototype.adjustTone) === stockTone) {
        var stockAdjust = Bitmap.prototype.adjustTone;
        Bitmap.prototype.adjustTone = function(r, g, b) {
            if ((r || g || b) && this.width > 0 && this.height > 0) {
                var context = this._context;
                if (!context || typeof context.__hrpgAdjustTone !== 'function' ||
                    context.canvas && (context.canvas.width !== this.width || context.canvas.height !== this.height))
                    return stockAdjust.call(this, r, g, b);
                context.__hrpgAdjustTone(r, g, b);
                this._setDirty();
            }
        };
        console.log('[logic-fast] native adjustTone on');
    }

    // J2. Bitmap.rotateHue in C. Stock MV/MZ allocates a full ImageData
    // Uint8ClampedArray + temp C++ readback buffer (2 x W*H*4 bytes on top of
    // c->pixels) and runs a multi-second JS RGB<->HSL loop over 1M+ pixels.
    if (typeof Bitmap !== 'undefined' && typeof Bitmap.prototype.rotateHue === 'function') {
        var rhSrc = src(Bitmap.prototype.rotateHue);
        if (rhSrc.indexOf('functionrgbToHsl(') !== -1 &&
            rhSrc.indexOf('functionhslToRgb(') !== -1 &&
            rhSrc.indexOf('context.getImageData(0,0,this.width,this.height)') !== -1 &&
            rhSrc.indexOf('context.putImageData(imageData,0,0)') !== -1) {
            var stockRotateHue = Bitmap.prototype.rotateHue;
            Bitmap.prototype.rotateHue = function(offset) {
                if (offset && this.width > 0 && this.height > 0) {
                    var context = this._context;
                    if (!context || typeof context.__hrpgRotateHue !== 'function' ||
                        (context.canvas && (context.canvas.width !== this.width || context.canvas.height !== this.height)))
                        return stockRotateHue.call(this, offset);
                    context.__hrpgRotateHue(offset);
                    this._setDirty();
                }
            };
            console.log('[logic-fast] native rotateHue on');
        }
    }

    // K. Map refresh only for the events whose page conditions changed.
    if (!window.__hrpgFullMapRefresh)
        applyIncrementalMapRefresh(src, metaIds, !!(O && O.___Game_Switches_value___ && O.___Game_Variables_value___), sync);

    // K2. YEP_ButtonCommonEvents: stock updateButtonEvents iterates ~100 keys
    // in Yanfly.Param.BCEList every tick. When no button is pressed
    // (Input._latestButton === null), stock Input.isRepeated is always false.
    if (typeof Scene_Map !== 'undefined' && typeof Input !== 'undefined' &&
        typeof Scene_Map.prototype.updateButtonEvents === 'function' &&
        srcLet(Scene_Map.prototype.updateButtonEvents) === 'function(){for(varkeyinYanfly.Param.BCEList){vareventId=Yanfly.Param.BCEList[key];if(eventId<=0)continue;if(!Input.isRepeated(key))continue;$gameTemp.reserveCommonEvent(eventId);break;}}' &&
        srcLet(Input.isRepeated) === "function(keyName){if(this._isEscapeCompatible(keyName)&&this.isRepeated('escape')){returntrue;}else{return(this._latestButton===keyName&&(this._pressedTime===0||(this._pressedTime>=this.keyRepeatWait&&this._pressedTime%this.keyRepeatInterval===0)));}}") {
        var origBce = Scene_Map.prototype.updateButtonEvents, f_isRep = Input.isRepeated;
        Scene_Map.prototype.updateButtonEvents = function() {
            if (!Input._latestButton && Input.isRepeated === f_isRep) return;
            return origBce.call(this);
        };
        console.log('[logic-fast] YEP_ButtonCommonEvents idle skip on');
    }

    // L. Break triple-buffer 40 FPS / 30 FPS limit cycles on MV fixed-timestep
    // loops (stock SceneManager.updateMain and TDDP_FluidTimestep). When 1 logic
    // tick + render fits under 16.67 ms (<15.2 ms) AND wall-clock frame time
    // confirms the GPU also finishes in 1 VSync (<20 ms), damping one bounce
    // frame lets the loop re-lock to 1 tick/frame at 59.94 FPS (full 60 ticks/s).
    // If a damped 1-tick frame still misses VSync (>=22 ms wall-clock, e.g. GPU
    // bound), back off so logic update rate is never slowed down.
    if (typeof SceneManager !== 'undefined' && typeof SceneManager.updateMain === 'function' &&
        typeof SceneManager.updateScene === 'function' &&
        (typeof SceneManager._dt === 'number' || typeof SceneManager._deltaTime === 'number') &&
        typeof SceneManager._accumulator === 'number' && !window.__hrpgNoVSyncDamp) {
        var origUm = SceneManager.updateMain, origUs = SceneManager.updateScene;
        var tickCount = 0, prevTicks = 0, multiRun = 0, probeCooldown = 0;
        var ema1 = 15.0, dampNext = false, dampCount = 0, lastFrameT = 0, justDamped = false, lastSceneRef = null;
        var wrappedUs = function() {
            tickCount++;
            return origUs.apply(this, arguments);
        };
        var wrappedUm = function() {
            var wallT0 = performance.now();
            var wallDt = lastFrameT > 0 ? (wallT0 - lastFrameT) : 16.7;
            lastFrameT = wallT0;
            // After a scene/map load stall (>=100 ms) or right as a new scene
            // takes over, clamp elapsed time to 1 tick so fixed-timestep catch-up
            // (stock MV or TDDP_FluidTimestep) never jumps a fade-in from black
            // to visible in a single frame.
            var curScene = this._scene;
            var sceneSwitched = curScene !== lastSceneRef;
            lastSceneRef = curScene;
            if (typeof this._accumulator === 'number' && this._accumulator < 0) {
                this._accumulator = 0;
            }
            if ((wallDt >= 100.0 || sceneSwitched) && typeof this._currentTime === 'number') {
                var dtClamp = typeof this._dt === 'number' ? this._dt : this._deltaTime;
                if (dtClamp > 0) {
                    var nowClamp = typeof this.getTimeInMs === 'function' ? this.getTimeInMs() :
                        (typeof this._getTimeInMsWithoutMobileSafari === 'function' ? this._getTimeInMsWithoutMobileSafari() : wallT0);
                    if ((nowClamp - this._currentTime) / 1000 > dtClamp * 1.5 || this._accumulator > dtClamp) {
                        this._currentTime = nowClamp - dtClamp * 1000 - 0.5;
                        this._accumulator = 0;
                    }
                }
            }
            if (justDamped) {
                justDamped = false;
                if (wallDt >= 22.0) probeCooldown = 120; // 1-tick frame still missed VSync (GPU-bound)
            }
            if (dampNext) {
                dampNext = false;
                var dt = typeof this._dt === 'number' ? this._dt : this._deltaTime;
                if (dt > 0 && typeof this._currentTime === 'number') {
                    var nowMs = typeof this.getTimeInMs === 'function' ? this.getTimeInMs() :
                        (typeof this._getTimeInMsWithoutMobileSafari === 'function' ? this._getTimeInMsWithoutMobileSafari() : wallT0);
                    var ft = (nowMs - this._currentTime) / 1000;
                    if (ft > dt && ft < dt * 2.6 && this._accumulator + ft >= dt * 2) {
                        this._currentTime = nowMs - dt * 1000 - 0.5;
                        this._accumulator = 0;
                        dampCount++;
                        justDamped = true;
                    }
                }
            }
            tickCount = 0;
            var t0 = performance.now();
            origUm.call(this);
            var el = performance.now() - t0;
            if (probeCooldown > 0) probeCooldown--;
            if (tickCount === 1) {
                ema1 = ema1 * 0.75 + el * 0.25;
                multiRun = 0;
                if (probeCooldown === 0 && prevTicks >= 2 && el < 16.0 && ema1 < 16.0) {
                    dampNext = true;
                } else if (el >= 16.4) {
                    probeCooldown = 60;
                }
            } else if (tickCount >= 2) {
                multiRun++;
                if (multiRun >= 3 && probeCooldown === 0 && el < 31.0) {
                    dampNext = true;
                    multiRun = 0;
                    probeCooldown = 30;
                }
            }
            prevTicks = tickCount;
        };
        wrappedUs.__profWrapped = true;
        wrappedUm.__profWrapped = true;
        SceneManager.updateScene = wrappedUs;
        SceneManager.updateMain = wrappedUm;
        window.__hrpgVSyncDampStats = function() { return { damped: dampCount, ema1: +ema1.toFixed(2) }; };
        console.log('[logic-fast] VSync multi-tick dampener on');
    }

    // Q. GALV_VisibilityRange: stock Sprite_GalvVisRange.loadBitmap allocates a
    // (Graphics.boxWidth * 4) x (Graphics.boxHeight * 4) bitmap (3264x2496 =
    // 32.6 MB CPU + 32.6 MB GPU) just to surround a small center vignette with
    // solid color, causing OOM on 512 MB Vita hardware. Sprite_GalvVisRange is
    // closure-private inside GALV_VisibilityRange.js, so intercept the public
    // Spriteset_Map.prototype.setVisibilityRange, instantiate the first sprite
    // with galvVis=null (preventing the 32.6 MB loadBitmap during initialize),
    // patch Object.getPrototypeOf(this._galvVisRange).loadBitmap once with a
    // 1-center + 4-disjoint-1x1-border sprite composition (~16 B vs ~62 MB),
    // and then apply the requested image.
    if (typeof Spriteset_Map !== 'undefined' && Spriteset_Map.prototype &&
        typeof Spriteset_Map.prototype.setVisibilityRange === 'function' &&
        !window.__hrpgNoFastGalvVis) {
        var svrSrc = srcLet(Spriteset_Map.prototype.setVisibilityRange);
        if (svrSrc.indexOf('newSprite_GalvVisRange()') !== -1 &&
            svrSrc.indexOf('$gameSystem.galvVis=image') !== -1) {
            var origSetVisRange = Spriteset_Map.prototype.setVisibilityRange;
            var galvVisPatched = false;
            var fastGalvVisLoadBitmap = function() {
                var visName = (typeof $gameSystem !== 'undefined' && $gameSystem) ? $gameSystem.galvVis : null;
                if (!visName) {
                    if (this._hrpgVisSprites) {
                        for (var ci = 0; ci < this._hrpgVisSprites.length; ci++) {
                            this._hrpgVisSprites[ci].visible = false;
                        }
                    }
                    this.name = visName;
                    return;
                }
                var img = ImageManager.loadSystem(visName);
                if (!img || !img.isReady()) return;
                if (this.bitmap) {
                    var oldBm = this.bitmap;
                    this.bitmap = null;
                    if (!oldBm._url) {
                        var oldC = oldBm.__canvas || oldBm._canvas;
                        if (oldC && typeof oldC.__hrpgRelease === 'function') oldC.__hrpgRelease();
                    }
                }
                var iw = img.width;
                var ih = img.height;
                var color = img.getPixel(0, 0);
                var fillBm = this._hrpgVisFillBm;
                if (!fillBm || this._hrpgVisFillColor !== color) {
                    if (fillBm && !fillBm._url) {
                        var oldFc = fillBm.__canvas || fillBm._canvas;
                        if (oldFc && typeof oldFc.__hrpgRelease === 'function') oldFc.__hrpgRelease();
                    }
                    // 2x2, not 1x1: the fast transform walk (pixi_walk_fast.js
                    // isEmptyBitmap) treats a URL-less 1x1 bitmap as MV's empty
                    // placeholder and skips its transform, which left the border
                    // fills at stale positions (Termina fog cut off on the left).
                    fillBm = new Bitmap(2, 2);
                    var fc = fillBm.__canvas || fillBm._canvas;
                    if (fc && typeof fc.__hrpgSetPreferCpu === 'function') fc.__hrpgSetPreferCpu(true);
                    fillBm.fillRect(0, 0, 2, 2, color);
                    this._hrpgVisFillBm = fillBm;
                    this._hrpgVisFillColor = color;
                }
                if (!this._hrpgVisSprites) {
                    var sTop = new Sprite();
                    var sBot = new Sprite();
                    var sLeft = new Sprite();
                    var sRight = new Sprite();
                    var sCenter = new Sprite();
                    sCenter.anchor.x = 0.5;
                    sCenter.anchor.y = 0.5;
                    this._hrpgVisSprites = [sTop, sBot, sLeft, sRight, sCenter];
                    this.addChild(sTop);
                    this.addChild(sBot);
                    this.addChild(sLeft);
                    this.addChild(sRight);
                    this.addChild(sCenter);
                }
                var totalW = Graphics.boxWidth * 4;
                var totalH = Graphics.boxHeight * 4;
                var hw = totalW * 0.5;
                var hh = totalH * 0.5;
                var ihw = iw * 0.5;
                var ihh = ih * 0.5;
                var topH = Math.max(0, hh - ihh);
                var sideW = Math.max(0, hw - ihw);

                var topS = this._hrpgVisSprites[0];
                topS.bitmap = fillBm;
                topS.x = -hw; topS.y = -hh;
                topS.scale.x = totalW / 2; topS.scale.y = topH / 2;
                topS.visible = topH > 0;

                var botS = this._hrpgVisSprites[1];
                botS.bitmap = fillBm;
                botS.x = -hw; botS.y = ihh;
                botS.scale.x = totalW / 2; botS.scale.y = topH / 2;
                botS.visible = topH > 0;

                var leftS = this._hrpgVisSprites[2];
                leftS.bitmap = fillBm;
                leftS.x = -hw; leftS.y = -ihh;
                leftS.scale.x = sideW / 2; leftS.scale.y = ih / 2;
                leftS.visible = sideW > 0 && ih > 0;

                var rightS = this._hrpgVisSprites[3];
                rightS.bitmap = fillBm;
                rightS.x = ihw; rightS.y = -ihh;
                rightS.scale.x = sideW / 2; rightS.scale.y = ih / 2;
                rightS.visible = sideW > 0 && ih > 0;

                var cenS = this._hrpgVisSprites[4];
                cenS.bitmap = img;
                cenS.x = 0; cenS.y = 0;
                cenS.visible = true;

                this.anchor.x = 0.5;
                this.anchor.y = 0.5;
                if (typeof $gamePlayer !== 'undefined' && $gamePlayer) {
                    this.x = $gamePlayer.screenX();
                    this.y = $gamePlayer.screenY();
                }
                if (typeof Galv !== 'undefined' && Galv.VR) this.z = Galv.VR.z;
                this.name = visName;
            };
            Spriteset_Map.prototype.setVisibilityRange = function(image) {
                if (!galvVisPatched && !this._galvVisRange) {
                    origSetVisRange.call(this, null);
                    if (this._galvVisRange) {
                        var proto = Object.getPrototypeOf(this._galvVisRange);
                        if (proto && typeof proto.loadBitmap === 'function') {
                            var gvrSrc = srcLet(proto.loadBitmap);
                            if (gvrSrc.indexOf('Graphics.boxWidth*4') !== -1 &&
                                gvrSrc.indexOf('Graphics.boxHeight*4') !== -1 &&
                                gvrSrc.indexOf('this.bitmap.fillRect(') !== -1 &&
                                gvrSrc.indexOf('this.bitmap.clearRect(') !== -1 &&
                                gvrSrc.indexOf('this.bitmap.blt(') !== -1) {
                                proto.loadBitmap = fastGalvVisLoadBitmap;
                                console.log('[logic-fast] GALV_VisibilityRange 5-sprite low-mem mode on');
                            }
                        }
                    }
                    galvVisPatched = true;
                    $gameSystem.galvVis = image;
                    if (this._galvVisRange && image) this._galvVisRange.update();
                    return;
                }
                return origSetVisRange.call(this, image);
            };
            console.log('[logic-fast] GALV_VisibilityRange hook armed');
        }
    }
}

// Every switch, variable or self switch change makes MV refresh the map,
// which re-checks the page conditions of every event on it (F&H dungeon maps:
// 320 events, 800+ condition checks, every tick, because parallel events
// change some value each tick). A page choice depends only on the values its
// conditions name. So when the map is set up, the switch and variable ids its
// events' pages name are listed once, with the events that use each; a
// refresh then compares just those values with their last ones (direct
// writes included) and re-checks only the events that use a changed one, any
// whose own self switch changed, any whose page or erased state was changed
// outside a refresh, and every event whose conditions read something not
// tracked here (items, actors, Olivia meta switches/variables), as before.
// The tile event list is rebuilt when any event's tile state changed.
// Anything structural (new map or map data, new events, a loaded save, new
// switch or self switch stores) takes the stock full refresh. Common events
// are refreshed exactly as before.
function applyIncrementalMapRefresh(src, metaIds, oliviaReads, sync) {
    var STOCK = {
        mapRefresh: 'function(){this.events().forEach(function(event){event.refresh();});this._commonEvents.forEach(function(event){event.refresh();});this.refreshTileEvents();this._needsRefresh=false;}',
        eventRefresh: 'function(){varnewPageIndex=this._erased?-1:this.findProperPageIndex();if(this._pageIndex!==newPageIndex){this._pageIndex=newPageIndex;this.setupPage();}}',
        findPage: 'function(){varpages=this.event().pages;for(vari=pages.length-1;i>=0;i--){varpage=pages[i];if(this.meetsConditions(page)){returni;}}return-1;}',
        meets: "function(page){varc=page.conditions;if(c.switch1Valid){if(!$gameSwitches.value(c.switch1Id)){returnfalse;}}if(c.switch2Valid){if(!$gameSwitches.value(c.switch2Id)){returnfalse;}}if(c.variableValid){if($gameVariables.value(c.variableId)<c.variableValue){returnfalse;}}if(c.selfSwitchValid){varkey=[this._mapId,this._eventId,c.selfSwitchCh];if($gameSelfSwitches.value(key)!==true){returnfalse;}}if(c.itemValid){varitem=$dataItems[c.itemId];if(!$gameParty.hasItem(item)){returnfalse;}}if(c.actorValid){varactor=$gameActors.actor(c.actorId);if(!$gameParty.members().contains(actor)){returnfalse;}}returntrue;}",
        event: 'function(){return$dataMap.events[this._eventId];}',
        swValue: 'function(switchId){return!!this._data[switchId];}',
        varValue: 'function(variableId){returnthis._data[variableId]||0;}',
        ssValue: 'function(key){return!!this._data[key];}',
        tileEvents: 'function(){this.tileEvents=this.events().filter(function(event){returnevent.isTile();});}',
        isTile: 'function(){returnthis._tileId>0&&this._priorityType===0;}'
    };
    var M = Game_Map.prototype, E = Game_Event.prototype;
    var off = [];
    if (src(M.refresh) !== STOCK.mapRefresh) off.push('Game_Map.refresh');
    if (src(E.refresh) !== STOCK.eventRefresh) off.push('Game_Event.refresh');
    if (src(E.findProperPageIndex) !== STOCK.findPage) off.push('findProperPageIndex');
    if (src(E.meetsConditions) !== STOCK.meets) off.push('meetsConditions');
    if (src(E.event) !== STOCK.event) off.push('Game_Event.event');
    if (src(M.refreshTileEvents) !== STOCK.tileEvents) off.push('refreshTileEvents');
    if (src(E.isTile) !== STOCK.isTile) off.push('isTile');
    // Olivia_MetaControls: its value() is stock for untagged ids (section D);
    // tagged ids are read from its own store, so events using them are
    // re-checked every time.
    if (!oliviaReads && src(Game_Switches.prototype.value) !== STOCK.swValue) off.push('Game_Switches.value');
    if (!oliviaReads && src(Game_Variables.prototype.value) !== STOCK.varValue) off.push('Game_Variables.value');
    if (src(Game_SelfSwitches.prototype.value) !== STOCK.ssValue) off.push('Game_SelfSwitches.value');
    if (off.length) {
        console.log('[logic-fast] incremental map refresh off: not stock: ' + off.join(', '));
        return;
    }
    var metaSw = null, metaVar = null;   // read once $dataSystem is loaded

    // Self switch writes come from sync.ssDirty (recorded in setValue above).
    var ssChanged = sync ? sync.ssDirty : [];
    if (!sync) {
        var ssSet = Game_SelfSwitches.prototype.setValue;
        Game_SelfSwitches.prototype.setValue = function(key, value) {
            if (!!this._data[key] !== !!value) ssChanged.push(String(key));
            return ssSet.apply(this, arguments);
        };
    }

    var stats = window.__hrpgMapRefresh = { full: 0, partial: 0, fast: 0, checked: 0, skipped: 0, tiles: 0, mismatch: 0, ms: 0 };
    // ux0:/data/runtime_check_map_refresh.flag: also run the stock page check
    // for every skipped event and log any difference (slow; for tests).
    var check = !!window.__hrpgCheckMapRefresh;
    var stockRefresh = M.refresh;
    var GCEp = typeof Game_CommonEvent === 'function' ? Game_CommonEvent.prototype : null;
    var ceRefreshStock = GCEp &&
        src(GCEp.refresh) === 'function(){if(this.isActive()){if(!this._interpreter){this._interpreter=newGame_Interpreter();}}else{this._interpreter=null;}}' &&
        src(GCEp.isActive) === 'function(){varevent=this.event();returnevent.trigger===2&&$gameSwitches.value(event.switchId);}' &&
        src(GCEp.event) === 'function(){return$dataCommonEvents[this._commonEventId];}';
    var f_ceRef = ceRefreshStock ? GCEp.refresh : null, f_ceAct = ceRefreshStock ? GCEp.isActive : null, f_ceEv = ceRefreshStock ? GCEp.event : null;
    // Per map object, outside it: $gameMap is saved with every own property.
    var refreshState = new WeakMap();

    function isTile(ev) { return ev._tileId > 0 && ev._priorityType === 0; }
    function changedVar(cur, prev) {
        if (cur === prev) return typeof cur === 'object' && cur !== null;   // may change in place
        return (cur || 0) !== (prev || 0) || typeof cur === 'object';
    }

    function buildRefreshState(map) {
        if (!metaSw) {
            metaSw = oliviaReads ? metaIds($dataSystem.switches) : [];
            metaVar = oliviaReads ? metaIds($dataSystem.variables) : [];
        }
        var evs = [], always = [], swAt = {}, vrAt = {}, ssAt = {}, ceSwAt = {};
        var st = {
            mapId: map._mapId, dataMap: $dataMap, events: map._events, count: map._events.length,
            commonEvents: map._commonEvents, ceCount: map._commonEvents.length,
            sw: $gameSwitches, swData: $gameSwitches._data, vr: $gameVariables, vrData: $gameVariables._data,
            ss: $gameSelfSwitches, ssData: $gameSelfSwitches._data,
            evs: evs, always: always, swAt: swAt, vrAt: vrAt, ceSwAt: ceSwAt,
            swIds: [], swPrev: [], swEv: [], vrIds: [], vrPrev: [], vrEv: [],
            ssEv: ssAt, pg: [], er: [], tl: [], mark: null, list: []
        };
        function use(at, ids, evLists, id, k) {
            var slot = at[id];
            if (slot === undefined) { slot = at[id] = ids.length; ids.push(id); evLists.push([]); }
            var list = evLists[slot];
            if (list[list.length - 1] !== k) list.push(k);
        }
        var events = map._events;
        for (var i = 0; i < events.length; i++) {
            var ev = events[i];
            if (!ev) continue;
            var k = evs.length, data = ev.event(), pages = data && data.pages, every = !pages;
            evs.push(ev);
            if (pages) for (var p = 0; p < pages.length && !every; p++) {
                var c = pages[p] && pages[p].conditions;
                if (!c || c.itemValid || c.actorValid) { every = true; break; }
                if (c.switch1Valid) { if (metaSw[c.switch1Id]) every = true; else use(swAt, st.swIds, st.swEv, c.switch1Id, k); }
                if (c.switch2Valid) { if (metaSw[c.switch2Id]) every = true; else use(swAt, st.swIds, st.swEv, c.switch2Id, k); }
                if (c.variableValid) { if (metaVar[c.variableId]) every = true; else use(vrAt, st.vrIds, st.vrEv, c.variableId, k); }
                if (c.selfSwitchValid) {
                    var own = ssAt[ev._eventId] || (ssAt[ev._eventId] = []);
                    if (own[own.length - 1] !== k) own.push(k);
                }
            }
            if (every) always.push(k);
            st.pg.push(ev._pageIndex);
            st.er.push(ev._erased);
            st.tl.push(isTile(ev));
        }
        var ces = map._commonEvents, dce = $dataCommonEvents;
        for (var ci = 0; ci < ces.length; ci++) {
            var ce = ces[ci];
            if (!ce) continue;
            var cev = dce[ce._commonEventId];
            if (cev && cev.trigger === 2 && cev.switchId > 0) {
                var arr = ceSwAt[cev.switchId];
                if (!arr) ceSwAt[cev.switchId] = [ci];
                else arr.push(ci);
            }
        }
        var sw = $gameSwitches._data, vr = $gameVariables._data;
        for (var s = 0; s < st.swIds.length; s++) st.swPrev.push(!!sw[st.swIds[s]]);
        for (var v = 0; v < st.vrIds.length; v++) st.vrPrev.push(vr[st.vrIds[v]]);
        st.mark = new Uint8Array(evs.length);
        refreshState.set(map, st);
        ssChanged.length = 0;
        if (sync) { sync.swDirty.length = 0; sync.varDirty.length = 0; sync.externalRefresh = false; }
    }

    function full(map) {
        stockRefresh.call(map);
        stats.full++;
        buildRefreshState(map);
    }

    var origSetupEvents = M.setupEvents;
    if (typeof origSetupEvents === 'function') {
        M.setupEvents = function() {
            var r = origSetupEvents.apply(this, arguments);
            if ($dataMap && Array.isArray(this._events) && Array.isArray(this._commonEvents) &&
                typeof $gameSwitches === 'object' && $gameSwitches &&
                typeof $gameVariables === 'object' && $gameVariables &&
                typeof $gameSelfSwitches === 'object' && $gameSelfSwitches) {
                buildRefreshState(this);
            }
            return r;
        };
    }

    function markList(ks, mark, list) {
        for (var n = 0; n < ks.length; n++) {
            var x = ks[n];
            if (!mark[x]) { mark[x] = 1; list.push(x); }
        }
    }

    M.refresh = function() {
        var st = refreshState.get(this);
        if (!st || st.mapId !== this._mapId || st.dataMap !== $dataMap || st.events !== this._events ||
            st.count !== this._events.length || st.commonEvents !== this._commonEvents ||
            st.ceCount !== this._commonEvents.length ||
            st.sw !== $gameSwitches || st.swData !== $gameSwitches._data ||
            st.vr !== $gameVariables || st.vrData !== $gameVariables._data ||
            st.ss !== $gameSelfSwitches || st.ssData !== $gameSelfSwitches._data)
            return full(this);

        var t0 = performance.now();
        var evs = st.evs, mark = st.mark, list = st.list;
        list.length = 0;
        var sw = $gameSwitches._data, vr = $gameVariables._data;
        var ceStockNow = ceRefreshStock && GCEp.refresh === f_ceRef && GCEp.isActive === f_ceAct && GCEp.event === f_ceEv;
        var i, j, k, ids;

        // O(dirty) fast path: when every refresh request since last refresh came
        // solely from Game_Switches/Variables/SelfSwitches.setValue and no map
        // event uses untracked conditions (always.length === 0).
        if (sync && !sync.externalRefresh && !check && st.always.length === 0 && ceStockNow) {
            var swD = sync.swDirty, vrD = sync.varDirty;
            var swAt = st.swAt, vrAt = st.vrAt, ceSwAt = st.ceSwAt;
            var ces0 = this._commonEvents, dce0 = $dataCommonEvents, gsw0 = $gameSwitches;
            for (i = 0; i < swD.length; i++) {
                var sid = swD[i];
                var slot = swAt[sid];
                if (slot !== undefined) {
                    var b0 = !!sw[sid];
                    if (b0 !== st.swPrev[slot]) { st.swPrev[slot] = b0; markList(st.swEv[slot], mark, list); }
                }
                var ceList = ceSwAt[sid];
                if (ceList !== undefined) {
                    for (j = 0; j < ceList.length; j++) {
                        var ce0 = ces0[ceList[j]];
                        if (!ce0) continue;
                        var cev0 = dce0[ce0._commonEventId];
                        if (cev0.trigger === 2 && gsw0.value(cev0.switchId)) {
                            if (!ce0._interpreter) ce0._interpreter = new Game_Interpreter();
                        } else {
                            ce0._interpreter = null;
                        }
                    }
                }
            }
            swD.length = 0;
            for (i = 0; i < vrD.length; i++) {
                var vid = vrD[i];
                var vslot = vrAt[vid];
                if (vslot !== undefined) {
                    var val0 = vr[vid];
                    if (changedVar(val0, st.vrPrev[vslot])) { st.vrPrev[vslot] = val0; markList(st.vrEv[vslot], mark, list); }
                }
            }
            vrD.length = 0;
            for (i = 0; i < ssChanged.length; i++) {
                var parts0 = ssChanged[i].split(',');
                if (+parts0[0] === this._mapId && st.ssEv[+parts0[1]]) markList(st.ssEv[+parts0[1]], mark, list);
            }
            ssChanged.length = 0;
            if (list.length > 0) {
                var pg0 = st.pg, er0 = st.er, tl0 = st.tl, tileChanged0 = false;
                if (list.length > 1) list.sort(function(a, b) { return a - b; });
                for (j = 0; j < list.length; j++) {
                    k = list[j];
                    var ev0 = evs[k];
                    ev0.refresh();
                    pg0[k] = ev0._pageIndex;
                    er0[k] = ev0._erased;
                    var t0v = isTile(ev0);
                    if (t0v !== tl0[k]) { tl0[k] = t0v; tileChanged0 = true; }
                    mark[k] = 0;
                }
                if (tileChanged0) { this.refreshTileEvents(); stats.tiles++; }
            }
            this._needsRefresh = false;
            stats.ms += performance.now() - t0;
            stats.partial++;
            stats.fast++;
            stats.checked += list.length;
            stats.skipped += evs.length - list.length;
            if (stats.partial % 600 === 1)
                console.log('[logic-fast] map refresh: full=' + stats.full + ' partial=' + stats.partial + ' fast=' + stats.fast +
                            ' events checked=' + stats.checked + ' skipped=' + stats.skipped + ' tile rebuilds=' + stats.tiles +
                            ' ms/refresh=' + (stats.ms / stats.partial).toFixed(3) +
                            ' watched sw=' + st.swIds.length + ' var=' + st.vrIds.length + ' always=' + st.always.length);
            return;
        }

        if (sync) { sync.swDirty.length = 0; sync.varDirty.length = 0; sync.externalRefresh = false; }
        ids = st.swIds;
        for (i = 0; i < ids.length; i++) {
            var b = !!sw[ids[i]];
            if (b !== st.swPrev[i]) { st.swPrev[i] = b; markList(st.swEv[i], mark, list); }
        }
        ids = st.vrIds;
        for (i = 0; i < ids.length; i++) {
            var val = vr[ids[i]];
            if (changedVar(val, st.vrPrev[i])) { st.vrPrev[i] = val; markList(st.vrEv[i], mark, list); }
        }
        for (i = 0; i < ssChanged.length; i++) {
            var parts = ssChanged[i].split(',');
            if (+parts[0] === this._mapId && st.ssEv[+parts[1]]) markList(st.ssEv[+parts[1]], mark, list);
        }
        ssChanged.length = 0;
        if (st.always.length) markList(st.always, mark, list);
        var pg = st.pg, er = st.er, tl = st.tl, tileChanged = false;
        for (k = 0; k < evs.length; k++) {
            var e = evs[k];
            if (e._pageIndex !== pg[k] || e._erased !== er[k]) { if (!mark[k]) { mark[k] = 1; list.push(k); } }
            else if (isTile(e) !== tl[k]) { tl[k] = !tl[k]; tileChanged = true; }
        }

        if (list.length > 1) list.sort(function(a, b) { return a - b; });   // stock order
        for (j = 0; j < list.length; j++) {
            k = list[j];
            var ev = evs[k];
            ev.refresh();
            pg[k] = ev._pageIndex;
            er[k] = ev._erased;
            var t = isTile(ev);
            if (t !== tl[k]) { tl[k] = t; tileChanged = true; }
            mark[k] = 0;
        }
        if (check) {
            for (k = 0; k < evs.length; k++) {
                var w = evs[k], want = w._erased ? -1 : w.findProperPageIndex();
                if (want !== w._pageIndex && stats.mismatch++ < 20)
                    console.log('[logic-fast] map refresh MISMATCH map=' + this._mapId + ' event=' + w._eventId +
                                ' page=' + w._pageIndex + ' stock=' + want);
            }
        }
        var ces = this._commonEvents, cn = ces.length;
        if (ceStockNow) {
            var dce = $dataCommonEvents, gsw = $gameSwitches;
            for (var c = 0; c < cn; c++) {
                var ce = ces[c];
                if (!ce) continue;
                var cev = dce[ce._commonEventId];
                if (cev.trigger === 2 && gsw.value(cev.switchId)) {
                    if (!ce._interpreter) ce._interpreter = new Game_Interpreter();
                } else {
                    ce._interpreter = null;
                }
            }
        } else {
            for (var c2 = 0; c2 < cn; c2++) {
                if (ces[c2]) ces[c2].refresh();
            }
        }
        if (tileChanged) { this.refreshTileEvents(); stats.tiles++; }
        this._needsRefresh = false;

        stats.ms += performance.now() - t0;
        stats.partial++;
        stats.checked += list.length;
        stats.skipped += evs.length - list.length;
        if (stats.partial % 600 === 1)
            console.log('[logic-fast] map refresh: full=' + stats.full + ' partial=' + stats.partial + ' fast=' + stats.fast +
                        ' events checked=' + stats.checked + ' skipped=' + stats.skipped + ' tile rebuilds=' + stats.tiles +
                        ' ms/refresh=' + (stats.ms / stats.partial).toFixed(3) +
                        ' watched sw=' + st.swIds.length + ' var=' + st.vrIds.length + ' always=' + st.always.length +
                        (check ? ' mismatches=' + stats.mismatch : ''));
    };
    console.log('[logic-fast] incremental map refresh on' + (check ? ' (checking against stock)' : ''));
}

// When the game is slower than 60 fps, MV runs two logic ticks per drawn
// frame, and each tick updates every map sprite, although only the second
// tick's picture is ever shown. Here Spriteset_Map.update only counts the
// ticks; right before the frame is drawn (or snapshotted) it runs once per
// counted tick, so every per-tick counter in it (tile animation, battle
// animations on the map, balloons, weather, plugin pop-ups) still advances
// once per tick. Only the parts that copy game state into sprites run on the
// last of those passes: character sprites, and a stock Terrax light mask.
// Trade-off: a Terrax tint fade or light-grow steps once per drawn frame
// instead of once per tick.
function applyVisualsOncePerFrame(src) {
    var SM = Spriteset_Map.prototype, stockSmUpdate = SM.update;   // includes plugin hooks
    var pending = null, count = 0, flushing = false, lastPass = true;
    var stats = window.__hrpgVisualsOnce = { frames: 0, passes: 0, lightmask: false };
    SM.update = function() {
        if (flushing) return stockSmUpdate.apply(this, arguments);
        if (pending !== this) { pending = this; count = 0; }
        count++;
    };
    var lightmaskTried = false;
    function wrapLightmask(spriteset) {
        lightmaskTried = true;
        var lm = spriteset._lightmask, proto = lm && Object.getPrototypeOf(lm);
        if (!proto || src(proto.update) !== 'function(){this._updateMask();}') return;
        var lmUpdate = proto.update;
        proto.update = function() { if (lastPass) return lmUpdate.apply(this, arguments); };
        stats.lightmask = true;
    }
    function flush() {
        var s = pending, n = count;
        if (!s || !n) return;
        pending = null; count = 0;
        var scene = SceneManager._scene;
        if (!scene || scene._spriteset !== s) return;   // left the map: nothing to show
        if (!lightmaskTried) wrapLightmask(s);
        stats.frames++; stats.passes += n;
        flushing = true;
        try {
            if (n > 1 && s._tilemap && (!s._animationSprites || s._animationSprites.length === 0) &&
                (typeof $gameScreen === 'undefined' || !$gameScreen || $gameScreen.weatherType() === 'none')) {
                s._tilemap.animationCount += n - 1;
                setLastPass(true);
                s.update();
            } else {
                for (var k = 1; k <= n; k++) {
                    setLastPass(k === n);
                    s.update();   // through any later wrapper (profiler), back into stockSmUpdate
                }
            }
        } finally { flushing = false; setLastPass(true); }
    }
    var FLv = window.__hrpgFlags || (window.__hrpgFlags = {});
    var SC = Sprite_Character.prototype, scUpdate = SC.update;   // after section E
    var useSkipFlag = !!(scUpdate && scUpdate.__hrpgSupportsSkip);
    if (!useSkipFlag) {
        SC.update = function() { if (lastPass) return arguments.length === 0 ? scUpdate.call(this) : scUpdate.apply(this, arguments); };
    }
    function setLastPass(v) {
        lastPass = v;
        if (useSkipFlag) FLv.skipScUpdate = !v;
    }
    if (typeof SceneManager.renderScene === 'function') {
        var render = SceneManager.renderScene;
        SceneManager.renderScene = function() {
            // MV's own frame skip draws nothing; the ticks stay counted for the next draw.
            if (this.isCurrentSceneStarted() && !(Graphics._skipCount > 0)) flush();
            return render.apply(this, arguments);
        };
    } else if (typeof Graphics !== 'undefined' && typeof Graphics._canRender === 'function') {
        var canRender = Graphics._canRender;
        Graphics._canRender = function() {
            var ok = canRender.apply(this, arguments);
            if (ok && SceneManager._scene &&
                (typeof SceneManager.isCurrentSceneStarted === 'function'
                    ? SceneManager.isCurrentSceneStarted()
                    : (typeof SceneManager._scene.isStarted === 'function' && SceneManager._scene.isStarted()))) {
                flush();
            }
            return ok;
        };
    }
    window.__hrpgFlushMapVisuals = flush;
    var snap = Bitmap.snap;
    Bitmap.snap = function(stage) {
        if (stage && stage === SceneManager._scene) flush();
        return snap.apply(this, arguments);
    };
    Bitmap.snap.__hrpgOrigSnap = snap;
    console.log('[logic-fast] map visuals once per drawn frame on');
}

function __hrpgFnv(text) {
    var h = 0x811c9dc5;
    for (var i = 0; i < text.length; i++) {
        h ^= text.charCodeAt(i);
        h = Math.imul(h, 16777619) >>> 0;
    }
    return h;
}

function applyCompiledEvents(GI, skipStock, mzExec, enterPure, exitPure, sync) {
    function src(f) { return f ? String(f).replace(/\s+/g, '') : ''; }
    function srcLet(f) { return f ? String(f).replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '').replace(/\b(?:const|let)\b/g, 'var').replace(/\s+/g, '') : ''; }
    // MV 1.x, MZ, and YEP_CoreEngine command111 (whitespace-free source hashed; it is 2.6 KB).
    var STOCK_111 = [1616495891, 467636640, 240403153, 4294665047];
    var yep111 = typeof Yanfly !== 'undefined' && Yanfly.Core && Yanfly.Core.Game_Interpreter_command111 &&
        __hrpgFnv(srcLet(GI.command111)) === 519637007 &&
        STOCK_111.indexOf(__hrpgFnv(src(Yanfly.Core.Game_Interpreter_command111))) >= 0 &&
        srcLet(Game_Switches.prototype.value) === 'function(switchId){return!!this._data[switchId];}';
    var if111 = skipStock && (STOCK_111.indexOf(__hrpgFnv(src(GI.command111))) >= 0 ||
                              STOCK_111.indexOf(__hrpgFnv(srcLet(GI.command111))) >= 0 ||
                              yep111);
    var else411 = skipStock &&
        srcLet(GI.command411) === 'function(){if(this._branch[this._indent]!==false){this.skipBranch();}returntrue;}';
    var freezeStock = srcLet(GI.checkFreeze) === 'function(){if(this._frameCount!==Graphics.frameCount){this._frameCount=Graphics.frameCount;this._freezeChecker=0;}if(this._freezeChecker++>=100000){returntrue;}else{returnfalse;}}';
    var GP = Game_Party.prototype, GA = Game_Actor.prototype, GIt = Game_Item.prototype;
    var containsStock = !Array.prototype.contains ||
        src(Array.prototype.contains) === 'function(element){returnthis.indexOf(element)>=0;}' ||
        src(Array.prototype.contains) === 'function(element){returnthis.includes(element);}';
    var partyStock = containsStock &&
        srcLet(GP.members) === 'function(){returnthis.inBattle()?this.battleMembers():this.allMembers();}' &&
        (srcLet(GP.allMembers) === 'function(){returnthis._actors.map(function(id){return$gameActors.actor(id);});}' ||
         srcLet(GP.allMembers) === 'function(){returnthis._actors.map(id=>$gameActors.actor(id));}') &&
        (srcLet(GP.battleMembers) === 'function(){returnthis.allMembers().slice(0,this.maxBattleMembers()).filter(function(actor){returnactor.isAppeared();});}' ||
         (srcLet(GP.battleMembers) === 'function(){returnthis.allBattleMembers().filter(actor=>actor.isAppeared());}' &&
          srcLet(GP.allBattleMembers) === 'function(){returnthis.allMembers().slice(0,this.maxBattleMembers());}'));
    var stockEqSrc1 = 'function(){returnthis._equips.map(function(item){returnitem.object();});}';
    var stockEqSrc2 = 'function(){returnthis._equips.map(item=>item.object());}';
    var gaEqSrc = srcLet(GA.equips);
    var equipsStockPlain = containsStock && (gaEqSrc === stockEqSrc1 || gaEqSrc === stockEqSrc2);
    var equipsYepCore = containsStock && !equipsStockPlain &&
        typeof Yanfly === 'object' && Yanfly && Yanfly.Equip &&
        typeof Yanfly.Equip.Game_Actor_equips === 'function' &&
        (srcLet(Yanfly.Equip.Game_Actor_equips) === stockEqSrc1 ||
         srcLet(Yanfly.Equip.Game_Actor_equips) === stockEqSrc2) &&
        gaEqSrc === 'function(){for(vari=0;i<this.currentClass().equipSlots.length;++i){if(this._equips[i]===undefined||this._equips[i]===null){this._equips[i]=newGame_Item();}}returnYanfly.Equip.Game_Actor_equips.call(this);}';
    var equipsStock = equipsStockPlain || equipsYepCore;
    var stockHwSrc1 = 'function(weapon){returnthis.weapons().contains(weapon);}';
    var stockHwSrc2 = 'function(weapon){returnthis.weapons().includes(weapon);}';
    var stockHaSrc1 = 'function(armor){returnthis.armors().contains(armor);}';
    var stockHaSrc2 = 'function(armor){returnthis.armors().includes(armor);}';
    var gaHwSrc = srcLet(GA.hasWeapon);
    var gaHaSrc = srcLet(GA.hasArmor);
    var yepItemCoreBase = typeof Yanfly === 'object' && Yanfly && Yanfly.Item &&
        typeof DataManager.isIndependent === 'function' &&
        srcLet(GA.hasBaseItem) === "function(baseItem){if(!DataManager.isIndependent(baseItem))returnfalse;vartype=(DataManager.isWeapon(baseItem))?'weapon':'armor';for(vari=0;i<this.equips().length;++i){varequip=this.equips()[i];if(!equip)continue;if(!equip.baseItemId)continue;if(DataManager.isWeapon(equip)&&type==='weapon'){if(equip.baseItemId===baseItem.id)returntrue;}elseif(DataManager.isArmor(equip)&&type==='armor'){if(equip.baseItemId===baseItem.id)returntrue;}}returnfalse;}";
    var weaponYepItem = yepItemCoreBase &&
        typeof Yanfly.Item.Game_Actor_hasWeapon === 'function' &&
        (srcLet(Yanfly.Item.Game_Actor_hasWeapon) === stockHwSrc1 || srcLet(Yanfly.Item.Game_Actor_hasWeapon) === stockHwSrc2) &&
        gaHwSrc === 'function(weapon){if(this.hasBaseItem(weapon))returntrue;returnYanfly.Item.Game_Actor_hasWeapon.call(this,weapon);}';
    var armorYepItem = yepItemCoreBase &&
        typeof Yanfly.Item.Game_Actor_hasArmor === 'function' &&
        (srcLet(Yanfly.Item.Game_Actor_hasArmor) === stockHaSrc1 || srcLet(Yanfly.Item.Game_Actor_hasArmor) === stockHaSrc2) &&
        gaHaSrc === 'function(armor){if(this.hasBaseItem(armor))returntrue;returnYanfly.Item.Game_Actor_hasArmor.call(this,armor);}';
    var weaponStock = equipsStock &&
        (gaHwSrc === stockHwSrc1 || gaHwSrc === stockHwSrc2 || weaponYepItem) &&
        (srcLet(GA.weapons) === 'function(){returnthis.equips().filter(function(item){returnitem&&DataManager.isWeapon(item);});}' ||
         srcLet(GA.weapons) === 'function(){returnthis.equips().filter(item=>item&&DataManager.isWeapon(item));}');
    var armorStock = equipsStock &&
        (gaHaSrc === stockHaSrc1 || gaHaSrc === stockHaSrc2 || armorYepItem) &&
        (srcLet(GA.armors) === 'function(){returnthis.equips().filter(function(item){returnitem&&DataManager.isArmor(item);});}' ||
         srcLet(GA.armors) === 'function(){returnthis.equips().filter(item=>item&&DataManager.isArmor(item));}');
    var itemObjStock = srcLet(GIt.object) === 'function(){if(this.isSkill()){return$dataSkills[this._itemId];}elseif(this.isItem()){return$dataItems[this._itemId];}elseif(this.isWeapon()){return$dataWeapons[this._itemId];}elseif(this.isArmor()){return$dataArmors[this._itemId];}else{returnnull;}}' &&
        srcLet(GIt.isWeapon).replace(/"/g, "'") === "function(){returnthis._dataClass==='weapon';}" &&
        srcLet(GIt.isArmor).replace(/"/g, "'") === "function(){returnthis._dataClass==='armor';}" &&
        srcLet(DataManager.isWeapon) === 'function(item){returnitem&&$dataWeapons.contains(item);}' ||
        srcLet(DataManager.isWeapon) === 'function(item){returnitem&&$dataWeapons.includes(item);}';
    var selfStock = srcLet(Game_SelfSwitches.prototype.value) === 'function(key){return!!this._data[key];}';
    var comment108Stock = (srcLet(GI.command108) === 'function(){this._comments=[this._params[0]];while(this.nextEventCode()===408){this._index++;this._comments.push(this.currentCommand().parameters[0]);}returntrue;}' ||
                           srcLet(GI.command108) === 'function(params){this._comments=[params[0]];while(this.nextEventCode()===408){this._index++;this._comments.push(this.currentCommand().parameters[0]);}returntrue;}') &&
        srcLet(GI.nextEventCode) === 'function(){varcommand=this._list[this._index+1];if(command){returncommand.code;}else{return0;}}';
    var sw121Stock = srcLet(GI.command121) === 'function(){for(vari=this._params[0];i<=this._params[1];i++){$gameSwitches.setValue(i,this._params[2]===0);}returntrue;}' ||
                     srcLet(GI.command121) === 'function(params){for(vari=params[0];i<=params[1];i++){$gameSwitches.setValue(i,params[2]===0);}returntrue;}';
    var stock122MV = 'function(){varvalue=0;switch(this._params[3]){case0:value=this._params[4];break;case1:value=$gameVariables.value(this._params[4]);break;case2:value=this._params[5]-this._params[4]+1;for(vari=this._params[0];i<=this._params[1];i++){this.operateVariable(i,this._params[2],this._params[4]+Math.randomInt(value));}returntrue;break;case3:value=this.gameDataOperand(this._params[4],this._params[5],this._params[6]);break;case4:value=eval(this._params[4]);break;}for(vari=this._params[0];i<=this._params[1];i++){this.operateVariable(i,this._params[2],value);}returntrue;}';
    var yep122 = typeof Yanfly !== 'undefined' && Yanfly.Core && Yanfly.Core.Game_Interpreter_command122 &&
        srcLet(GI.command122) === "function(){switch(this._params[3]){case4:varvalue=0;varcode=this._params[4];try{value=eval(code);}catch(e){Yanfly.Util.displayError(e,code,'CONTROLVARIABLESCRIPTERROR');}for(vari=this._params[0];i<=this._params[1];i++){this.operateVariable(i,this._params[2],value);}returntrue;break;}returnYanfly.Core.Game_Interpreter_command122.call(this);}" &&
        srcLet(Yanfly.Core.Game_Interpreter_command122) === stock122MV;
    var var122Stock = (srcLet(GI.command122) === stock122MV ||
                       yep122 ||
                       srcLet(GI.command122) === 'function(params){varstartId=params[0];varendId=params[1];varoperationType=params[2];varoperand=params[3];varvalue=0;varrandomMax=1;switch(operand){case0:value=params[4];break;case1:value=$gameVariables.value(params[4]);break;case2:value=params[4];randomMax=params[5]-params[4]+1;randomMax=Math.max(randomMax,1);break;case3:value=this.gameDataOperand(params[4],params[5],params[6]);break;case4:value=eval(params[4]);break;}for(vari=startId;i<=endId;i++){if(typeofvalue==="number"){varrealValue=value+Math.randomInt(randomMax);this.operateVariable(i,operationType,realValue);}else{this.operateVariable(i,operationType,value);}}returntrue;}') &&
        (srcLet(GI.operateVariable) === 'function(variableId,operationType,value){try{varoldValue=$gameVariables.value(variableId);switch(operationType){case0:$gameVariables.setValue(variableId,oldValue=value);break;case1:$gameVariables.setValue(variableId,oldValue+value);break;case2:$gameVariables.setValue(variableId,oldValue-value);break;case3:$gameVariables.setValue(variableId,oldValue*value);break;case4:$gameVariables.setValue(variableId,oldValue/value);break;case5:$gameVariables.setValue(variableId,oldValue%value);break;}}catch(e){$gameVariables.setValue(variableId,0);}}' ||
         srcLet(GI.operateVariable) === 'function(variableId,operationType,value){try{varoldValue=$gameVariables.value(variableId);switch(operationType){case0:$gameVariables.setValue(variableId,value);break;case1:$gameVariables.setValue(variableId,oldValue+value);break;case2:$gameVariables.setValue(variableId,oldValue-value);break;case3:$gameVariables.setValue(variableId,oldValue*value);break;case4:$gameVariables.setValue(variableId,oldValue/value);break;case5:$gameVariables.setValue(variableId,oldValue%value);break;}}catch(e){$gameVariables.setValue(variableId,0);}}');

    var wait230Stock = (srcLet(GI.command230) === 'function(){this.wait(this._params[0]);returntrue;}' ||
                        srcLet(GI.command230) === 'function(params){this.wait(params[0]);returntrue;}') &&
        srcLet(GI.wait) === 'function(duration){this._waitCount=duration;}';
    var ce117Stock = (srcLet(GI.command117) === 'function(){varcommonEvent=$dataCommonEvents[this._params[0]];if(commonEvent){vareventId=this.isOnCurrentMap()?this._eventId:0;this.setupChild(commonEvent.list,eventId);}returntrue;}' ||
                      srcLet(GI.command117) === 'function(params){varcommonEvent=$dataCommonEvents[params[0]];if(commonEvent){vareventId=this.isOnCurrentMap()?this._eventId:0;this.setupChild(commonEvent.list,eventId);}returntrue;}') &&
        srcLet(GI.isOnCurrentMap) === 'function(){returnthis._mapId===$gameMap.mapId();}';
    var setBattlerStock = sync ? !!sync.setBattlerStock : (GA && srcLet(GA.setBattlerImage) === 'function(battlerName){this._battlerName=battlerName;}');
    var setCharStock = sync ? !!sync.setCharStock : (GA && srcLet(GA.setCharacterImage) === 'function(characterName,characterIndex){this._characterName=characterName;this._characterIndex=characterIndex;}');
    var setFaceStock = sync ? !!sync.setFaceStock : (GA && srcLet(GA.setFaceImage) === 'function(faceName,faceIndex){this._faceName=faceName;this._faceIndex=faceIndex;}');
    var chgImg322Stock = setCharStock && setFaceStock && setBattlerStock &&
        (srcLet(GI.command322) === 'function(){varactor=$gameActors.actor(this._params[0]);if(actor){actor.setCharacterImage(this._params[1],this._params[2]);actor.setFaceImage(this._params[3],this._params[4]);actor.setBattlerImage(this._params[5]);}$gamePlayer.refresh();returntrue;}' ||
         srcLet(GI.command322) === 'function(params){varactor=$gameActors.actor(params[0]);if(actor){actor.setCharacterImage(params[1],params[2]);actor.setFaceImage(params[3],params[4]);actor.setBattlerImage(params[5]);}$gamePlayer.refresh();returntrue;}');
    var reSetBattler = /^\s*\$gameActors\.actor\(\s*0*(\d+)\s*\)\.setBattlerImage\(\s*(['"])([^'"]*)\2\s*\)\s*;?\s*$/;
    var reSetChar = /^\s*\$gameActors\.actor\(\s*0*(\d+)\s*\)\.setCharacterImage\(\s*(['"])([^'"]*)\2\s*,\s*(\d+)\s*\)\s*;?\s*$/;
    var reSetFace = /^\s*\$gameActors\.actor\(\s*0*(\d+)\s*\)\.setFaceImage\(\s*(['"])([^'"]*)\2\s*,\s*(\d+)\s*\)\s*;?\s*$/;
    var rePlayerRefresh = /^\s*\$gamePlayer\.refresh\(\s*\)\s*;?\s*$/;
    var reSetMoveSpeed = /^\s*\$gamePlayer\.setMoveSpeed\(\s*(\d+(?:\.\d+)?)\s*\)\s*;?\s*$/;
    var rePlayerMoving = /^\s*\$gamePlayer\.isMoving\(\s*\)\s*;?\s*$/;
    var rePlayerDashing = /^\s*\$gamePlayer\.isDashing\(\s*\)\s*;?\s*$/;
    var reInputPressed = /^\s*Input\.isPressed\(\s*(['"])([a-zA-Z0-9_]+)\1\s*\)\s*;?\s*$/;
    var reInputTriggered = /^\s*Input\.isTriggered\(\s*(['"])([a-zA-Z0-9_]+)\1\s*\)\s*;?\s*$/;
    var reActorNoWeapons = /^\s*\$gameActors\.actor\(\s*0*(\d+)\s*\)\.weapons\(\)\.length\s*===?\s*0\s*;?\s*$/;
    var reVisRangePure = /^\s*VISRANGE\s+(\S+)\s*$/i;
    var charDirStock = typeof Game_CharacterBase === 'function' &&
        srcLet(Game_CharacterBase.prototype.direction) === 'function(){returnthis._direction;}';
    var charMovingStock = typeof Game_CharacterBase === 'function' &&
        srcLet(Game_CharacterBase.prototype.isMoving) === 'function(){returnthis._realX!==this._x||this._realY!==this._y;}';
    var setMoveSpeedStock = typeof Game_CharacterBase === 'function' &&
        srcLet(Game_CharacterBase.prototype.setMoveSpeed) === 'function(moveSpeed){this._moveSpeed=moveSpeed;}';
    var charDashingStock = typeof Game_Player === 'function' &&
        typeof Game_Player.prototype.isDashing === 'function';

    // Opcodes. Pure ones (< OP_CALL) run back to back.
    var OP_NOP = 0, OP_IF = 1, OP_ELSE = 2, OP_COMMENT = 3, OP_SW = 4, OP_VAR = 5, OP_WAIT = 6, OP_CE = 7, OP_SET_IMG = 8, OP_CHG_IMG = 9, OP_PLAYER_REFRESH = 10, OP_SET_MOVE_SPEED = 11, OP_VISRANGE_NOOP = 12, OP_CALL = 13;
    // Branch condition kinds answered here.
    var C_SWITCH = 1, C_VAR = 2, C_SELF = 3, C_PARTY = 4, C_SKILL = 5, C_WEAPON = 6,
        C_ARMOR = 7, C_STATE = 8, C_BTN = 9, C_ITEM = 10, C_PWEAPON = 11, C_PARMOR = 12,
        C_CHAR_DIR = 13, C_PLAYER_MOVING = 14, C_PLAYER_DASHING = 15,
        C_SCRIPT_BTN_PRESSED = 16, C_SCRIPT_BTN_TRIGGERED = 17, C_ACTOR_NO_WEAPONS = 18;

    function conditionKind(p) {
        switch (p[0]) {
        case 0: return C_SWITCH;
        case 1: return C_VAR;
        case 2: return selfStock ? C_SELF : 0;
        case 4:
            switch (p[2]) {
            case 0: return partyStock ? C_PARTY : 0;
            case 3: return C_SKILL;
            case 4: return weaponStock ? C_WEAPON : 0;
            case 5: return armorStock ? C_ARMOR : 0;
            case 6: return C_STATE;
            }
            return 0;
        case 6: return charDirStock ? C_CHAR_DIR : 0;
        case 8: return C_ITEM;
        case 9: return C_PWEAPON;
        case 10: return C_PARMOR;
        case 11: return C_BTN;
        case 12:
            if (typeof p[1] === 'string') {
                if (charMovingStock && rePlayerMoving.test(p[1])) return C_PLAYER_MOVING;
                if (charDashingStock && rePlayerDashing.test(p[1])) return C_PLAYER_DASHING;
                var bm;
                if ((bm = reInputPressed.exec(p[1]))) { p.__hrpgBtn = bm[2]; return C_SCRIPT_BTN_PRESSED; }
                if ((bm = reInputTriggered.exec(p[1]))) { p.__hrpgBtn = bm[2]; return C_SCRIPT_BTN_TRIGGERED; }
                if (weaponStock && (bm = reActorNoWeapons.exec(p[1]))) { p.__hrpgActorId = +bm[1]; return C_ACTOR_NO_WEAPONS; }
            }
            return 0;
        }
        return 0;
    }

    var PROG = typeof Symbol === 'function' ? Symbol('hrpgProg') : '__hrpgProg';
    var names = [];
    function methodName(code) {
        var name = names[code];
        if (name === undefined) {
            name = Object.keys({['command' + code]: 0})[0];
            names[code] = name;
        }
        return name;
    }

    // Both native steppers stop before an unknown opcode. Leave untaken
    // blocks untouched until the interpreter reaches their first command.
    var OP_DEFER = 255;
    function compile(list) {
        var n = list.length;
        var ops = new Uint8Array(n), kinds = new Uint8Array(n), skip = new Int32Array(n);
        var argI32 = (typeof window !== 'undefined' && typeof window.__hrpgStepProg === 'function')
            ? new Int32Array(n * 6) : null;
        var prog = { list: list, n: n, cmds: list.slice(), ops: ops, kinds: kinds, skip: skip, argI32: argI32, imgArgs: null, ceMemo: null, segMemo: null };
        if (n >= 768) {
            // Only command codes and indentations are needed to determine
            // branch destinations. Classify scripts and pack native arguments
            // in blocks of eight as needed, including after native jumps.
            ops.fill(OP_DEFER);
            skip.fill(-1);
            var pending = -1;
            for (var i = 0; i < n; i++) {
                var c = list[i];
                while (pending >= 0 && !(c.indent > list[pending].indent)) {
                    var prev = skip[pending];
                    skip[pending] = i - 1;
                    pending = prev;
                }
                if (c.code === 111 || c.code === 411) {
                    skip[i] = pending;
                    pending = i;
                }
            }
            while (pending >= 0) {
                var next = skip[pending];
                skip[pending] = -1;
                pending = next;
            }
        } else {
            packRange(prog, 0, n, false);
        }
        try {
            Object.defineProperty(list, PROG, { value: prog, writable: true, configurable: true });
        } catch (e) {}
        return prog;
    }

    function packBlock(prog, index) {
        var start = index & ~7;
        packRange(prog, start, Math.min(prog.n, start + 8), true);
    }

    function packRange(prog, start, end, indexed) {
        var list = prog.cmds, n = prog.n, ops = prog.ops, kinds = prog.kinds;
        var argI32 = prog.argI32, skip = prog.skip;
        var mswC = argI32 && sync ? sync.metaSw() : null;
        var mvrC = argI32 && sync ? sync.metaVar() : null;
        var imgArgs = prog.imgArgs;
        // Use pending skip entries as a stack, ending each branch at the
        // first command at the same or a shallower indent. This avoids
        // rescanning deeply nested lists for every enclosing condition.
        var pending = -1;
        for (var i = start; i < end; i++) {
            var c = list[i], code = c.code;
            while (pending >= 0 && !(c.indent > list[pending].indent)) {
                var prev = skip[pending];
                skip[pending] = i - 1;
                pending = prev;
            }
            if (!indexed) skip[i] = -1;
            if (code === 111 && if111) {
                var kind = conditionKind(c.parameters);
                if (kind) { ops[i] = OP_IF; kinds[i] = kind; }
                else ops[i] = OP_CALL;
            } else if (code === 411 && else411) {
                ops[i] = OP_ELSE;
            } else if (code === 108 && comment108Stock) {
                ops[i] = OP_COMMENT;
            } else if (code === 121 && sw121Stock) {
                ops[i] = OP_SW;
            } else if (code === 122 && var122Stock && (c.parameters[3] === 0 || c.parameters[3] === 1 || c.parameters[3] === 3)) {
                ops[i] = OP_VAR;
            } else if (code === 230 && wait230Stock) {
                ops[i] = OP_WAIT;
            } else if (code === 117 && ce117Stock) {
                ops[i] = OP_CE;
            } else if (code === 322 && chgImg322Stock) {
                ops[i] = OP_CHG_IMG;
            } else if (code === 355 && (i + 1 >= n || list[i + 1].code !== 655) && typeof c.parameters[0] === 'string') {
                var line = c.parameters[0], m;
                if (setBattlerStock && (m = reSetBattler.exec(line))) {
                    ops[i] = OP_SET_IMG; kinds[i] = 1;
                    if (!imgArgs) imgArgs = {};
                    imgArgs[i] = [+m[1], m[3], 0];
                } else if (setCharStock && (m = reSetChar.exec(line))) {
                    ops[i] = OP_SET_IMG; kinds[i] = 2;
                    if (!imgArgs) imgArgs = {};
                    imgArgs[i] = [+m[1], m[3], +m[4]];
                } else if (setFaceStock && (m = reSetFace.exec(line))) {
                    ops[i] = OP_SET_IMG; kinds[i] = 3;
                    if (!imgArgs) imgArgs = {};
                    imgArgs[i] = [+m[1], m[3], +m[4]];
                } else if (rePlayerRefresh.test(line)) {
                    ops[i] = OP_PLAYER_REFRESH;
                } else if (setMoveSpeedStock && (m = reSetMoveSpeed.exec(line))) {
                    ops[i] = OP_SET_MOVE_SPEED;
                    if (!imgArgs) imgArgs = {};
                    imgArgs[i] = +m[1];
                } else {
                    ops[i] = OP_CALL;
                }
            } else if (code === 356 && typeof c.parameters[0] === 'string' && (m = reVisRangePure.exec(c.parameters[0]))) {
                ops[i] = OP_VISRANGE_NOOP;
                if (!imgArgs) imgArgs = {};
                imgArgs[i] = m[1];
            } else if (typeof GI[methodName(code)] !== 'function') {
                ops[i] = OP_NOP;   // no method: stock only steps past it
            } else {
                ops[i] = OP_CALL;
            }
            if (indexed) {
                if (ops[i] !== OP_IF && ops[i] !== OP_ELSE) skip[i] = -1;
                else if (skip[i] < 0) ops[i] = OP_CALL;
            } else if (ops[i] === OP_IF || ops[i] === OP_ELSE) {
                skip[i] = pending;
                pending = i;
            }
            if (argI32) {
                var ao = i * 6, cp = c.parameters, opi = ops[i];
                argI32[ao] = c.indent | 0;
                if (opi === OP_IF) {
                    var ki = kinds[i];
                    if (ki === C_SWITCH) {
                        argI32[ao + 1] = cp[1] | 0;
                        argI32[ao + 2] = cp[2] | 0;
                    } else if (ki === C_VAR && (cp[2] === 0 || cp[2] === 1) && (cp[3] | 0) === cp[3]) {
                        argI32[ao + 1] = cp[1] | 0;
                        argI32[ao + 2] = cp[2] | 0;
                        argI32[ao + 3] = cp[3] | 0;
                        argI32[ao + 4] = cp[4] | 0;
                    } else if (ki === C_VAR) {
                        argI32[ao + 4] = -1; // non-int32 rhs: let JS evaluate
                    }
                } else if (opi === OP_SW) {
                    var s0 = cp[0] | 0, s1 = cp[1] | 0, sSafe = (s0 >= 0 && s1 >= s0 && (s1 - s0) <= 64) ? 1 : 0;
                    if (sSafe && mswC) {
                        for (var si = s0; si <= s1; si++) { if (mswC[si]) { sSafe = 0; break; } }
                    }
                    argI32[ao + 1] = s0;
                    argI32[ao + 2] = s1;
                    argI32[ao + 3] = cp[2] === 0 ? 1 : 0;
                    argI32[ao + 4] = sSafe;
                } else if (opi === OP_VAR) {
                    var v0 = cp[0] | 0, v1 = cp[1] | 0;
                    var vSafe = ((cp[3] === 0 || cp[3] === 1) && v0 >= 0 && v1 >= v0 && (v1 - v0) <= 32 && (cp[4] | 0) === cp[4]);
                    if (vSafe && mvrC) {
                        for (var vi = v0; vi <= v1; vi++) { if (mvrC[vi]) { vSafe = false; break; } }
                        if (vSafe && cp[3] === 1 && mvrC[cp[4] | 0]) vSafe = false;
                    }
                    argI32[ao + 1] = v0;
                    argI32[ao + 2] = v1;
                    argI32[ao + 3] = cp[2] | 0;
                    argI32[ao + 4] = vSafe ? (cp[3] | 0) : -1;
                    argI32[ao + 5] = cp[4] | 0;
                } else if (opi === OP_COMMENT) {
                    var cj = i + 1;
                    while (cj < n && list[cj] && list[cj].code === 408) cj++;
                    argI32[ao + 1] = cj;
                } else if (opi === OP_WAIT) {
                    argI32[ao + 1] = cp[0] | 0;
                }
            }
        }
        // Unclosed branches must still go through the game's own handlers.
        while (pending >= 0) {
            var next = skip[pending];
            ops[pending] = OP_CALL;
            if (argI32) argI32.fill(0, pending * 6 + 1, pending * 6 + 6);
            skip[pending] = -1;
            pending = next;
        }
        prog.imgArgs = imgArgs;
    }

    function progFor(list) {
        var prog = list[PROG];
        if (prog === undefined || prog.n !== list.length) prog = compile(list);
        return prog;
    }

    function partyHas(actorId, actor) {
        var party = $gameParty, ids = party._actors, k = ids.indexOf(actorId);
        if (k < 0) return false;
        if (!party.inBattle()) return true;
        return k < party.maxBattleMembers() && actor.isAppeared();
    }

    var stockItemObjFn = itemObjStock ? GIt.object : null;
    function hasEquip(actor, item, isKind, cls, table) {
        if (!item) return false;
        var equips = actor._equips;
        var checkIndep = ((cls === 'weapon' && weaponYepItem) || (cls === 'armor' && armorYepItem)) &&
            DataManager.isIndependent(item);
        if (stockItemObjFn && GIt.object === stockItemObjFn) {
            for (var i = 0; i < equips.length; i++) {
                var eq = equips[i];
                if (!eq || eq._dataClass !== cls) continue;
                var obj0 = table[eq._itemId];
                if (obj0 && (obj0 === item || (checkIndep && obj0.baseItemId === item.id))) return true;
            }
            return false;
        }
        for (var k = 0; k < equips.length; k++) {
            var slot = equips[k];
            if (!slot) continue;
            var obj = slot.object();
            if (obj && (obj === item || (checkIndep && obj.baseItemId === item.id)) && isKind.call(DataManager, obj)) return true;
        }
        return false;
    }

    var actorStock = typeof Game_Actors === 'function' &&
        srcLet(Game_Actors.prototype.actor) === 'function(actorId){if($dataActors[actorId]){if(!this._data[actorId]){this._data[actorId]=newGame_Actor(actorId);}returnthis._data[actorId];}returnnull;}';
    var stockActorFn = actorStock ? Game_Actors.prototype.actor : null;

    var FLm = (typeof window !== 'undefined' ? window : globalThis).__hrpgFlags || ((typeof window !== 'undefined' ? window : globalThis).__hrpgFlags = {});
    var pureMemoStats = { hits: 0, records: 0, ceInline: 0, nativeSteps: 0 };
    (typeof window !== 'undefined' ? window : globalThis).__hrpgPureMemoStats = function() { return pureMemoStats; };

    // Scratch trace buffers for pure parallel interpreter memoization.
    var tActive = false, tPure = false, tUsesActor = false, tVisImg = null;
    var tSwIds = [], tSwVals = [], tVarIds = [], tVarVals = [], tSsKeys = [], tSsVals = [], tBtnKeys = [], tCharDeps = [];
    function isVisRangePureNoop(img) {
        if (typeof Galv === 'undefined' || !Galv || !Galv.VR) return false;
        if (typeof $gameSystem === 'undefined' || !$gameSystem || $gameSystem.galvVis !== img) return false;
        if (typeof SceneManager === 'undefined' || !SceneManager._scene) return false;
        var sp = SceneManager._scene._spriteset;
        return !!(sp && sp._galvVisRange);
    }
    var btnInputStock = typeof Input !== 'undefined' && typeof Input._currentState === 'object' &&
        srcLet(Input.isPressed) === "function(keyName){if(this._isEscapeCompatible(keyName)&&this.isPressed('escape')){returntrue;}else{return!!this._currentState[keyName];}}";
    function recBtn(key) {
        if (!tActive || !tPure) return;
        if (!btnInputStock || key === 'cancel' || key === 'menu' || key === 'escape') { tPure = false; return; }
        for (var k = 0; k < tBtnKeys.length; k++) { if (tBtnKeys[k] === key) return; }
        if (tBtnKeys.length >= 16) { tPure = false; return; }
        tBtnKeys.push(key);
    }
    function recChar(ch, prop, val) {
        if (!tActive || !tPure || !ch) return;
        for (var k = 0; k < tCharDeps.length; k += 3) {
            if (tCharDeps[k] === ch && tCharDeps[k + 1] === prop) return;
        }
        if (tCharDeps.length >= 64) { tPure = false; return; }
        tCharDeps.push(ch, prop, val);
    }
    function recSw(id, val) {
        if (!tActive || !tPure) return;
        var msw = sync ? sync.metaSw() : null;
        if (msw && msw[id]) { tPure = false; return; }
        for (var k = 0; k < tSwIds.length; k++) { if (tSwIds[k] === id) return; }
        if (tSwIds.length >= 384) { tPure = false; return; }
        tSwIds.push(id); tSwVals.push(val);
    }
    function recVar(id, val) {
        if (!tActive || !tPure) return;
        var mvr = sync ? sync.metaVar() : null;
        if (mvr && mvr[id]) { tPure = false; return; }
        if (typeof val === 'object' && val !== null) { tPure = false; return; }
        for (var k = 0; k < tVarIds.length; k++) { if (tVarIds[k] === id) return; }
        if (tVarIds.length >= 128) { tPure = false; return; }
        tVarIds.push(id); tVarVals.push(val);
    }
    function recSs(key, val) {
        if (!tActive || !tPure) return;
        for (var k = 0; k < tSsKeys.length; k++) { if (tSsKeys[k] === key) return; }
        if (tSsKeys.length >= 16) { tPure = false; return; }
        tSsKeys.push(key); tSsVals.push(val);
    }

    var nativeCheckMemo = (typeof window !== 'undefined' && typeof window.__hrpgCheckMemo === 'function')
        ? window.__hrpgCheckMemo : null;
    var nativeCheckMemoShadow = (typeof window !== 'undefined' && typeof window.__hrpgCheckMemoShadow === 'function' && sync && sync.syncShadows)
        ? window.__hrpgCheckMemoShadow : null;
    var nativeStepProg = (typeof window !== 'undefined' && typeof window.__hrpgStepProg === 'function')
        ? window.__hrpgStepProg : null;
    var nativeStepProgShadow = (typeof window !== 'undefined' && typeof window.__hrpgStepProgShadow === 'function' && sync && sync.syncShadows)
        ? window.__hrpgStepProgShadow : null;
    var nativeStepOut = (nativeStepProg || nativeStepProgShadow) ? new Int32Array(4) : null;

    function packMemoI32(swIds, swVals, varIds, varVals) {
        if (!nativeCheckMemoShadow && !nativeCheckMemo) return null;
        var ns = swIds.length, nv = varIds.length;
        var minCnt = nativeCheckMemoShadow ? 1 : 4;
        if (ns + nv < minCnt) return null;
        for (var k = 0; k < nv; k++) {
            var vv = varVals[k];
            if (typeof vv !== 'number' || (vv | 0) !== vv) return null;
        }
        var out = new Int32Array(2 + ns * 2 + nv * 2);
        var pos = 0;
        out[pos++] = ns;
        for (var i = 0; i < ns; i++) {
            out[pos++] = swIds[i] | 0;
            out[pos++] = swVals[i] ? 1 : 0;
        }
        out[pos++] = nv;
        for (var j = 0; j < nv; j++) {
            out[pos++] = varIds[j] | 0;
            out[pos++] = varVals[j] | 0;
        }
        return out;
    }

    function memoValid(m, list) {
        if (!m || FLm.noPureMemo || m.list !== list || m.n !== list.length) return false;
        var swData = $gameSwitches._data, varData = $gameVariables._data, ssData = $gameSelfSwitches._data;
        if (m.swData !== swData || m.varData !== varData || m.ssData !== ssData) return false;
        if (m.usesActor && (!sync || m.actorEpoch !== sync.actorEpoch || m.inBattle !== $gameParty.inBattle())) return false;
        if (m.visImg && !isVisRangePureNoop(m.visImg)) return false;
        var ids, vals, k;
        if (m.packedI32 && nativeCheckMemoShadow) {
            sync.syncShadows();
            if (!nativeCheckMemoShadow(m.packedI32, sync.getSwShadow(), sync.getVarShadow(), sync.getVarTag())) return false;
        } else if (m.packedI32 && nativeCheckMemo) {
            if (!nativeCheckMemo(m.packedI32, swData, varData)) return false;
        } else {
            ids = m.swIds; vals = m.swVals;
            for (k = 0; k < ids.length; k++) if (!!swData[ids[k]] !== vals[k]) return false;
            ids = m.varIds; vals = m.varVals;
            for (k = 0; k < ids.length; k++) if ((varData[ids[k]] || 0) !== vals[k]) return false;
        }
        ids = m.ssKeys; vals = m.ssVals;
        for (k = 0; k < ids.length; k++) if (!!ssData[ids[k]] !== vals[k]) return false;
        if (m.btnKeys && m.btnKeys.length) {
            var cur = Input._currentState;
            for (k = 0; k < m.btnKeys.length; k++) if (cur[m.btnKeys[k]]) return false;
        }
        if (m.charDeps && m.charDeps.length) {
            var cd = m.charDeps;
            for (k = 0; k < cd.length; k += 3) {
                var cch = cd[k], cp = cd[k + 1], cv = cd[k + 2];
                var actual;
                if (cp === 0) actual = cch._x;
                else if (cp === 1) actual = cch._y;
                else if (cp === 2) actual = cch._direction;
                else if (cp === 3) actual = (cch._realX !== cch._x || cch._realY !== cch._y);
                else if (cp === 4) actual = !!cch.isDashing();
                else actual = cch._moveSpeed;
                if (actual !== cv) return false;
            }
        }
        pureMemoStats.hits++;
        return true;
    }

    var interpMemoByObj = typeof WeakMap === 'function' ? new WeakMap() : null;
    var interpSegMemoByObj = typeof WeakMap === 'function' ? new WeakMap() : null;
    if (sync) {
        sync.checkCeMemo = function(list) {
            if (!list) return false;
            var prog = list[PROG];
            return !!(prog && prog.ceMemo && memoValid(prog.ceMemo, list));
        };
        sync.checkEvMemo = function(interp, list) {
            if (!list || !interp) return false;
            var m = interpMemoByObj ? interpMemoByObj.get(interp) : null;
            return !!(m && memoValid(m, list));
        };
    }

    function condition(interp, kind, p, evIdOverride, tmpVars) {
        switch (kind) {
        case C_SWITCH: {
            var sv = $gameSwitches.value(p[1]);
            if (tActive) recSw(p[1], !!sv);
            return sv === (p[2] === 0);
        }
        case C_VAR: {
            var v1;
            if (tmpVars && Object.prototype.hasOwnProperty.call(tmpVars, p[1])) {
                v1 = tmpVars[p[1]];
            } else {
                v1 = $gameVariables.value(p[1]);
                if (tActive) recVar(p[1], v1 || 0);
            }
            var v2;
            if (p[2] === 0) {
                v2 = p[3];
            } else if (tmpVars && Object.prototype.hasOwnProperty.call(tmpVars, p[3])) {
                v2 = tmpVars[p[3]];
            } else {
                v2 = $gameVariables.value(p[3]);
                if (tActive) recVar(p[3], v2 || 0);
            }
            switch (p[4]) {
            case 0: return v1 === v2;
            case 1: return v1 >= v2;
            case 2: return v1 <= v2;
            case 3: return v1 > v2;
            case 4: return v1 < v2;
            case 5: return v1 !== v2;
            }
            return false;
        }
        case C_SELF: {
            var eid = evIdOverride !== undefined ? evIdOverride : interp._eventId;
            if (eid > 0) {
                var skey = interp._mapId + ',' + eid + ',' + p[1];
                var ssv = !!$gameSelfSwitches._data[skey];
                if (tActive) recSs(skey, ssv);
                return ssv === (p[2] === 0);
            }
            return false;
        }
        case C_BTN: {
            var bres = false;
            switch (p[2] || 0) {
            case 0: bres = Input.isPressed(p[1]); break;
            case 1: bres = Input.isTriggered(p[1]); break;
            case 2: bres = Input.isRepeated(p[1]); break;
            }
            if (tActive) {
                if (bres) tPure = false;
                else recBtn(p[1]);
            }
            return bres;
        }
        case C_ITEM:
            if (tActive) tUsesActor = true;
            return $gameParty.hasItem($dataItems[p[1]]);
        case C_PWEAPON:
            if (tActive) tUsesActor = true;
            return $gameParty.hasItem($dataWeapons[p[1]], !!p[2]);
        case C_PARMOR:
            if (tActive) tUsesActor = true;
            return $gameParty.hasItem($dataArmors[p[1]], !!p[2]);
        case C_CHAR_DIR: {
            var dch = interp.character(p[1]);
            if (!dch) { if (tActive) tPure = false; return false; }
            var dir = dch._direction;
            if (tActive) recChar(dch, 2, dir);
            return dir === p[2];
        }
        case C_PLAYER_MOVING: {
            var plm = $gamePlayer;
            if (!plm) { if (tActive) tPure = false; return false; }
            var isMv = plm._realX !== plm._x || plm._realY !== plm._y;
            if (tActive) recChar(plm, 3, isMv);
            return isMv;
        }
        case C_PLAYER_DASHING: {
            var pld = $gamePlayer;
            if (!pld) { if (tActive) tPure = false; return false; }
            var isDs = !!pld.isDashing();
            if (tActive) recChar(pld, 4, isDs);
            return isDs;
        }
        case C_SCRIPT_BTN_PRESSED: {
            var sbn = p.__hrpgBtn;
            var sbr = Input.isPressed(sbn);
            if (tActive) {
                if (sbr) tPure = false;
                else recBtn(sbn);
            }
            return sbr;
        }
        case C_SCRIPT_BTN_TRIGGERED: {
            var sbtn = p.__hrpgBtn;
            var sbtr = Input.isTriggered(sbtn);
            if (tActive) {
                if (sbtr) tPure = false;
                else recBtn(sbtn);
            }
            return sbtr;
        }
        case C_ACTOR_NO_WEAPONS: {
            if (tActive) tUsesActor = true;
            var nawId = p.__hrpgActorId;
            var nawActor = (actorStock && $gameActors.actor === stockActorFn)
                ? ($gameActors._data[nawId] || $gameActors.actor(nawId))
                : $gameActors.actor(nawId);
            if (!nawActor) return true;
            var nawEq = nawActor._equips;
            if (!nawEq) return true;
            for (var nwi = 0, nwl = nawEq.length; nwi < nwl; nwi++) {
                var nws = nawEq[nwi];
                if (nws && nws._itemId > 0 && nws._dataClass === 'weapon') return false;
            }
            return true;
        }
        }
        if (tActive) tUsesActor = true;
        var actor = (actorStock && $gameActors.actor === stockActorFn)
            ? ($gameActors._data[p[1]] || $gameActors.actor(p[1]))
            : $gameActors.actor(p[1]);
        if (!actor) return false;
        switch (kind) {
        case C_PARTY: return partyHas(p[1], actor);
        case C_SKILL: return actor.hasSkill(p[3]);
        case C_WEAPON: return hasEquip(actor, $dataWeapons[p[3]], DataManager.isWeapon, 'weapon', $dataWeapons);
        case C_ARMOR: return hasEquip(actor, $dataArmors[p[3]], DataManager.isArmor, 'armor', $dataArmors);
        case C_STATE: return actor.isStateAffected(p[3]);
        }
        return false;
    }

    function isSetImgNoop(kind, arg) {
        var actor = (actorStock && $gameActors.actor === stockActorFn)
            ? ($gameActors._data[arg[0]] || $gameActors.actor(arg[0]))
            : $gameActors.actor(arg[0]);
        if (!actor) return true;
        if (kind === 1) return actor._battlerName === arg[1];
        if (kind === 2) return actor._characterName === arg[1] && actor._characterIndex === arg[2];
        if (kind === 3) return actor._faceName === arg[1] && actor._faceIndex === arg[2];
        return false;
    }

    function applySetImg(kind, arg) {
        var actor = (actorStock && $gameActors.actor === stockActorFn)
            ? ($gameActors._data[arg[0]] || $gameActors.actor(arg[0]))
            : $gameActors.actor(arg[0]);
        if (!actor) return;
        if (kind === 1) actor.setBattlerImage(arg[1]);
        else if (kind === 2) actor.setCharacterImage(arg[1], arg[2]);
        else if (kind === 3) actor.setFaceImage(arg[1], arg[2]);
    }

    // Synchronously run a stock command117 child Common Event only if its entire
    // taken path has ZERO net side effects. Supports speculative constant/var
    // OP_VAR arithmetic (e.g. Party_Check resetting a counter to 0 and adding
    // back to the same value): commits nothing if every modified variable ends
    // equal to its starting value, otherwise aborts with zero state mutated so
    // the caller falls back to stock this.setupChild(childList, childEventId).
    function tryRunChildPure(interp, childList, childEventId, depth, parentTmpVars) {
        if (!childList || depth > 6) return false;
        var cprog = progFor(childList);
        var cops = cprog.ops, ckinds = cprog.kinds, cskips = cprog.skip, ccmds = cprog.cmds, cn = cprog.n, cimg = cprog.imgArgs;
        var cbranch = {}, ci = 0;
        var swData = $gameSwitches._data, varData = $gameVariables._data;
        var msw = sync ? sync.metaSw() : null;
        var mvr = sync ? sync.metaVar() : null;
        var tmpVars = parentTmpVars || null;
        var ownedTmp = !parentTmpVars;
        while (ci < cn) {
            var cc = childList[ci];
            if (cc !== ccmds[ci]) { cprog = compile(childList); cops = cprog.ops; ckinds = cprog.kinds; cskips = cprog.skip; ccmds = cprog.cmds; cn = cprog.n; cimg = cprog.imgArgs; continue; }
            if (cops[ci] === OP_DEFER) { packBlock(cprog, ci); cimg = cprog.imgArgs; }
            var cop = cops[ci];
            if (cop === OP_IF) {
                var cres = condition(interp, ckinds[ci], cc.parameters, childEventId, tmpVars);
                cbranch[cc.indent] = cres;
                ci = cres === false ? cskips[ci] + 1 : ci + 1;
            } else if (cop === OP_ELSE) {
                ci = cbranch[cc.indent] !== false ? cskips[ci] + 1 : ci + 1;
            } else if (cop === OP_NOP) {
                ci++;
            } else if (cop === OP_COMMENT) {
                while (ci + 1 < cn && childList[ci + 1].code === 408) ci++;
                ci++;
            } else if (cop === OP_SW) {
                var cp = cc.parameters, cswVal = cp[2] === 0;
                for (var cs = cp[0]; cs <= cp[1]; cs++) {
                    if ((msw && msw[cs]) || !!swData[cs] !== cswVal) return false;
                    recSw(cs, cswVal);
                }
                ci++;
            } else if (cop === OP_VAR) {
                var vp = cc.parameters;
                // Only handle pure constant (0) or variable (1) operands speculatively.
                if (vp[3] !== 0 && vp[3] !== 1) return false;
                var vop;
                if (vp[3] === 0) {
                    vop = vp[4];
                } else {
                    if (tmpVars && Object.prototype.hasOwnProperty.call(tmpVars, vp[4])) {
                        vop = tmpVars[vp[4]];
                    } else {
                        if (mvr && mvr[vp[4]]) return false;
                        vop = $gameVariables.value(vp[4]);
                        recVar(vp[4], vop || 0);
                    }
                }
                if (!tmpVars) tmpVars = {};
                for (var vid = vp[0]; vid <= vp[1]; vid++) {
                    if (mvr && mvr[vid]) return false;
                    var curV;
                    if (Object.prototype.hasOwnProperty.call(tmpVars, vid)) {
                        curV = tmpVars[vid];
                    } else {
                        curV = varData[vid] || 0;
                        if (typeof curV !== 'number') return false;
                        recVar(vid, curV);
                    }
                    var nextV;
                    switch (vp[2]) {
                    case 0: nextV = vop; break;
                    case 1: nextV = curV + vop; break;
                    case 2: nextV = curV - vop; break;
                    case 3: nextV = curV * vop; break;
                    case 4: if (vop === 0) return false; nextV = curV / vop; break;
                    case 5: if (vop === 0) return false; nextV = curV % vop; break;
                    default: return false;
                    }
                    if (typeof nextV !== 'number' || !isFinite(nextV)) return false;
                    tmpVars[vid] = nextV;
                }
                ci++;
            } else if (cop === OP_SET_IMG) {
                if (!cimg || !isSetImgNoop(ckinds[ci], cimg[ci])) return false;
                tUsesActor = true;
                ci++;
            } else if (cop === OP_CHG_IMG) {
                var cp2 = cc.parameters;
                var ca = (actorStock && $gameActors.actor === stockActorFn) ? ($gameActors._data[cp2[0]] || $gameActors.actor(cp2[0])) : $gameActors.actor(cp2[0]);
                if (ca && (ca._characterName !== cp2[1] || ca._characterIndex !== cp2[2] || ca._faceName !== cp2[3] || ca._faceIndex !== cp2[4] || ca._battlerName !== cp2[5])) return false;
                tUsesActor = true;
                ci++;
            } else if (cop === OP_SET_MOVE_SPEED) {
                var csp = cimg && cimg[ci];
                if (!$gamePlayer || $gamePlayer._moveSpeed !== csp) return false;
                recChar($gamePlayer, 5, csp);
                ci++;
            } else if (cop === OP_VISRANGE_NOOP) {
                var cvimg = cimg && cimg[ci];
                if (!cvimg || !isVisRangePureNoop(cvimg)) return false;
                if (tVisImg && tVisImg !== cvimg) return false;
                tVisImg = cvimg;
                ci++;
            } else if (cop === OP_CE) {
                var sub = $dataCommonEvents[cc.parameters[0]];
                if (sub && sub.list && !tryRunChildPure(interp, sub.list, childEventId, depth + 1, tmpVars)) return false;
                ci++;
            } else {
                return false;
            }
        }
        if (ownedTmp && tmpVars) {
            var keys = Object.keys(tmpVars);
            for (var ki = 0; ki < keys.length; ki++) {
                var kvid = +keys[ki];
                if (tmpVars[kvid] !== (varData[kvid] || 0)) return false;
            }
        }
        pureMemoStats.ceInline++;
        return true;
    }

    var stats = (typeof window !== 'undefined' ? window : globalThis).__hrpgCompiledEvents = { fused: 0, calls: 0 };
    var termStock = srcLet(GI.terminate).replace(/"/g, "'") === "function(){this._list=null;this._comments='';}";
    var stockTermFn = termStock ? GI.terminate : null;
    var smChangingStock0 = typeof SceneManager !== 'undefined' &&
        srcLet(SceneManager.isSceneChanging) === 'function(){returnthis._exiting||!!this._nextScene;}';
    var f_smCh0 = smChangingStock0 ? SceneManager.isSceneChanging : null;

    GI.executeCommand = function() {
        var list = this._list, i = this._index;
        if (!list[i]) {
            this.terminate();
            return true;
        }
        var prog = progFor(list);
        var ops = prog.ops, kinds = prog.kinds, skips = prog.skip, cmds = prog.cmds, n = prog.n, fused = 0, command;
        var startIdx = i;
        var topLevel = !FLm.noPureMemo && !this._childInterpreter && !(this._waitCount > 0) && !this._waitMode && this._depth === 0;
        if (topLevel && sync) {
            var smMap = this._eventId === 0 ? prog.segMemo : (interpSegMemoByObj ? interpSegMemoByObj.get(this) : null);
            var sm = (i === 0 ? (this._eventId === 0 ? prog.ceMemo : (interpMemoByObj ? interpMemoByObj.get(this) : null)) : null) ||
                     (smMap ? smMap[i] : null);
            if (sm && memoValid(sm, list)) {
                if (sm.terminate) {
                    if (termStock && this.terminate === stockTermFn) {
                        this._list = null;
                        this._comments = '';
                    } else {
                        this.terminate();
                    }
                    return true;
                }
                this._index = sm.endIndex;
                this._waitCount = sm.waitCount;
                return true;
            }
        }
        var canTrace = topLevel && (i === 0 || (i > 0 && ops[i - 1] === OP_WAIT));
        var hitWaitDur = -1;
        if (canTrace) {
            tActive = true; tPure = true; tUsesActor = false; tVisImg = null;
            tSwIds.length = 0; tSwVals.length = 0;
            tVarIds.length = 0; tVarVals.length = 0;
            tSsKeys.length = 0; tSsVals.length = 0; tBtnKeys.length = 0; tCharDeps.length = 0;
        } else {
            tActive = false;
        }
        if (enterPure) enterPure();
        // Pure commands back to back.
        while (i < n) {
            command = list[i];
            if (command !== cmds[i]) { prog = compile(list); ops = prog.ops; kinds = prog.kinds; skips = prog.skip; cmds = prog.cmds; n = prog.n; continue; }
            if (ops[i] === OP_DEFER) packBlock(prog, i);
            if ((!tActive || !tPure) && (nativeStepProgShadow || nativeStepProg) && prog.argI32 && list.length === n) {
                var nf = 0;
                if (nativeStepProgShadow) {
                    sync.syncShadows();
                    nf = nativeStepProgShadow(ops, kinds, skips, prog.argI32, i, n,
                        sync.getSwShadow(), sync.getVarShadow(), sync.getVarTag(), this._branch, nativeStepOut);
                } else {
                    nf = nativeStepProg(ops, kinds, skips, prog.argI32, i, n,
                        $gameSwitches._data, $gameVariables._data, this._branch, nativeStepOut);
                }
                if (nf > 0) {
                    pureMemoStats.nativeSteps += nf;
                    i = nativeStepOut[0];
                    fused += nf;
                    if (nativeStepOut[3] >= 0) this._indent = nativeStepOut[3];
                    if (nativeStepOut[1] >= 0) {
                        this._waitCount = nativeStepOut[1];
                        break;
                    }
                    if (i >= n) break;
                    command = list[i];
                    if (command !== cmds[i]) { prog = compile(list); ops = prog.ops; kinds = prog.kinds; skips = prog.skip; cmds = prog.cmds; n = prog.n; continue; }
                    if (ops[i] === OP_DEFER) packBlock(prog, i);
                }
            }
            var op = ops[i];
            if (op >= OP_CALL) { tPure = false; break; }
            var p = command.parameters;
            if (!mzExec) this._params = p;
            this._indent = command.indent;
            if (op === OP_IF) {
                var result = condition(this, kinds[i], p);
                this._branch[command.indent] = result;
                i = result === false ? skips[i] + 1 : i + 1;
            } else if (op === OP_ELSE) {
                i = this._branch[command.indent] !== false ? skips[i] + 1 : i + 1;
            } else if (op === OP_COMMENT) {
                var comments = [p[0]];
                while (i + 1 < n && list[i + 1].code === 408) {
                    i++;
                    comments.push(list[i].parameters[0]);
                }
                this._comments = comments;
                i++;
            } else if (op === OP_SW) {
                var swVal = p[2] === 0;
                var swData = $gameSwitches._data;
                var msw = sync ? sync.metaSw() : null;
                var anyWrite = false;
                for (var s = p[0]; s <= p[1]; s++) {
                    if ((msw && msw[s]) || !!swData[s] !== swVal) {
                        anyWrite = true;
                        $gameSwitches.setValue(s, swVal);
                    } else if (tActive && tPure) {
                        recSw(s, swVal);
                    }
                }
                if (anyWrite) { tPure = false; if (enterPure) enterPure(); }
                i++;
            } else if (op === OP_VAR) {
                var val, varPureSrc = false;
                if (p[3] === 0) {
                    val = p[4];
                    varPureSrc = true;
                } else if (p[3] === 1) {
                    val = $gameVariables.value(p[4]);
                    if (tActive && tPure) recVar(p[4], val || 0);
                    varPureSrc = true;
                } else if (p[3] === 3 && p[4] === 5 && (p[6] === 0 || p[6] === 1 || p[6] === 2)) {
                    var cch = this.character(p[5]);
                    if (cch) {
                        val = p[6] === 0 ? cch._x : (p[6] === 1 ? cch._y : cch._direction);
                        if (tActive && tPure) recChar(cch, p[6], val);
                        varPureSrc = true;
                    } else {
                        val = 0;
                    }
                } else if (p[3] === 3 && (p[4] === 3 || p[4] === 0)) {
                    val = this.gameDataOperand(p[4], p[5], p[6]);
                    if (tActive && tPure) tUsesActor = true;
                    varPureSrc = true;
                } else {
                    val = this.gameDataOperand(p[4], p[5], p[6]);
                }
                if (p[2] === 0 && varPureSrc) {
                    var vData = $gameVariables._data;
                    var mvr = sync ? sync.metaVar() : null;
                    var anyVWrite = false;
                    for (var v = p[0]; v <= p[1]; v++) {
                        if ((mvr && mvr[v]) || vData[v] !== val) {
                            anyVWrite = true;
                            this.operateVariable(v, 0, val);
                        } else if (tActive && tPure) {
                            recVar(v, val);
                        }
                    }
                    if (anyVWrite) { tPure = false; if (enterPure) enterPure(); }
                } else {
                    tPure = false;
                    for (var v2 = p[0]; v2 <= p[1]; v2++) this.operateVariable(v2, p[2], val);
                    if (enterPure) enterPure();
                }
                i++;
            } else if (op === OP_WAIT) {
                if (tActive && tPure && fused > 0) {
                    hitWaitDur = p[0];
                } else {
                    tPure = false;
                }
                this._waitCount = p[0];
                i++;
            } else if (op === OP_SET_IMG) {
                var imgArg = prog.imgArgs && prog.imgArgs[i];
                if (imgArg && isSetImgNoop(kinds[i], imgArg)) {
                    if (tActive) tUsesActor = true;
                } else {
                    tPure = false;
                    if (imgArg) applySetImg(kinds[i], imgArg);
                }
                i++;
            } else if (op === OP_CHG_IMG) {
                var ia = (actorStock && $gameActors.actor === stockActorFn)
                    ? ($gameActors._data[p[0]] || $gameActors.actor(p[0]))
                    : $gameActors.actor(p[0]);
                if (!ia || (ia._characterName === p[1] && ia._characterIndex === p[2] &&
                    ia._faceName === p[3] && ia._faceIndex === p[4] && ia._battlerName === p[5])) {
                    if (tActive) tUsesActor = true;
                } else {
                    tPure = false;
                    ia.setCharacterImage(p[1], p[2]);
                    ia.setFaceImage(p[3], p[4]);
                    ia.setBattlerImage(p[5]);
                    $gamePlayer.refresh();
                }
                i++;
            } else if (op === OP_PLAYER_REFRESH) {
                if (sync && sync.lastPlayerRefreshEpoch === sync.actorEpoch &&
                    sync.lastPlayerObj === $gamePlayer &&
                    $gamePlayer && $gamePlayer.refresh === sync.wrappedPlayerRefresh) {
                    if (tActive) tUsesActor = true;
                } else {
                    tPure = false;
                    $gamePlayer.refresh();
                }
                i++;
            } else if (op === OP_SET_MOVE_SPEED) {
                var spVal = prog.imgArgs && prog.imgArgs[i];
                if ($gamePlayer && $gamePlayer._moveSpeed === spVal) {
                    if (tActive && tPure) recChar($gamePlayer, 5, spVal);
                } else {
                    tPure = false;
                    if ($gamePlayer) $gamePlayer.setMoveSpeed(spVal);
                }
                i++;
            } else if (op === OP_VISRANGE_NOOP) {
                var vimg = prog.imgArgs && prog.imgArgs[i];
                if (vimg && isVisRangePureNoop(vimg)) {
                    if (tActive && tPure) {
                        if (tVisImg && tVisImg !== vimg) tPure = false;
                        else tVisImg = vimg;
                    }
                    i++;
                } else {
                    tPure = false;
                    break;
                }
            } else if (op === OP_CE) {
                var cev = $dataCommonEvents[p[0]];
                if (cev && cev.list) {
                    var ceEvId = this._mapId === $gameMap.mapId() ? this._eventId : 0;
                    if (tActive && tPure && tryRunChildPure(this, cev.list, ceEvId, 1)) {
                        i++;
                    } else {
                        tPure = false;
                        this.setupChild(cev.list, ceEvId);
                        i++;
                        fused++;
                        break;
                    }
                } else {
                    i++;
                }
            } else {
                i++;
            }
            fused++;
            // The checks update() makes between commands must still pass.
            if (this._childInterpreter || this._waitCount > 0 || this._waitMode) break;
        }
        var savePure = tActive && tPure;
        tActive = false;
        if (exitPure) exitPure();
        this._index = i;
        var termNow = fused > 0 && i >= n && termStock && this.terminate === stockTermFn &&
            !this._childInterpreter && !(this._waitCount > 0) && !this._waitMode &&
            (!smChangingStock0 || (SceneManager.isSceneChanging === f_smCh0 && !(SceneManager._exiting || SceneManager._nextScene)));
        if (fused && freezeStock) {
            // Count them toward MV's freeze guard as stock would (it resets per frame).
            if (this._frameCount !== Graphics.frameCount) {
                this._frameCount = Graphics.frameCount;
                this._freezeChecker = 0;
            }
            if (termNow && this._freezeChecker + fused < 100000) {
                this._freezeChecker += fused;
                this._list = null;
                this._comments = '';
            } else {
                this._freezeChecker += fused - 1;
                termNow = false;
            }
        } else if (termNow) {
            this._list = null;
            this._comments = '';
        }
        if (savePure && sync && (termNow || hitWaitDur >= 0)) {
            var swIdsCopy = tSwIds.slice(), swValsCopy = tSwVals.slice();
            var varIdsCopy = tVarIds.slice(), varValsCopy = tVarVals.slice();
            var memo = {
                list: list, n: n,
                swData: $gameSwitches._data, varData: $gameVariables._data, ssData: $gameSelfSwitches._data,
                swIds: swIdsCopy, swVals: swValsCopy,
                varIds: varIdsCopy, varVals: varValsCopy,
                packedI32: packMemoI32(swIdsCopy, swValsCopy, varIdsCopy, varValsCopy),
                ssKeys: tSsKeys.slice(), ssVals: tSsVals.slice(),
                btnKeys: tBtnKeys.length ? tBtnKeys.slice() : null,
                charDeps: tCharDeps.length ? tCharDeps.slice() : null,
                usesActor: tUsesActor,
                actorEpoch: sync.actorEpoch,
                inBattle: tUsesActor ? $gameParty.inBattle() : false,
                visImg: tVisImg,
                terminate: termNow,
                endIndex: i,
                waitCount: hitWaitDur >= 0 ? hitWaitDur : 0
            };
            if (startIdx === 0 && termNow) {
                if (this._eventId === 0) prog.ceMemo = memo;
                else if (interpMemoByObj) interpMemoByObj.set(this, memo);
            } else {
                if (this._eventId === 0) {
                    if (!prog.segMemo) prog.segMemo = {};
                    prog.segMemo[startIdx] = memo;
                } else if (interpSegMemoByObj) {
                    var segObj = interpSegMemoByObj.get(this);
                    if (!segObj) { segObj = {}; interpSegMemoByObj.set(this, segObj); }
                    segObj[startIdx] = memo;
                }
            }
            pureMemoStats.records++;
        }
        stats.fused += fused;
        if (fused) return true;   // back to update(): it checks, then calls us again
        // One command through its own method, exactly as stock executeCommand.
        command = list[i];
        if (sync && command.code === 355) {
            var s355 = command.parameters && command.parameters[0];
            if (typeof s355 === 'string' && /_(?:actors|skills|states|equips|items|weapons|armors)\b/.test(s355))
                sync.actorEpoch++;
        }
        stats.calls++;
        if (!mzExec) this._params = command.parameters;
        this._indent = command.indent;
        var name = methodName(command.code);
        if (typeof this[name] === 'function') {
            if (!(mzExec ? this[name](command.parameters) : this[name]())) return false;
        }
        this._index++;
        return true;
    };

    var giUpdStock = srcLet(GI.update) === 'function(){while(this.isRunning()){if(this.updateChild()||this.updateWait()){break;}if(SceneManager.isSceneChanging()){break;}if(!this.executeCommand()){break;}if(this.checkFreeze()){break;}}}' &&
        srcLet(GI.isRunning) === 'function(){return!!this._list;}' &&
        srcLet(GI.updateChild) === 'function(){if(this._childInterpreter){this._childInterpreter.update();if(this._childInterpreter.isRunning()){returntrue;}else{this._childInterpreter=null;}}returnfalse;}' &&
        srcLet(GI.updateWait) === 'function(){returnthis.updateWaitCount()||this.updateWaitMode();}' &&
        srcLet(GI.updateWaitCount) === 'function(){if(this._waitCount>0){this._waitCount--;returntrue;}returnfalse;}' &&
        freezeStock;
    var smChangingStock = typeof SceneManager !== 'undefined' &&
        srcLet(SceneManager.isSceneChanging) === 'function(){returnthis._exiting||!!this._nextScene;}';
    var uwmSrc = srcLet(GI.updateWaitMode);
    var waitModeEmptyNoop = uwmSrc.indexOf('function(){varwaiting=false;switch(this._waitMode){') === 0 ||
        uwmSrc.indexOf('function(){varcharacter=null;varwaiting=false;switch(this._waitMode){') === 0 ||
        (uwmSrc === "function(){if(this._waitMode==='gab'){returnthis.isGabRunning();}else{returnYanfly.Gab.Game_Interpreter_updateWaitMode.call(this);}}" &&
         typeof Yanfly !== 'undefined' && Yanfly.Gab &&
         srcLet(Yanfly.Gab.Game_Interpreter_updateWaitMode).indexOf('function(){varwaiting=false;switch(this._waitMode){') === 0);
    if (giUpdStock) {
        var f_giUpd = GI.update, f_giRun = GI.isRunning, f_giCh = GI.updateChild,
            f_giW = GI.updateWait, f_giWc = GI.updateWaitCount, f_giWm = GI.updateWaitMode,
            f_giFr = GI.checkFreeze, f_smCh = smChangingStock ? SceneManager.isSceneChanging : null;
        GI.update = function() {
            if (this.isRunning !== f_giRun || this.updateChild !== f_giCh || this.updateWait !== f_giW ||
                this.updateWaitCount !== f_giWc || this.checkFreeze !== f_giFr) {
                return f_giUpd.call(this);
            }
            var fastWm = waitModeEmptyNoop && this.updateWaitMode === f_giWm;
            var fastSm = smChangingStock && SceneManager.isSceneChanging === f_smCh;
            while (this._list) {
                if (this._childInterpreter && this.updateChild()) break;
                if (this._waitCount > 0) {
                    this._waitCount--;
                    break;
                }
                if (fastWm ? (this._waitMode && this.updateWaitMode()) : this.updateWaitMode()) break;
                if (fastSm ? (SceneManager._exiting || SceneManager._nextScene) : SceneManager.isSceneChanging()) break;
                if (!this.executeCommand()) break;
                if (this._frameCount !== Graphics.frameCount) {
                    this._frameCount = Graphics.frameCount;
                    this._freezeChecker = 0;
                }
                if (this._freezeChecker++ >= 100000) break;
            }
        };
    }

    console.log('[logic-fast] compiled event lists on (if=' + if111 + ' else=' + else411 +
        ' party=' + partyStock + ' weapon=' + weaponStock + ' armor=' + armorStock + ' self=' + selfStock +
        ' sw121=' + sw121Stock + ' var122=' + var122Stock + ' wait230=' + wait230Stock +
        ' giUpd=' + giUpdStock + ' wmSkip=' + waitModeEmptyNoop + ')');
}

function applyUniversalRuntimeFast(srcLet, sameFn) {
    // --- Batched MV Tilemap._paintAllTiles ---
    // Stock _paintTiles alternates _lowerBitmap and _upperBitmap per tile and
    // issues 500-1200 individual clearRect + bltImage calls (each binding and
    // unbinding an FBO). Batching all lower tiles+shadows into one native
    // __hrpgDrawBatch call and all upper tiles into a second __hrpgDrawBatch
    // call (with merged strip clears) produces identical pixels in 2 GXM scenes.
    if (typeof Tilemap === 'function' && Tilemap.prototype &&
        typeof Tilemap.prototype._paintAllTiles === 'function' &&
        typeof Tilemap.prototype._paintTiles === 'function' &&
        srcLet(Tilemap.prototype._paintAllTiles) ===
        'function(startX,startY){vartileCols=Math.ceil(this._width/this._tileWidth)+1;vartileRows=Math.ceil(this._height/this._tileHeight)+1;for(vary=0;y<tileRows;y++){for(varx=0;x<tileCols;x++){this._paintTiles(startX,startY,x,y);}}}') {
        var paintTilesSrc = srcLet(Tilemap.prototype._paintTiles);
        if (paintTilesSrc.indexOf('this._lowerBitmap.clearRect(') !== -1 &&
            paintTilesSrc.indexOf('this._upperBitmap.clearRect(') !== -1) {
            var mvShadowCanvas = null;
            function getMvShadowCanvas() {
                if (!mvShadowCanvas) {
                    mvShadowCanvas = document.createElement('canvas');
                    mvShadowCanvas.width = 16;
                    mvShadowCanvas.height = 16;
                    var sctx = mvShadowCanvas.getContext('2d');
                    sctx.fillStyle = 'rgba(0,0,0,0.5)';
                    sctx.fillRect(0, 0, 16, 16);
                }
                return mvShadowCanvas;
            }
            var tileRec = new Float64Array(2048 * 16);
            var tileSrcs = [];
            var tileCnt = 0;
            function pushTileDraw(img, sx, sy, sw, sh, dx, dy, dw, dh) {
                if (!img || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
                if ((tileCnt + 1) * 16 > tileRec.length) {
                    var bigger = new Float64Array(tileRec.length * 2);
                    bigger.set(tileRec);
                    tileRec = bigger;
                }
                var o = tileCnt * 16;
                tileRec[o] = sx; tileRec[o + 1] = sy; tileRec[o + 2] = sw; tileRec[o + 3] = sh;
                tileRec[o + 4] = dx; tileRec[o + 5] = dy; tileRec[o + 6] = dw; tileRec[o + 7] = dh;
                tileRec[o + 8] = 1; tileRec[o + 9] = 0; tileRec[o + 10] = 0; tileRec[o + 11] = 1;
                tileRec[o + 12] = 0; tileRec[o + 13] = 0;
                tileRec[o + 14] = 1; tileRec[o + 15] = 0;
                tileSrcs[tileCnt] = img;
                tileCnt++;
            }
            function flushTileBatch(bmp) {
                if (tileCnt <= 0) return;
                var ctx = bmp && bmp._context;
                if (ctx && typeof ctx.__hrpgDrawBatch === 'function') {
                    ctx.__hrpgDrawBatch(tileSrcs, tileRec, tileCnt);
                    bmp._setDirty();
                } else if (ctx) {
                    for (var i = 0; i < tileCnt; i++) {
                        var o = i * 16;
                        ctx.drawImage(tileSrcs[i], tileRec[o], tileRec[o + 1], tileRec[o + 2], tileRec[o + 3],
                                      tileRec[o + 4], tileRec[o + 5], tileRec[o + 6], tileRec[o + 7]);
                    }
                    bmp._setDirty();
                }
                for (var j = 0; j < tileCnt; j++) tileSrcs[j] = null;
                tileCnt = 0;
            }
            var tileBatchTarget = {
                bltImage: function(source, sx, sy, sw, sh, dx, dy, dw, dh) {
                    if (!source) return;
                    var img = source._image || source._canvas;
                    pushTileDraw(img, sx, sy, sw, sh, dx, dy, dw === undefined ? sw : dw, dh === undefined ? sh : dh);
                },
                blt: function(source, sx, sy, sw, sh, dx, dy, dw, dh) {
                    if (!source) return;
                    var img = source._canvas || source._image;
                    pushTileDraw(img, sx, sy, sw, sh, dx, dy, dw === undefined ? sw : dw, dh === undefined ? sh : dh);
                },
                fillRect: function(dx, dy, w, h, color) {
                    if (color === 'rgba(0,0,0,0.5)') {
                        pushTileDraw(getMvShadowCanvas(), 0, 0, 16, 16, dx, dy, w, h);
                    }
                }
            };
            var tileClearRec = new Int32Array(512 * 4);
            function ensureClearCap(n) {
                if (n * 4 > tileClearRec.length) {
                    var len = tileClearRec.length;
                    while (len < n * 4) len *= 2;
                    var next = new Int32Array(len);
                    next.set(tileClearRec);
                    tileClearRec = next;
                }
            }
            function pushClearRect(cnt, x, y, w, h) {
                ensureClearCap(cnt + 1);
                var o = cnt * 4;
                tileClearRec[o] = x; tileClearRec[o + 1] = y;
                tileClearRec[o + 2] = w; tileClearRec[o + 3] = h;
                return cnt + 1;
            }
            function collectMergedClears(cells, totalCells, tw, th, lw, lh) {
                var n = cells.length;
                if (n === 0) return 0;
                if (n >= totalCells * 2) {
                    return pushClearRect(0, 0, 0, lw, lh);
                }
                var sameX = true, x0 = cells[0];
                for (var i = 2; i < n; i += 2) { if (cells[i] !== x0) { sameX = false; break; } }
                if (sameX && (n / 2) * th >= lh) {
                    return pushClearRect(0, x0, 0, tw, lh);
                }
                var sameY = true, y0 = cells[1];
                for (var j = 3; j < n; j += 2) { if (cells[j] !== y0) { sameY = false; break; } }
                if (sameY && (n / 2) * tw >= lw) {
                    return pushClearRect(0, 0, y0, lw, th);
                }
                var byY = {};
                for (var k = 0; k < n; k += 2) {
                    var cx = cells[k], cy = cells[k + 1];
                    if (!byY[cy]) byY[cy] = [cx];
                    else byY[cy].push(cx);
                }
                var cnt = 0;
                var ys = Object.keys(byY);
                for (var yi = 0; yi < ys.length; yi++) {
                    var ry = +ys[yi];
                    var xs = byY[ry];
                    if (xs.length > 1) xs.sort(function(a, b) { return a - b; });
                    var runX = xs[0], runW = tw;
                    for (var xi = 1; xi < xs.length; xi++) {
                        if (xs[xi] === runX + runW) {
                            runW += tw;
                        } else {
                            cnt = pushClearRect(cnt, runX, ry, runW, th);
                            runX = xs[xi]; runW = tw;
                        }
                    }
                    cnt = pushClearRect(cnt, runX, ry, runW, th);
                }
                return cnt;
            }
            function flushClearAndTileBatch(bmp, clearCnt) {
                var ctx = bmp && bmp._context;
                if (ctx && typeof ctx.__hrpgClearAndDrawBatch === 'function') {
                    if (clearCnt > 0 || tileCnt > 0) {
                        ctx.__hrpgClearAndDrawBatch(tileClearRec, clearCnt, tileSrcs, tileRec, tileCnt);
                        bmp._setDirty();
                    }
                } else {
                    for (var ci = 0; ci < clearCnt; ci++) {
                        var co = ci * 4;
                        bmp.clearRect(tileClearRec[co], tileClearRec[co + 1], tileClearRec[co + 2], tileClearRec[co + 3]);
                    }
                    flushTileBatch(bmp);
                    return;
                }
                for (var j = 0; j < tileCnt; j++) tileSrcs[j] = null;
                tileCnt = 0;
            }
            var tp = Tilemap.prototype;
            var nativeTmOk = typeof window.__hrpgMvPaintAllTiles === 'function' &&
                srcLet(tp._isOverpassPosition) === 'function(mx,my){returnfalse;}' &&
                srcLet(tp._isHigherTile) === 'function(tileId){returnthis.flags[tileId]&0x10;}' &&
                srcLet(tp._isTableTile) === 'function(tileId){returnTilemap.isTileA2(tileId)&&(this.flags[tileId]&0x80);}' &&
                srcLet(tp._readMapData).indexOf('this._mapData[(z*height+y)*width+x]') !== -1 &&
                srcLet(tp._drawTile).indexOf('Tilemap.isAutotile(tileId)') !== -1;
            var stOverpass = tp._isOverpassPosition, stHigher = tp._isHigherTile,
                stTable = tp._isTableTile, stReadMap = tp._readMapData,
                stDrawTile = tp._drawTile, stDrawAuto = tp._drawAutotile,
                stDrawNorm = tp._drawNormalTile, stDrawTable = tp._drawTableEdge,
                stDrawShadow = tp._drawShadow;

            // Direct GPU Tilemap: when _createLayers and _updateLayerPositions are
            // stock, skip allocating _lowerBitmap/_upperBitmap (~5-10 MB VRAM) and
            // render visible tiles straight to the main canvas via C++ batched quads.
            var stockCreateLayersDirect = 'function(){varwidth=this._width;varheight=this._height;varmargin=this._margin;vartileCols=Math.ceil(width/this._tileWidth)+1;vartileRows=Math.ceil(height/this._tileHeight)+1;varlayerWidth=tileCols*this._tileWidth;varlayerHeight=tileRows*this._tileHeight;this._lowerBitmap=newBitmap(layerWidth,layerHeight);this._upperBitmap=newBitmap(layerWidth,layerHeight);this._layerWidth=layerWidth;this._layerHeight=layerHeight;this._lowerLayer=newSprite();this._lowerLayer.move(-margin,-margin,width,height);this._lowerLayer.z=0;this._upperLayer=newSprite();this._upperLayer.move(-margin,-margin,width,height);this._upperLayer.z=4;for(vari=0;i<4;i++){this._lowerLayer.addChild(newSprite(this._lowerBitmap));this._upperLayer.addChild(newSprite(this._upperBitmap));}this.addChild(this._lowerLayer);this.addChild(this._upperLayer);}';
            var createLayersNorm = srcLet(tp._createLayers)
                .replace(/this\._lowerLayer\.name=['"]LowerLayer['"];?/g, '')
                .replace(/this\._upperLayer\.name=['"]UpperLayer['"];?/g, '');
            var stockUpdateLayerPos = srcLet(tp._updateLayerPositions);
            var directTmOk = nativeTmOk && !window.__hrpgNoDirectTilemap && !window.__hrpgNoNativeTilemap &&
                typeof window.__hrpgMvDrawTileLayerDirect === 'function' &&
                createLayersNorm === stockCreateLayersDirect &&
                stockUpdateLayerPos.indexOf('this._lowerLayer.children') !== -1 &&
                stockUpdateLayerPos.indexOf('this._upperLayer.children') !== -1 &&
                stockUpdateLayerPos.indexOf('setFrame(') !== -1;
            var directTmNextId = 1;
            if (directTmOk) {
                var origCreateLayersDirect = tp._createLayers;
                var origUpdateLayerPosDirect = tp._updateLayerPositions;
                var directTmLoggedDraw = false;
                function canDirectTm(tm) {
                    return !window.__hrpgNoDirectTilemap && !window.__hrpgNoNativeTilemap &&
                        sameFn(tm._isOverpassPosition, stOverpass) &&
                        sameFn(tm._isHigherTile, stHigher) &&
                        sameFn(tm._isTableTile, stTable) &&
                        sameFn(tm._readMapData, stReadMap) &&
                        sameFn(tm._drawTile, stDrawTile) &&
                        sameFn(tm._drawAutotile, stDrawAuto) &&
                        sameFn(tm._drawNormalTile, stDrawNorm) &&
                        sameFn(tm._drawTableEdge, stDrawTable) &&
                        sameFn(tm._drawShadow, stDrawShadow);
                }
                function makeDirectLayerRender(tm, layerIdx) {
                    return function(renderer) {
                        if (!tm._hrpgDirectTm) return;
                        if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
                        var real = renderer && renderer.context;
                        var dstCanvas = real && (real.canvas || real.__canvasOwner);
                        if (!dstCanvas) return;
                        var md = tm._mapData;
                        if (!md) return;
                        if (tm._hrpgMdSrc !== md) {
                            tm._hrpgMdSrc = md;
                            tm._hrpgMdI32 = (md instanceof Int32Array) ? md : new Int32Array(md);
                            tm._hrpgDirectDirty = true;
                        }
                        var tw = tm._tileWidth, th = tm._tileHeight;
                        if (!(tw > 0 && th > 0)) return;
                        var m = tm._margin;
                        var ox = Math.floor(tm.origin.x);
                        var oy = Math.floor(tm.origin.y);
                        var startX = Math.floor((ox - m) / tw);
                        var startY = Math.floor((oy - m) / th);
                        var offX = startX * tw - ox + m;
                        var offY = startY * th - oy + m;
                        var wt = (this.transform && this.transform.worldTransform) || this.worldTransform;
                        if (!wt) return;
                        var rRes = renderer.resolution || 1;
                        var ma = wt.a * rRes, mb = wt.b * rRes, mc = wt.c * rRes, mdm = wt.d * rRes;
                        var mtx = (wt.a * offX + wt.c * offY + wt.tx) * rRes;
                        var mty = (wt.b * offX + wt.d * offY + wt.ty) * rRes;
                        if (renderer.roundPixels) {
                            mtx = Math.floor(mtx);
                            mty = Math.floor(mty);
                        }
                        var ok = window.__hrpgMvDrawTileLayerDirect(
                            tm, tm._hrpgTmId, layerIdx, dstCanvas, getMvShadowCanvas(),
                            tm._hrpgMdI32 || md, startX, startY, !!tm._hrpgDirectDirty,
                            ma, mb, mc, mdm, mtx, mty, this.worldAlpha);
                        if (ok) {
                            tm._hrpgDirectDirty = false;
                            if (!directTmLoggedDraw) {
                                directTmLoggedDraw = true;
                                console.log('[direct-tm] first GPU draw active (layer=' + layerIdx + ' start=' + startX + ',' + startY + ')');
                            }
                        }
                    };
                }
                tp._createLayers = function() {
                    if (!canDirectTm(this)) {
                        this._hrpgDirectTm = false;
                        return origCreateLayersDirect.call(this);
                    }
                    var old = [this._lowerLayer, this._upperLayer];
                    for (var i = 0; i < 2; i++) {
                        if (old[i] && old[i].parent === this) this.removeChild(old[i]);
                    }
                    var width = this._width;
                    var height = this._height;
                    var margin = this._margin;
                    var tileCols = Math.ceil(width / this._tileWidth) + 1;
                    var tileRows = Math.ceil(height / this._tileHeight) + 1;
                    this._layerWidth = tileCols * this._tileWidth;
                    this._layerHeight = tileRows * this._tileHeight;
                    this._lowerBitmap = null;
                    this._upperBitmap = null;
                    if (!this._hrpgTmId) this._hrpgTmId = directTmNextId++;
                    this._hrpgDirectTm = true;
                    this._hrpgDirectDirty = true;

                    this._lowerLayer = new Sprite();
                    this._lowerLayer.name = 'Lower Layer';
                    this._lowerLayer.move(-margin, -margin, width, height);
                    this._lowerLayer.z = 0;
                    this._lowerLayer._renderCanvas = makeDirectLayerRender(this, 0);

                    this._upperLayer = new Sprite();
                    this._upperLayer.name = 'Upper Layer';
                    this._upperLayer.move(-margin, -margin, width, height);
                    this._upperLayer.z = 4;
                    this._upperLayer._renderCanvas = makeDirectLayerRender(this, 1);

                    this.addChild(this._lowerLayer);
                    this.addChild(this._upperLayer);
                };
                tp._updateLayerPositions = function(startX, startY) {
                    if (this._hrpgDirectTm) return;
                    return origUpdateLayerPosDirect.call(this, startX, startY);
                };
                console.log('[logic-fast] direct GPU MV tilemap on');
            }

            Tilemap.prototype._paintAllTiles = function(startX, startY) {
                if (this._hrpgDirectTm) {
                    this._hrpgDirectDirty = true;
                    return;
                }
                if (nativeTmOk && !window.__hrpgNoNativeTilemap &&
                    sameFn(this._isOverpassPosition, stOverpass) &&
                    sameFn(this._isHigherTile, stHigher) &&
                    sameFn(this._isTableTile, stTable) &&
                    sameFn(this._readMapData, stReadMap) &&
                    sameFn(this._drawTile, stDrawTile) &&
                    sameFn(this._drawAutotile, stDrawAuto) &&
                    sameFn(this._drawNormalTile, stDrawNorm) &&
                    sameFn(this._drawTableEdge, stDrawTable) &&
                    sameFn(this._drawShadow, stDrawShadow) &&
                    this._lowerBitmap && this._upperBitmap &&
                    this._lowerBitmap._canvas && this._upperBitmap._canvas) {
                    var resetLast = !this._lastTiles || this._lastTiles.length === 0;
                    var md = this._mapData;
                    if (md && this._hrpgMdSrc !== md) {
                        this._hrpgMdSrc = md;
                        this._hrpgMdI32 = (md instanceof Int32Array) ? md : new Int32Array(md);
                    }
                    var mask = window.__hrpgMvPaintAllTiles(
                        this, startX, startY,
                        this._lowerBitmap._canvas, this._upperBitmap._canvas,
                        getMvShadowCanvas(), resetLast, this._hrpgMdI32 || md);
                    if (mask >= 0) {
                        if (resetLast) {
                            if (!this._lastTiles) this._lastTiles = [1];
                            else this._lastTiles[0] = 1;
                        }
                        if (mask & 1) this._lowerBitmap._setDirty();
                        if (mask & 2) this._upperBitmap._setDirty();
                        return;
                    }
                }
                var tileCols = Math.ceil(this._width / this._tileWidth) + 1;
                var tileRows = Math.ceil(this._height / this._tileHeight) + 1;
                var totalCells = tileCols * tileRows;
                var tw = this._tileWidth, th = this._tileHeight;
                var lw = this._layerWidth, lh = this._layerHeight;
                var tableEdgeVirtualId = 10000;
                var lowerBmp = this._lowerBitmap;
                var upperBmp = this._upperBitmap;
                var frameUpd = this._frameUpdated;
                var lowerClear = [];
                var lowerWork = [];
                var upperClear = [];
                var upperWork = [];
                for (var y = 0; y < tileRows; y++) {
                    for (var x = 0; x < tileCols; x++) {
                        var mx = startX + x;
                        var my = startY + y;
                        var dx = (mx * tw).mod(lw);
                        var dy = (my * th).mod(lh);
                        var lx = dx / tw;
                        var ly = dy / th;
                        var tileId0 = this._readMapData(mx, my, 0);
                        var tileId1 = this._readMapData(mx, my, 1);
                        var tileId2 = this._readMapData(mx, my, 2);
                        var tileId3 = this._readMapData(mx, my, 3);
                        var shadowBits = this._readMapData(mx, my, 4);
                        var upperTileId1 = this._readMapData(mx, my - 1, 1);
                        var lowerTiles = [];
                        var upperTiles = [];
                        if (this._isHigherTile(tileId0)) upperTiles.push(tileId0); else lowerTiles.push(tileId0);
                        if (this._isHigherTile(tileId1)) upperTiles.push(tileId1); else lowerTiles.push(tileId1);
                        lowerTiles.push(-shadowBits);
                        if (this._isTableTile(upperTileId1) && !this._isTableTile(tileId1)) {
                            if (!Tilemap.isShadowingTile(tileId0)) lowerTiles.push(tableEdgeVirtualId + upperTileId1);
                        }
                        if (this._isOverpassPosition(mx, my)) {
                            upperTiles.push(tileId2);
                            upperTiles.push(tileId3);
                        } else {
                            if (this._isHigherTile(tileId2)) upperTiles.push(tileId2); else lowerTiles.push(tileId2);
                            if (this._isHigherTile(tileId3)) upperTiles.push(tileId3); else lowerTiles.push(tileId3);
                        }
                        var lastLower = this._readLastTiles(0, lx, ly);
                        if (!lowerTiles.equals(lastLower) || (Tilemap.isTileA1(tileId0) && frameUpd)) {
                            lowerClear.push(dx, dy);
                            lowerWork.push(dx, dy, shadowBits, upperTileId1, lowerTiles);
                            this._writeLastTiles(0, lx, ly, lowerTiles);
                        }
                        var lastUpper = this._readLastTiles(1, lx, ly);
                        if (!upperTiles.equals(lastUpper)) {
                            upperClear.push(dx, dy);
                            upperWork.push(dx, dy, upperTiles);
                            this._writeLastTiles(1, lx, ly, upperTiles);
                        }
                    }
                }
                if (lowerWork.length > 0) {
                    var lowerClearCnt = collectMergedClears(lowerClear, totalCells, tw, th, lw, lh);
                    tileCnt = 0;
                    for (var li = 0; li < lowerWork.length; li += 5) {
                        var ldx = lowerWork[li], ldy = lowerWork[li + 1];
                        var lsh = lowerWork[li + 2], lup = lowerWork[li + 3];
                        var lTiles = lowerWork[li + 4];
                        for (var i = 0; i < lTiles.length; i++) {
                            var lid = lTiles[i];
                            if (lid < 0) this._drawShadow(tileBatchTarget, lsh, ldx, ldy);
                            else if (lid >= tableEdgeVirtualId) this._drawTableEdge(tileBatchTarget, lup, ldx, ldy);
                            else this._drawTile(tileBatchTarget, lid, ldx, ldy);
                        }
                    }
                    flushClearAndTileBatch(lowerBmp, lowerClearCnt);
                }
                if (upperWork.length > 0) {
                    var upperClearCnt = collectMergedClears(upperClear, totalCells, tw, th, lw, lh);
                    tileCnt = 0;
                    for (var ui = 0; ui < upperWork.length; ui += 3) {
                        var udx = upperWork[ui], udy = upperWork[ui + 1];
                        var uTiles = upperWork[ui + 2];
                        for (var j = 0; j < uTiles.length; j++) {
                            this._drawTile(tileBatchTarget, uTiles[j], udx, udy);
                        }
                    }
                    flushClearAndTileBatch(upperBmp, upperClearCnt);
                }
            };
            console.log('[logic-fast] single-pass batched Tilemap._paintAllTiles on' + (nativeTmOk ? ' (native V8)' : ''));
        }
    }

    // --- Fast MV Sprite._executeTint ---
    // Stock _executeTint runs 8 full-canvas software passes (including saturation,
    // lighter, difference x2, lighter, source-atop, and a second full drawImage
    // destination-in) even when tone=[0,0,0,0] (battle flashes like Guard Tackle).
    if (typeof Sprite === 'function' && Sprite.prototype &&
        typeof Sprite.prototype._executeTint === 'function') {
        var origTint = Sprite.prototype._executeTint;
        if (srcLet(origTint).indexOf("context.globalCompositeOperation='copy';context.drawImage(this._bitmap.canvas") !== -1) {
            Sprite.prototype._executeTint = function(x, y, w, h) {
                var context = this._context;
                var tone = this._colorTone;
                var color = this._blendColor;
                // Avoid accessing this._bitmap._canvas getter (which calls
                // Bitmap._createCanvas() and forces a 16 ms GPU readback!).
                var srcCanvas = this._bitmap.__canvas || this._bitmap._image || this._bitmap.canvas;
                if (typeof context.__hrpgTintBlit === 'function' && srcCanvas) {
                    context.__hrpgTintBlit(
                        srcCanvas, x | 0, y | 0, w | 0, h | 0,
                        (color[0] || 0) | 0, (color[1] || 0) | 0, (color[2] || 0) | 0, (color[3] || 0) | 0,
                        (tone[0] || 0) | 0, (tone[1] || 0) | 0, (tone[2] || 0) | 0, (tone[3] || 0) | 0
                    );
                    return;
                }
                context.globalAlpha = 1;
                context.globalCompositeOperation = 'copy';
                context.drawImage(srcCanvas, x, y, w, h, 0, 0, w, h);
                var t0 = tone[0] || 0, t1 = tone[1] || 0, t2 = tone[2] || 0, t3 = tone[3] || 0;
                var anyTone = false;
                if (t3 > 0 && Graphics.canUseSaturationBlend()) {
                    context.globalCompositeOperation = 'saturation';
                    context.fillStyle = 'rgba(255,255,255,' + t3 / 255 + ')';
                    context.fillRect(0, 0, w, h);
                    anyTone = true;
                }
                if (t0 > 0 || t1 > 0 || t2 > 0) {
                    context.globalCompositeOperation = 'lighter';
                    context.fillStyle = Utils.rgbToCssColor(Math.max(0, t0), Math.max(0, t1), Math.max(0, t2));
                    context.fillRect(0, 0, w, h);
                    anyTone = true;
                }
                if ((t0 < 0 || t1 < 0 || t2 < 0) && Graphics.canUseDifferenceBlend()) {
                    context.globalCompositeOperation = 'difference';
                    context.fillStyle = 'white';
                    context.fillRect(0, 0, w, h);
                    context.globalCompositeOperation = 'lighter';
                    context.fillStyle = Utils.rgbToCssColor(Math.max(0, -t0), Math.max(0, -t1), Math.max(0, -t2));
                    context.fillRect(0, 0, w, h);
                    context.globalCompositeOperation = 'difference';
                    context.fillStyle = 'white';
                    context.fillRect(0, 0, w, h);
                    anyTone = true;
                }
                var a3 = Math.max(0, color[3] || 0);
                if (a3 > 0) {
                    context.globalCompositeOperation = 'source-atop';
                    context.fillStyle = Utils.rgbToCssColor(Math.max(0, color[0] || 0), Math.max(0, color[1] || 0), Math.max(0, color[2] || 0));
                    context.globalAlpha = a3 / 255;
                    context.fillRect(0, 0, w, h);
                }
                // source-atop preserves exact source alpha, so destination-in is only
                // needed if tone passes filled transparent pixels.
                if (anyTone) {
                    context.globalCompositeOperation = 'destination-in';
                    context.globalAlpha = 1;
                    context.drawImage(srcCanvas, x, y, w, h, 0, 0, w, h);
                } else {
                    context.globalAlpha = 1;
                }
            };
            console.log('[logic-fast] fast Sprite._executeTint on');
        }
        // Fast 4-element equality short-circuit on Sprite.prototype.setColorTone
        // (avoids Array.prototype.equals overhead when plugins like EventEffects
        // call setColorTone(character.tone()) on every sprite every frame).
        if (typeof Sprite.prototype.setColorTone === 'function' &&
            srcLet(Sprite.prototype.setColorTone) === "function(tone){if(!(toneinstanceofArray)){thrownewError('Argumentmustbeanarray');}if(!this._colorTone.equals(tone)){this._colorTone=tone.clone();this._refresh();}}") {
            Sprite.prototype.setColorTone = function(tone) {
                if (!(tone instanceof Array)) throw new Error('Argument must be an array');
                var ct = this._colorTone;
                if (ct && ct.length === tone.length &&
                    ct[0] === tone[0] && ct[1] === tone[1] &&
                    ct[2] === tone[2] && ct[3] === tone[3]) return;
                this._colorTone = [tone[0], tone[1], tone[2], tone[3]];
                this._refresh();
            };
        }
        // Reuse tinter canvas when unchanged and pad medium/large sprites
        // (>= 32k px, e.g. battle enemies) to >= 512x512 so native tintBlit
        // stays 100% on the GPU (zero PNG readbacks, zero per-frame uploads)
        // while texture.frame still crops to exact (0, 0, w, h).
        if (typeof Sprite.prototype._createTinter === 'function') {
            var origCreateTinter = Sprite.prototype._createTinter;
            if (srcLet(origCreateTinter).indexOf('this._canvas.width=w;this._canvas.height=h;') !== -1) {
                Sprite.prototype._createTinter = function(w, h) {
                    if (!this._canvas) {
                        this._canvas = document.createElement('canvas');
                        this._context = this._canvas.getContext('2d');
                    }
                    var useGpuPad = (w * h >= 32768) && this._context &&
                        typeof this._context.__hrpgTintBlit === 'function';
                    var cw = useGpuPad ? (w < 512 ? 512 : w) : w;
                    var ch = useGpuPad ? (h < 512 ? 512 : h) : h;
                    if (this._canvas.width !== cw || this._canvas.height !== ch) {
                        this._canvas.width = cw;
                        this._canvas.height = ch;
                    }
                    if (!this._tintTexture) {
                        this._tintTexture = new PIXI.BaseTexture(this._canvas);
                    }
                    this._tintTexture.width = cw;
                    this._tintTexture.height = ch;
                    this._tintTexture.scaleMode = this._bitmap.baseTexture.scaleMode;
                };
                console.log('[logic-fast] reuse Sprite._createTinter canvas on (gpuPad>=32k)');
            }
        }
    }

    // --- MV DataManager.loadGlobalInfo cache ---
    // Stock Window_SavefileList calls loadGlobalInfo() 40 times in one frame
    // (20 slots x isThisGameFile + loadSavefileInfo), each doing a full disk
    // read + LZString decompress + JSON.parse + 20 StorageManager.exists stats.
    if (typeof DataManager !== 'undefined' &&
        typeof DataManager.loadGlobalInfo === 'function' &&
        typeof DataManager.saveGlobalInfo === 'function' &&
        !(typeof Utils !== 'undefined' && Utils.RPGMAKER_NAME === 'MZ') &&
        !DataManager.__vitaGlobalInfoCache) {
        DataManager.__vitaGlobalInfoCache = true;
        var origLoadGlobalInfo = DataManager.loadGlobalInfo;
        var origSaveGlobalInfo = DataManager.saveGlobalInfo;
        var cachedGlobalInfo = null;
        var cachedGlobalInfoValid = false;
        function invalidateGlobalInfoCache() {
            cachedGlobalInfo = null;
            cachedGlobalInfoValid = false;
        }
        DataManager.loadGlobalInfo = function() {
            if (!cachedGlobalInfoValid) {
                cachedGlobalInfo = origLoadGlobalInfo.call(this);
                cachedGlobalInfoValid = true;
            }
            if (!Array.isArray(cachedGlobalInfo)) return cachedGlobalInfo;
            return cachedGlobalInfo.slice();
        };
        DataManager.saveGlobalInfo = function(info) {
            invalidateGlobalInfoCache();
            var r = origSaveGlobalInfo.apply(this, arguments);
            invalidateGlobalInfoCache();
            return r;
        };
        if (typeof StorageManager !== 'undefined') {
            if (typeof StorageManager.save === 'function') {
                var origSmSave = StorageManager.save;
                StorageManager.save = function() {
                    invalidateGlobalInfoCache();
                    return origSmSave.apply(this, arguments);
                };
            }
            if (typeof StorageManager.remove === 'function') {
                var origSmRemove = StorageManager.remove;
                StorageManager.remove = function() {
                    invalidateGlobalInfoCache();
                    return origSmRemove.apply(this, arguments);
                };
            }
        }
        console.log('[logic-fast] MV DataManager.loadGlobalInfo cache on');
    }

    // --- MV DataManager.loadMapData 4-map LRU cache ---
    if (typeof DataManager !== 'undefined' && typeof DataManager.loadMapData === 'function' &&
        !DataManager.__vitaMapCache) {
        DataManager.__vitaMapCache = true;
        var origLoadMap = DataManager.loadMapData;
        var origOnLoad = DataManager.onLoad;
        var mvMapCache = new Map();
        var mvPendingMapId = 0;
        DataManager.loadMapData = function(mapId) {
            if (mapId > 0) {
                var cached = mvMapCache.get(mapId);
                if (cached) {
                    mvMapCache.delete(mapId);
                    mvMapCache.set(mapId, cached);
                    window.$dataMap = cached;
                    mvPendingMapId = 0;
                    return;
                }
                mvPendingMapId = mapId;
            } else {
                mvPendingMapId = 0;
            }
            return origLoadMap.apply(this, arguments);
        };
        if (typeof origOnLoad === 'function') {
            DataManager.onLoad = function(object) {
                var r = origOnLoad.apply(this, arguments);
                if (object && object === window.$dataMap && mvPendingMapId > 0) {
                    if (mvMapCache.has(mvPendingMapId)) mvMapCache.delete(mvPendingMapId);
                    mvMapCache.set(mvPendingMapId, object);
                    while (mvMapCache.size > 4) mvMapCache.delete(mvMapCache.keys().next().value);
                    mvPendingMapId = 0;
                }
                return r;
            };
        }
        console.log('[logic-fast] MV DataManager.loadMapData 4-map LRU cache on');
    }

    // --- MV WebAudio SE URL cache (48-entry LRU) ---
    if (typeof WebAudio === 'function' && WebAudio.prototype &&
        typeof WebAudio.prototype._load === 'function' &&
        typeof WebAudio.prototype._onLoad === 'function' &&
        !WebAudio.__vitaSeCache) {
        WebAudio.__vitaSeCache = true;
        var origWaLoad = WebAudio.prototype._load;
        var origWaOnLoad = WebAudio.prototype._onLoad;
        var mvSeCache = new Map();
        WebAudio.prototype._load = function(url) {
            if (typeof url === 'string' && /^audio\/se\//i.test(url)) {
                var cached = mvSeCache.get(url);
                if (cached && cached.buffer) {
                    mvSeCache.delete(url);
                    mvSeCache.set(url, cached);
                    this._buffer = cached.buffer;
                    this._totalTime = cached.totalTime;
                    this._loopStart = cached.loopStart;
                    this._loopLength = cached.loopLength;
                    this._sampleRate = cached.sampleRate;
                    origWaOnLoad.call(this);
                    return;
                }
            }
            return origWaLoad.apply(this, arguments);
        };
        WebAudio.prototype._onLoad = function() {
            var url = this._url;
            if (typeof url === 'string' && /^audio\/se\//i.test(url) &&
                this._buffer && this._totalTime > 0 && this._totalTime <= 8) {
                if (mvSeCache.has(url)) mvSeCache.delete(url);
                mvSeCache.set(url, {
                    buffer: this._buffer,
                    totalTime: this._totalTime,
                    loopStart: this._loopStart || 0,
                    loopLength: this._loopLength || this._totalTime,
                    sampleRate: this._sampleRate || 0
                });
                while (mvSeCache.size > 48) mvSeCache.delete(mvSeCache.keys().next().value);
            }
            return origWaOnLoad.apply(this, arguments);
        };
        console.log('[logic-fast] MV WebAudio SE URL cache on');
    }

    // --- Fast MV Sprite_Animation.updateFrame & update (zero per-frame closures/objects) ---
    if (typeof Sprite_Animation === 'function' && Sprite_Animation.prototype) {
        var sap = Sprite_Animation.prototype;
        if (typeof sap.updateFrame === 'function' &&
            srcLet(sap.updateFrame) === 'function(){if(this._duration>0){varframeIndex=this.currentFrameIndex();this.updateAllCellSprites(this._animation.frames[frameIndex]);this._animation.timings.forEach(function(timing){if(timing.frame===frameIndex){this.processTimingData(timing);}},this);}}') {
            sap.updateFrame = function() {
                if (this._duration > 0) {
                    var frameIndex = this.currentFrameIndex();
                    this.updateAllCellSprites(this._animation.frames[frameIndex]);
                    var timings = this._animation.timings;
                    for (var i = 0, n = timings.length; i < n; i++) {
                        if (timings[i].frame === frameIndex) this.processTimingData(timings[i]);
                    }
                }
            };
        }
        if (typeof sap.update === 'function' &&
            srcLet(sap.update) === 'function(){Sprite.prototype.update.call(this);this.updateMain();this.updateFlash();this.updateScreenFlash();this.updateHiding();Sprite_Animation._checker1={};Sprite_Animation._checker2={};}') {
            var stockSpriteUpdRef = Sprite.prototype.update;
            sap.update = function() {
                if (this._screenFlashSprite && this._screenFlashSprite.update &&
                    this._screenFlashSprite.update !== stockSpriteUpdRef) {
                    this._screenFlashSprite.update();
                }
                var ch = this.children;
                if (ch.length > (this._cellSprites ? this._cellSprites.length + (this._screenFlashSprite ? 1 : 0) : 0)) {
                    Sprite.prototype.update.call(this);
                }
                this.updateMain();
                this.updateFlash();
                this.updateScreenFlash();
                this.updateHiding();
                var c1 = Sprite_Animation._checker1, c2 = Sprite_Animation._checker2;
                if (c1) { for (var k1 in c1) { Sprite_Animation._checker1 = {}; break; } } else Sprite_Animation._checker1 = {};
                if (c2) { for (var k2 in c2) { Sprite_Animation._checker2 = {}; break; } } else Sprite_Animation._checker2 = {};
            };
            console.log('[logic-fast] Sprite_Animation zero-alloc update on');
        }
    }

    // --- O(1) spatial-grid MV & MZ Game_Map event queries & collision ---
    // Stock eventsXy / eventsXyNt allocate a full events() copy + closure +
    // filtered array on every step of every moving event and player, and linear
    // scans over 600-922 events turn A* pathfinding into multi-second stalls.
    // Maintain a per-map flat tile grid keyed by (y * width + x), updated in
    // O(1) on character movement and lazily reconciled at most once per frame.
    if (typeof Game_Map === 'function' && Game_Map.prototype &&
        Game_Map.prototype.events && Game_Map.prototype.events.__hrpgEventsFast) {
        var gmP = Game_Map.prototype;
        var cbP0 = typeof Game_CharacterBase === 'function' ? Game_CharacterBase.prototype : null;
        var posStock = cbP0 && srcLet(cbP0.pos) === 'function(x,y){returnthis._x===x&&this._y===y;}';
        var posNtStock = cbP0 && srcLet(cbP0.posNt) === 'function(x,y){returnthis.pos(x,y)&&!this.isThrough();}' &&
            srcLet(cbP0.isThrough) === 'function(){returnthis._through;}';
        var normPrioStock = cbP0 && srcLet(cbP0.isNormalPriority) === 'function(){returnthis._priorityType===1;}';
        var stPosFn = posStock ? cbP0.pos : null;
        var stPosNtFn = posNtStock ? cbP0.posNt : null;
        var stNormPrioFn = normPrioStock ? cbP0.isNormalPriority : null;
        var geProto0 = typeof Game_Event === 'function' ? Game_Event.prototype : null;
        var gePosInline = posStock && (!geProto0 || geProto0.pos === stPosFn);
        var gePosNtInline = posStock && posNtStock && (!geProto0 || (geProto0.posNt === stPosNtFn && geProto0.pos === stPosFn && geProto0.isThrough === cbP0.isThrough));
        var geNormInline = normPrioStock && (!geProto0 || geProto0.isNormalPriority === stNormPrioFn);

        // Store spatial-grid metadata in WeakMaps so JsonEx.stringify never
        // serializes the sparse grid or circular map refs into save files, and
        // saves created by earlier builds with _hrpgGrid baked in are ignored.
        var gridByMap = new WeakMap();
        var evGridByEv = new WeakMap();

        function gridAdd(gs, ev, k) {
            if (k < 0) {
                gs.oob.push(ev);
                return;
            }
            var g = gs.g, cur = g[k];
            if (cur === undefined || cur === null) {
                g[k] = ev;
            } else if (Array.isArray(cur)) {
                cur.push(ev);
            } else {
                g[k] = [cur, ev];
            }
        }
        function gridRemove(gs, ev, k) {
            if (k < 0) {
                var oob = gs.oob;
                var oi = oob.indexOf(ev);
                if (oi >= 0) { oob[oi] = oob[oob.length - 1]; oob.pop(); }
                return;
            }
            var g = gs.g, cur = g[k];
            if (cur === ev) {
                g[k] = undefined;
            } else if (Array.isArray(cur)) {
                var idx = cur.indexOf(ev);
                if (idx >= 0) {
                    if (cur.length === 2) {
                        g[k] = cur[idx === 0 ? 1 : 0];
                    } else {
                        cur[idx] = cur[cur.length - 1];
                        cur.pop();
                    }
                }
            }
        }
        function gridKey(ev, w, h) {
            var x = ev._x, y = ev._y;
            if (x === (x | 0) && y === (y | 0) && x >= 0 && y >= 0 && x < w && y < h) return y * w + x;
            return -1;
        }
        function gridSyncEv(ev) {
            var es = evGridByEv.get(ev);
            if (!es) return;
            var gs = gridByMap.get(es.gm);
            if (!gs || gs.gen !== es.gen) return;
            var k = gridKey(ev, gs.w, gs.h);
            es.x = ev._x;
            es.y = ev._y;
            var oldK = es.k;
            if (k === oldK) return;
            gridRemove(gs, ev, oldK);
            gridAdd(gs, ev, k);
            es.k = k;
        }
        var gridGenSeq = 1;
        function ensureGrid(gm) {
            var all = gm._events;
            if (!all) return null;
            var dm = typeof $dataMap === 'object' ? $dataMap : null;
            var w = dm ? (dm.width | 0) : (typeof gm.width === 'function' ? (gm.width() | 0) : 0);
            var h = dm ? (dm.height | 0) : (typeof gm.height === 'function' ? (gm.height() | 0) : 0);
            if (!(w > 0 && h > 0) || w * h > 262144) return null;
            var fc = typeof Graphics !== 'undefined' ? (Graphics.frameCount | 0) : -1;
            var n = all.length;
            var gs = gridByMap.get(gm);
            if (gs && gs.w === w && gs.h === h && gs.evs === all) {
                if (gs.tick === fc && gs.len === n) return gs;
                gs.tick = fc;
                gs.len = n;
                // Event indices are normally stable. Read the known record
                // directly to avoid hundreds of WeakMap probes per movement
                // tick. Still detect scripts moving events by writing _x/_y.
                var gen0 = gs.gen, entries = gs.entries;
                if (entries.length !== n) entries.length = n;
                for (var i = 0; i < n; i++) {
                    var ev = all[i];
                    if (!ev) { entries[i] = null; continue; }
                    var es = entries[i];
                    if (es && es.ev === ev && es.x === ev._x && es.y === ev._y) continue;
                    es = evGridByEv.get(ev);
                    var k = gridKey(ev, w, h);
                    if (es && es.gm === gm && es.gen === gen0) {
                        es.x = ev._x;
                        es.y = ev._y;
                        if (es.k !== k) {
                            gridRemove(gs, ev, es.k);
                            gridAdd(gs, ev, k);
                            es.k = k;
                        }
                    } else {
                        es = { gm: gm, gen: gen0, k: k, ev: ev, x: ev._x, y: ev._y };
                        evGridByEv.set(ev, es);
                        gridAdd(gs, ev, k);
                    }
                    entries[i] = es;
                }
                return gs;
            }
            var g = new Array(w * h);
            var gen = ++gridGenSeq;
            gs = { g: g, oob: [], entries: new Array(n), w: w, h: h, evs: all, len: n, tick: fc, gen: gen };
            gridByMap.set(gm, gs);
            for (var j = 0; j < n; j++) {
                var ev2 = all[j];
                if (!ev2) continue;
                var k2 = gridKey(ev2, w, h);
                gs.entries[j] = { gm: gm, gen: gen, k: k2, ev: ev2, x: ev2._x, y: ev2._y };
                evGridByEv.set(ev2, gs.entries[j]);
                gridAdd(gs, ev2, k2);
            }
            return gs;
        }
        if (cbP0) {
            ['setPosition', 'locate', 'moveStraight', 'moveDiagonally', 'jump', 'copyPosition'].forEach(function(m) {
                if (typeof cbP0[m] === 'function') {
                    var orig = cbP0[m];
                    cbP0[m] = function() {
                        var r = orig.apply(this, arguments);
                        if (evGridByEv.has(this)) gridSyncEv(this);
                        return r;
                    };
                }
            });
            if (geProto0 && typeof geProto0.locate === 'function' && geProto0.locate !== cbP0.locate) {
                var origGeLoc = geProto0.locate;
                geProto0.locate = function() {
                    var r = origGeLoc.apply(this, arguments);
                    if (evGridByEv.has(this)) gridSyncEv(this);
                    return r;
                };
            }
        }
        var evXySrc = srcLet(gmP.eventsXy);
        if (evXySrc === 'function(x,y){returnthis.events().filter(function(event){returnevent.pos(x,y);});}' ||
            evXySrc === 'function(x,y){returnthis.events().filter(event=>event.pos(x,y));}') {
            gmP.eventsXy = function(x, y) {
                var out = [];
                if (gePosInline) {
                    var gs = ensureGrid(this);
                    if (gs && x === (x | 0) && y === (y | 0) && x >= 0 && y >= 0 && x < gs.w && y < gs.h) {
                        var b = gs.g[y * gs.w + x];
                        if (b) {
                            if (Array.isArray(b)) {
                                for (var i = 0; i < b.length; i++) {
                                    var e = b[i];
                                    if (e && (e.constructor === Game_Event ? (e._x === x && e._y === y) : e.pos(x, y))) out.push(e);
                                }
                            } else if (b.constructor === Game_Event ? (b._x === x && b._y === y) : b.pos(x, y)) {
                                out.push(b);
                            }
                        }
                        return out;
                    }
                    if (gs) {
                        var oob = gs.oob;
                        for (var oi = 0; oi < oob.length; oi++) {
                            if (oob[oi] && oob[oi].pos(x, y)) out.push(oob[oi]);
                        }
                        return out;
                    }
                }
                var all = this._events;
                for (var j = 0, n = all.length; j < n; j++) {
                    var ev = all[j];
                    if (ev && ev.pos(x, y)) out.push(ev);
                }
                return out;
            };
        }
        var evXyNtSrc = srcLet(gmP.eventsXyNt);
        var evXyNtFast = false;
        if (evXyNtSrc === 'function(x,y){returnthis.events().filter(function(event){returnevent.posNt(x,y);});}' ||
            evXyNtSrc === 'function(x,y){returnthis.events().filter(event=>event.posNt(x,y));}') {
            evXyNtFast = true;
            gmP.eventsXyNt = function(x, y) {
                var out = [];
                if (gePosInline) {
                    var gs = ensureGrid(this);
                    if (gs && x === (x | 0) && y === (y | 0) && x >= 0 && y >= 0 && x < gs.w && y < gs.h) {
                        var b = gs.g[y * gs.w + x];
                        if (b) {
                            if (Array.isArray(b)) {
                                for (var i = 0; i < b.length; i++) {
                                    var e = b[i];
                                    if (e && ((gePosNtInline && e.constructor === Game_Event) ? (e._x === x && e._y === y && !e._through) : e.posNt(x, y))) out.push(e);
                                }
                            } else if ((gePosNtInline && b.constructor === Game_Event) ? (b._x === x && b._y === y && !b._through) : b.posNt(x, y)) {
                                out.push(b);
                            }
                        }
                        return out;
                    }
                    if (gs) {
                        var oob = gs.oob;
                        for (var oi = 0; oi < oob.length; oi++) {
                            if (oob[oi] && oob[oi].posNt(x, y)) out.push(oob[oi]);
                        }
                        return out;
                    }
                }
                var all = this._events;
                for (var j = 0, n = all.length; j < n; j++) {
                    var ev = all[j];
                    if (ev && ev.posNt(x, y)) out.push(ev);
                }
                return out;
            };
        }
        var tileEvSrc = srcLet(gmP.tileEventsXy);
        if (tileEvSrc === 'function(x,y){returnthis.tileEvents.filter(function(event){returnevent.posNt(x,y);});}') {
            gmP.tileEventsXy = function(x, y) {
                var all = this.tileEvents, out = [];
                for (var i = 0, n = all.length; i < n; i++) {
                    var ev = all[i];
                    if (ev && ev.posNt(x, y)) out.push(ev);
                }
                return out;
            };
        } else if (tileEvSrc === 'function(x,y){returnthis._tileEvents.filter(event=>event.posNt(x,y));}') {
            gmP.tileEventsXy = function(x, y) {
                var all = this._tileEvents, out = [];
                for (var i = 0, n = all.length; i < n; i++) {
                    var ev = all[i];
                    if (ev && ev.posNt(x, y)) out.push(ev);
                }
                return out;
            };
        }
        if (evXyNtFast && cbP0) {
            var colSrc = srcLet(cbP0.isCollidedWithEvents);
            if (colSrc === 'function(x,y){varevents=$gameMap.eventsXyNt(x,y);returnevents.some(function(event){returnevent.isNormalPriority();});}' ||
                colSrc === 'function(x,y){varevents=$gameMap.eventsXyNt(x,y);returnevents.some(event=>event.isNormalPriority());}') {
                var fastEventsXyNtFn = gmP.eventsXyNt;
                cbP0.isCollidedWithEvents = function(x, y) {
                    var gm = $gameMap;
                    if (gm.eventsXyNt !== fastEventsXyNtFn) {
                        var evs = gm.eventsXyNt(x, y);
                        for (var k = 0; k < evs.length; k++) if (evs[k].isNormalPriority()) return true;
                        return false;
                    }
                    if (gePosInline) {
                        var gs = ensureGrid(gm);
                        if (gs && x === (x | 0) && y === (y | 0) && x >= 0 && y >= 0 && x < gs.w && y < gs.h) {
                            var b = gs.g[y * gs.w + x];
                            if (!b) return false;
                            if (Array.isArray(b)) {
                                for (var i = 0; i < b.length; i++) {
                                    var e = b[i];
                                    if (e && ((gePosNtInline && geNormInline && e.constructor === Game_Event)
                                        ? (e._x === x && e._y === y && !e._through && e._priorityType === 1)
                                        : (e.posNt(x, y) && e.isNormalPriority()))) return true;
                                }
                                return false;
                            }
                            return (gePosNtInline && geNormInline && b.constructor === Game_Event)
                                ? (b._x === x && b._y === y && !b._through && b._priorityType === 1)
                                : (b.posNt(x, y) && b.isNormalPriority());
                        }
                        if (gs) {
                            var oob = gs.oob;
                            for (var oi = 0; oi < oob.length; oi++) {
                                var oe = oob[oi];
                                if (oe && oe.posNt(x, y) && oe.isNormalPriority()) return true;
                            }
                            return false;
                        }
                    }
                    var all = gm._events;
                    for (var j = 0, n = all.length; j < n; j++) {
                        var ev = all[j];
                        if (ev && ev.posNt(x, y) && ev.isNormalPriority()) return true;
                    }
                    return false;
                };
            }
        }
        console.log('[logic-fast] O(1) spatial-grid Game_Map eventsXy/collision on (grid=' + gePosInline + ')');
    }

    // --- O(N log N) zero-alloc typed-array A* Game_Character.findDirectionTo ---
    // Replaces O(N^2) linear nodeList/openList/closedList scans and per-node
    // object allocations in both stock MV/MZ (4-dir) and VE_DiagonalMovement
    // (8-dir) pathfinding while preserving exact tie-breaking and directions.
    if (typeof Game_Character === 'function' && Game_Character.prototype &&
        typeof Game_Character.prototype.findDirectionTo === 'function') {
        var gcP = Game_Character.prototype;
        var fdtSrc = srcLet(gcP.findDirectionTo);
        var fdtIsStock = fdtSrc.indexOf('function(goalX,goalY){varsearchLimit=this.searchLimit();varmapWidth=$gameMap.width();varnodeList=[];varopenList=[];varclosedList=[];') === 0 &&
            fdtSrc.indexOf('for(varj=0;j<4;j++){vardirection=2+j*2;') > 0 &&
            fdtSrc.indexOf('if(!this.canPass(x1,y1,direction)){continue;}') > 0;
        var fdtIsVeDiag = !fdtIsStock &&
            fdtSrc.indexOf('function(goalX,goalY){varsearchLimit=this.searchLimit();varmapWidth=$gameMap.width();varnodeList=[];varopenList=[];varclosedList=[];') === 0 &&
            fdtSrc.indexOf('varlist=[2,4,6,8,1,3,7,9,];') > 0 &&
            fdtSrc.indexOf('if(!this.canPassFindDirection(x1,y1,direction))continue;') > 0;
        if (fdtIsStock || fdtIsVeDiag) {
            var astarCap = 0, astarStamp = 0;
            var aClosed = null, aOpen = null, aG = null, aF = null, aParent = null, aSeq = null;
            var aHeapPos = null, aHeapCap = 0;
            var DIRS8 = [2, 4, 6, 8, 1, 3, 7, 9];
            var origFdt = gcP.findDirectionTo;
            function astarEnsure(sz) {
                if (sz > astarCap) {
                    astarCap = sz;
                    aClosed = new Int32Array(sz);
                    aOpen = new Int32Array(sz);
                    aG = new Float64Array(sz);
                    aF = new Float64Array(sz);
                    aParent = new Int32Array(sz);
                    aSeq = new Int32Array(sz);
                    astarStamp = 0;
                }
                if (++astarStamp >= 0x7FFFFFF0) {
                    aClosed.fill(0);
                    aOpen.fill(0);
                    astarStamp = 1;
                }
                if (aHeapCap < 256) {
                    aHeapCap = 1024;
                    aHeapPos = new Int32Array(aHeapCap);
                }
            }
            function heapBetter(p1, p2) {
                var f1 = aF[p1], f2 = aF[p2];
                return f1 < f2 || (f1 === f2 && aSeq[p1] < aSeq[p2]);
            }
            gcP.findDirectionTo = function(goalX, goalY) {
                if (this.x === goalX && this.y === goalY) return 0;
                var gm = $gameMap;
                var mapWidth = gm.width() | 0, mapHeight = gm.height() | 0;
                var sz = mapWidth * mapHeight;
                if (!(mapWidth > 0 && mapHeight > 0) || sz > 262144) return origFdt.call(this, goalX, goalY);
                var searchLimit = this.searchLimit();
                astarEnsure(sz);
                var stamp = astarStamp;
                var startX = this.x | 0, startY = this.y | 0;
                var startPos = startY * mapWidth + startX;
                if (startPos < 0 || startPos >= sz) return origFdt.call(this, goalX, goalY);
                var seq = 1;
                aOpen[startPos] = stamp;
                aG[startPos] = 0;
                var startH = gm.distance(startX, startY, goalX, goalY);
                aF[startPos] = startH;
                aParent[startPos] = -1;
                aSeq[startPos] = seq++;
                var bestPos = startPos, bestH = startH;
                var heapLen = 1;
                aHeapPos[0] = startPos;
                var dirCount = fdtIsVeDiag ? 8 : 4;
                while (heapLen > 0) {
                    var pos1 = aHeapPos[0];
                    heapLen--;
                    if (heapLen > 0) {
                        var last = aHeapPos[heapLen];
                        var hi = 0;
                        while (true) {
                            var l = (hi << 1) + 1;
                            if (l >= heapLen) break;
                            var r = l + 1;
                            var sm = (r < heapLen && heapBetter(aHeapPos[r], aHeapPos[l])) ? r : l;
                            if (!heapBetter(aHeapPos[sm], last)) break;
                            aHeapPos[hi] = aHeapPos[sm];
                            hi = sm;
                        }
                        aHeapPos[hi] = last;
                    }
                    if (aClosed[pos1] === stamp) continue;
                    aClosed[pos1] = stamp;
                    var x1 = pos1 % mapWidth;
                    var y1 = (pos1 - x1) / mapWidth;
                    if (x1 === goalX && y1 === goalY) {
                        bestPos = pos1;
                        break;
                    }
                    var g1 = aG[pos1];
                    if (g1 >= searchLimit) continue;
                    for (var di = 0; di < dirCount; di++) {
                        var direction = fdtIsVeDiag ? DIRS8[di] : (2 + di * 2);
                        var x2, y2;
                        if (direction % 2 === 0) {
                            x2 = gm.roundXWithDirection(x1, direction);
                            y2 = gm.roundYWithDirection(y1, direction);
                        } else {
                            var horz = (direction === 1 || direction === 7) ? 4 : 6;
                            var vert = (direction === 1 || direction === 3) ? 2 : 8;
                            x2 = gm.roundXWithDirection(x1, horz);
                            y2 = gm.roundYWithDirection(y1, vert);
                        }
                        var pos2 = y2 * mapWidth + x2;
                        if (pos2 < 0 || pos2 >= sz) continue;
                        if (aClosed[pos2] === stamp) continue;
                        if (fdtIsVeDiag ? !this.canPassFindDirection(x1, y1, direction) : !this.canPass(x1, y1, direction)) continue;
                        var g2 = g1 + ((direction % 2 === 0) ? 1 : 1.4);
                        if (aOpen[pos2] !== stamp || g2 < aG[pos2]) {
                            var h2 = gm.distance(x2, y2, goalX, goalY);
                            var f2 = g2 + h2;
                            if (aOpen[pos2] !== stamp) {
                                aOpen[pos2] = stamp;
                                aSeq[pos2] = seq++;
                            }
                            aParent[pos2] = pos1;
                            aG[pos2] = g2;
                            aF[pos2] = f2;
                            var bh = f2 - g2;
                            if (bh < bestH) {
                                bestH = bh;
                                bestPos = pos2;
                            }
                            if (heapLen >= aHeapCap) {
                                aHeapCap *= 2;
                                var bigger = new Int32Array(aHeapCap);
                                bigger.set(aHeapPos);
                                aHeapPos = bigger;
                            }
                            var ci = heapLen++;
                            while (ci > 0) {
                                var pi = (ci - 1) >> 1;
                                if (!heapBetter(pos2, aHeapPos[pi])) break;
                                aHeapPos[ci] = aHeapPos[pi];
                                ci = pi;
                            }
                            aHeapPos[ci] = pos2;
                        }
                    }
                }
                var nodePos = bestPos;
                while (aParent[nodePos] >= 0 && aParent[nodePos] !== startPos) {
                    nodePos = aParent[nodePos];
                }
                var nx = nodePos % mapWidth;
                var ny = (nodePos - nx) / mapWidth;
                var deltaX1 = gm.deltaX(nx, startX);
                var deltaY1 = gm.deltaY(ny, startY);
                if (fdtIsVeDiag && deltaX1 !== 0 && deltaY1 !== 0) {
                    if (deltaX1 < 0 && deltaY1 > 0) return 1;
                    if (deltaX1 > 0 && deltaY1 > 0) return 3;
                    if (deltaX1 < 0 && deltaY1 < 0) return 7;
                    if (deltaX1 > 0 && deltaY1 < 0) return 9;
                }
                if (deltaY1 > 0) return 2;
                if (deltaX1 < 0) return 4;
                if (deltaX1 > 0) return 6;
                if (deltaY1 < 0) return 8;
                var deltaX2 = this.deltaXFrom(goalX);
                var deltaY2 = this.deltaYFrom(goalY);
                if (Math.abs(deltaX2) > Math.abs(deltaY2)) return deltaX2 > 0 ? 4 : 6;
                if (deltaY2 !== 0) return deltaY2 > 0 ? 8 : 2;
                return 0;
            };
            console.log('[logic-fast] fast A* Game_Character.findDirectionTo on (' + (fdtIsVeDiag ? 'VE_Diagonal' : 'stock') + ')');
        }
    }

    // --- Stock-guarded lazy Sprite_Character creation for permanently graphicless events (MV & MZ) ---
    if (typeof Spriteset_Map === 'function' && Spriteset_Map.prototype &&
        typeof Spriteset_Map.prototype.createCharacters === 'function' &&
        typeof Sprite_Character === 'function' &&
        typeof Game_CharacterBase === 'function' && Game_CharacterBase.prototype &&
        !window.__hrpgNoLazyCharSprites) {
        var ccSrc = srcLet(Spriteset_Map.prototype.createCharacters);
        var ccStockMv = 'function(){this._characterSprites=[];$gameMap.events().forEach(function(event){this._characterSprites.push(newSprite_Character(event));},this);$gameMap.vehicles().forEach(function(vehicle){this._characterSprites.push(newSprite_Character(vehicle));},this);$gamePlayer.followers().reverseEach(function(follower){this._characterSprites.push(newSprite_Character(follower));},this);this._characterSprites.push(newSprite_Character($gamePlayer));for(vari=0;i<this._characterSprites.length;i++){this._tilemap.addChild(this._characterSprites[i]);}}';
        var ccStockMz = 'function(){this._characterSprites=[];for(vareventof$gameMap.events()){this._characterSprites.push(newSprite_Character(event));}for(varvehicleof$gameMap.vehicles()){this._characterSprites.push(newSprite_Character(vehicle));}for(varfollowerof$gamePlayer.followers().reverseData()){this._characterSprites.push(newSprite_Character(follower));}this._characterSprites.push(newSprite_Character($gamePlayer));for(varspriteofthis._characterSprites){this._tilemap.addChild(sprite);}}';
        var ccIsMv = (ccSrc === ccStockMv);
        var ccIsMz = (ccSrc === ccStockMz);
        var ccIsSafeWrap = !ccIsMv && !ccIsMz &&
            ccSrc.indexOf('createCharacters.call(this)') !== -1 &&
            (ccSrc.indexOf('createDoodads()') !== -1 ||
             ccSrc.indexOf('createGroundLayer()') !== -1 ||
             ccSrc.indexOf('createMapObjs()') !== -1);
        if (ccIsMv || ccIsMz || ccIsSafeWrap) {
            var skippedEvSprites = new WeakSet();
            var activeCharSpriteset = null;
            var eventNeedsSprite = function(ev) {
                if (!ev) return false;
                if (ev._characterName || ev._tileId > 0 || ev._animationId > 0 || ev._balloonId > 0) return true;
                var data = typeof ev.event === 'function' ? ev.event() : null;
                if (!data || !Array.isArray(data.pages)) return true;
                var pages = data.pages;
                for (var p = 0; p < pages.length; p++) {
                    var pg = pages[p];
                    if (!pg || !pg.image) continue;
                    if (pg.image.characterName || pg.image.tileId > 0) return true;
                }
                return false;
            };
            var ensureEvSprite = function(ev) {
                if (!ev || !skippedEvSprites.has(ev)) return;
                skippedEvSprites.delete(ev);
                var ss = (typeof SceneManager !== 'undefined' && SceneManager._scene && SceneManager._scene._spriteset) || activeCharSpriteset;
                if (ss && !ss._destroyed && ss._characterSprites && ss._tilemap &&
                    typeof $gameMap === 'object' && $gameMap && Array.isArray($gameMap._events) &&
                    $gameMap._events[ev._eventId] === ev) {
                    var spr = new Sprite_Character(ev);
                    ss._characterSprites.push(spr);
                    ss._tilemap.addChild(spr);
                }
            };
            if (ccIsSafeWrap) {
                var origCreateChars = Spriteset_Map.prototype.createCharacters;
                Spriteset_Map.prototype.createCharacters = function() {
                    activeCharSpriteset = this;
                    var gm = (typeof $gameMap === 'object') ? $gameMap : null;
                    if (!gm || typeof gm.events !== 'function') return origCreateChars.call(this);
                    var allEvs = gm.events();
                    var visEvs = [];
                    for (var i = 0; i < allEvs.length; i++) {
                        var ev = allEvs[i];
                        if (eventNeedsSprite(ev)) visEvs.push(ev);
                        else skippedEvSprites.add(ev);
                    }
                    var hadOwn = Object.prototype.hasOwnProperty.call(gm, 'events');
                    var prevOwn = hadOwn ? gm.events : undefined;
                    gm.events = function() { return visEvs; };
                    try {
                        return origCreateChars.call(this);
                    } finally {
                        if (hadOwn) gm.events = prevOwn;
                        else delete gm.events;
                    }
                };
            } else {
                Spriteset_Map.prototype.createCharacters = function() {
                    activeCharSpriteset = this;
                    this._characterSprites = [];
                    var evs = $gameMap.events();
                    for (var i = 0; i < evs.length; i++) {
                        var ev = evs[i];
                        if (eventNeedsSprite(ev)) {
                            this._characterSprites.push(new Sprite_Character(ev));
                        } else {
                            skippedEvSprites.add(ev);
                        }
                    }
                    var vehs = $gameMap.vehicles();
                    for (var vi = 0; vi < vehs.length; vi++) {
                        this._characterSprites.push(new Sprite_Character(vehs[vi]));
                    }
                    if (ccIsMz) {
                        var fols = $gamePlayer.followers().reverseData();
                        for (var fi = 0; fi < fols.length; fi++) {
                            this._characterSprites.push(new Sprite_Character(fols[fi]));
                        }
                    } else {
                        $gamePlayer.followers().reverseEach(function(follower) {
                            this._characterSprites.push(new Sprite_Character(follower));
                        }, this);
                    }
                    this._characterSprites.push(new Sprite_Character($gamePlayer));
                    for (var si = 0; si < this._characterSprites.length; si++) {
                        this._tilemap.addChild(this._characterSprites[si]);
                    }
                };
            }
            var cbP = Game_CharacterBase.prototype;
            ['setImage', 'setTileImage', 'requestAnimation', 'requestBalloon'].forEach(function(m) {
                if (typeof cbP[m] === 'function') {
                    var origM = cbP[m];
                    cbP[m] = function() {
                        var r = origM.apply(this, arguments);
                        if (skippedEvSprites.has(this)) ensureEvSprite(this);
                        return r;
                    };
                }
            });
            if (typeof Game_Temp === 'function' && Game_Temp.prototype) {
                if (typeof Game_Temp.prototype.requestAnimation === 'function') {
                    var origGtAnim = Game_Temp.prototype.requestAnimation;
                    Game_Temp.prototype.requestAnimation = function(targets) {
                        if (Array.isArray(targets)) {
                            for (var ti = 0; ti < targets.length; ti++) {
                                if (skippedEvSprites.has(targets[ti])) ensureEvSprite(targets[ti]);
                            }
                        }
                        return origGtAnim.apply(this, arguments);
                    };
                }
                if (typeof Game_Temp.prototype.requestBalloon === 'function') {
                    var origGtBal = Game_Temp.prototype.requestBalloon;
                    Game_Temp.prototype.requestBalloon = function(target) {
                        if (skippedEvSprites.has(target)) ensureEvSprite(target);
                        return origGtBal.apply(this, arguments);
                    };
                }
            }
            console.log('[logic-fast] lazy graphicless event Sprite_Character on (' + (ccIsMz ? 'MZ' : (ccIsSafeWrap ? 'MV-wrap' : 'MV')) + ')');
        }
    }

    // --- Lazy YEP_EventMiniLabel: skip Window_EventMiniLabel for non-events & events without <MINI LABEL>/<MINI WINDOW> tags ---
    if (typeof Sprite_Character === 'function' && Sprite_Character.prototype &&
        typeof Sprite_Character.prototype.setupMiniLabel === 'function' &&
        typeof Window_EventMiniLabel === 'function' &&
        !window.__hrpgNoLazyMiniLabel) {
        var origSetupMiniLabel = Sprite_Character.prototype.setupMiniLabel;
        var origUpdateMiniLabel = Sprite_Character.prototype.updateMiniLabel;
        var origUpdateMiniLabelZoom = Sprite_Character.prototype.updateMiniLabelZoom;
        var miniLabelTagRe = /<(?:MINI WINDOW|MINI LABEL):/i;
        function charCanHaveMiniLabel(ch) {
            if (!ch || !ch._eventId || typeof ch.event !== 'function') return false;
            var ev = ch.event();
            if (!ev || !ev.pages) return true;
            if (ev.__hrpgHasMiniLabel !== undefined) return ev.__hrpgHasMiniLabel;
            var has = false;
            for (var pi = 0; pi < ev.pages.length && !has; pi++) {
                var list = ev.pages[pi] && ev.pages[pi].list;
                if (!list) continue;
                for (var ci = 0; ci < list.length; ci++) {
                    var cmd = list[ci];
                    if (cmd && (cmd.code === 108 || cmd.code === 408) &&
                        cmd.parameters && typeof cmd.parameters[0] === 'string' &&
                        miniLabelTagRe.test(cmd.parameters[0])) {
                        has = true;
                        break;
                    }
                }
            }
            ev.__hrpgHasMiniLabel = has;
            return has;
        }
        Sprite_Character.prototype.setupMiniLabel = function() {
            if (this._miniLabel) return;
            if (!charCanHaveMiniLabel(this._character)) {
                this._hrpgNoMiniLabel = true;
                return;
            }
            return origSetupMiniLabel.call(this);
        };
        if (typeof origUpdateMiniLabel === 'function') {
            Sprite_Character.prototype.updateMiniLabel = function() {
                if (this._hrpgNoMiniLabel) return;
                return origUpdateMiniLabel.call(this);
            };
        }
        if (typeof origUpdateMiniLabelZoom === 'function') {
            Sprite_Character.prototype.updateMiniLabelZoom = function() {
                if (this._hrpgNoMiniLabel || !this._miniLabel) return;
                return origUpdateMiniLabelZoom.call(this);
            };
        }
        console.log('[logic-fast] lazy YEP_EventMiniLabel on');
    }

    // --- Stationary Sprite_Character update cache (MV / EventEffects / YEP_EventMiniLabel / TMAnimeLight / TMCharacterEx) ---
    // When a character sprite's bitmap is loaded, it has no active children/animations/
    // balloons/mini-label/effects, and every visual input on the character and map
    // matches the previous tick, skip redundant per-frame update work (~45 calls/sprite).
    if (typeof Sprite_Character === 'function' && Sprite_Character.prototype &&
        !window.__hrpgNoScStationaryCache) {
        var scP = Sprite_Character.prototype;
        var scUpdSrc = srcLet(scP.update);
        var scKnownUpd =
            scUpdSrc === 'function(){Sprite_Base.prototype.update.call(this);this.updateBitmap();this.updateFrame();this.updatePosition();this.updateAnimation();this.updateBalloon();this.updateOther();}' ||
            scUpdSrc === 'function(){_Sprite_Character_update.call(this);this.updateTone();this.updateAngle();this.updateCrossFade();}' ||
            scUpdSrc === 'function(){Yanfly.EML.Sprite_Character_update.call(this);this.updateMiniLabel();this.updateMiniLabelZoom();}' ||
            scUpdSrc === 'function(){_Sprite_Character_update.call(this);this.updateAnimeLight();}';
        var scKnownUb = srcLet(scP.updateBitmap) ===
            'function(){if(this.isImageChanged()){this._tilesetId=$gameMap.tilesetId();this._tileId=this._character.tileId();this._characterName=this._character.characterName();this._characterIndex=this._character.characterIndex();if(this._tileId>0){this.setTileBitmap();}else{this.setCharacterBitmap();}}}';
        var scKnownIic = srcLet(scP.isImageChanged) ===
            'function(){return(this._tilesetId!==$gameMap.tilesetId()||this._tileId!==this._character.tileId()||this._characterName!==this._character.characterName()||this._characterIndex!==this._character.characterIndex());}';
        var scKnownUf = srcLet(scP.updateFrame) ===
            'function(){if(this._tileId>0){this.updateTileFrame();}else{this.updateCharacterFrame();}}';
        if (scKnownUpd && scKnownUb && scKnownIic && scKnownUf) {
            var origScStationaryUpd = scP.update;
            scP.update = function() {
                var ch = this._character;
                var st = this._hrpgScSnap;
                if (st && ch && this.constructor === Sprite_Character &&
                    this.children.length === 0 &&
                    (!this._animationSprites || this._animationSprites.length === 0) &&
                    !this._balloonSprite && !this._upperBody && !this._hiding &&
                    !this._miniLabel && this._tileId === 0 &&
                    !ch._animationId && !ch._balloonId &&
                    this.visible === !ch._transparent &&
                    !ch._requestAnimeLight && this._animeLight === ch._animeLight &&
                    !(ch._IgDuration > 0) && !(ch._toneDuration > 0) && !ch._offsets2) {
                    var gm = $gameMap, dm = $dataMap, bm = this._bitmap;
                    if (st.ch === ch && st.gm === gm && st.dm === dm && st.bm === bm &&
                        bm && (bm._loadingState === 'loaded' || bm._loadingState === 'none') &&
                        gm && st.dx === gm._displayX && st.dy === gm._displayY && st.ts === gm._tilesetId &&
                        st.rx === ch._realX && st.ry === ch._realY && st.jc === ch._jumpCount &&
                        st.pat === ch._pattern && st.dir === ch._direction &&
                        st.cn === ch._characterName && st.ci === ch._characterIndex && st.tid === ch._tileId &&
                        st.op === ch._opacity && st.bl === ch._blendMode && st.bd === ch._bushDepth &&
                        st.tr === ch._transparent && st.pt === ch._priorityType &&
                        st.ox === ch._offsetX && st.oy === ch._offsetY &&
                        st.ang === ch._angle && st.usd === ch._upSideDown &&
                        st.sx === ch._shiftTMExX && st.sy === ch._shiftTMExY &&
                        st.atx === ch._angleTMEx && st.scx === ch._scaleTMExX && st.scy === ch._scaleTMExY &&
                        st.ax === ch._anchorTMExX && st.ay === ch._anchorTMExY) {
                        var ct = ch._tone;
                        if (!ct || (st.t0 === ct[0] && st.t1 === ct[1] && st.t2 === ct[2] && st.t3 === ct[3])) {
                            return;
                        }
                    }
                }
                origScStationaryUpd.call(this);
                if (ch && this.constructor === Sprite_Character &&
                    this.children.length === 0 &&
                    (!this._animationSprites || this._animationSprites.length === 0) &&
                    !this._balloonSprite && !this._upperBody && !this._hiding &&
                    !this._miniLabel && this._tileId === 0 &&
                    !ch._animationId && !ch._balloonId &&
                    !ch._requestAnimeLight && this._animeLight === ch._animeLight &&
                    !(ch._IgDuration > 0) && !(ch._toneDuration > 0) && !ch._offsets2) {
                    var bm2 = this._bitmap;
                    if (bm2 && (bm2._loadingState === 'loaded' || bm2._loadingState === 'none')) {
                        var gm2 = $gameMap;
                        var ct2 = ch._tone;
                        if (!st) {
                            st = this._hrpgScSnap = {
                                ch: null, gm: null, dm: null, bm: null,
                                dx: 0, dy: 0, ts: 0, rx: 0, ry: 0, jc: 0,
                                pat: -1, dir: -1, cn: '', ci: -1, tid: -1,
                                op: -1, bl: -1, bd: -1, tr: false, pt: -1,
                                ox: undefined, oy: undefined, ang: undefined, usd: undefined,
                                sx: undefined, sy: undefined, atx: undefined,
                                scx: undefined, scy: undefined, ax: undefined, ay: undefined,
                                t0: 0, t1: 0, t2: 0, t3: 0
                            };
                        }
                        st.ch = ch; st.gm = gm2; st.dm = $dataMap; st.bm = bm2;
                        st.dx = gm2 ? gm2._displayX : 0; st.dy = gm2 ? gm2._displayY : 0; st.ts = gm2 ? gm2._tilesetId : 0;
                        st.rx = ch._realX; st.ry = ch._realY; st.jc = ch._jumpCount;
                        st.pat = ch._pattern; st.dir = ch._direction;
                        st.cn = ch._characterName; st.ci = ch._characterIndex; st.tid = ch._tileId;
                        st.op = ch._opacity; st.bl = ch._blendMode; st.bd = ch._bushDepth;
                        st.tr = ch._transparent; st.pt = ch._priorityType;
                        st.ox = ch._offsetX; st.oy = ch._offsetY;
                        st.ang = ch._angle; st.usd = ch._upSideDown;
                        st.sx = ch._shiftTMExX; st.sy = ch._shiftTMExY;
                        st.atx = ch._angleTMEx; st.scx = ch._scaleTMExX; st.scy = ch._scaleTMExY;
                        st.ax = ch._anchorTMExX; st.ay = ch._anchorTMExY;
                        if (ct2) { st.t0 = ct2[0]; st.t1 = ct2[1]; st.t2 = ct2[2]; st.t3 = ct2[3]; }
                        else { st.t0 = 0; st.t1 = 0; st.t2 = 0; st.t3 = 0; }
                    }
                } else if (st) {
                    st.ch = null;
                }
            };
            console.log('[logic-fast] stationary Sprite_Character update cache on');
        }
    }

    // --- Zero-alloc MV & MZ Game_BattlerBase trait aggregators ---
    // Stock traitsPi/traitsSum/traitsSumAll chain traitObjects().reduce(concat)
    // .filter().filter().reduce(), allocating ~15 arrays + 5 closures per call.
    if (typeof Game_BattlerBase === 'function' && Game_BattlerBase.prototype) {
        var bbP = Game_BattlerBase.prototype;
        var allTrSrc = srcLet(bbP.allTraits);
        var trSrc = srcLet(bbP.traits);
        var trIdSrc = srcLet(bbP.traitsWithId);
        var trPiSrc = srcLet(bbP.traitsPi);
        var trSumSrc = srcLet(bbP.traitsSum);
        var trSumAllSrc = srcLet(bbP.traitsSumAll);
        var baseTraitsStock =
            (allTrSrc === 'function(){returnthis.traitObjects().reduce(function(r,obj){returnr.concat(obj.traits);},[]);}' ||
             allTrSrc === 'function(){returnthis.traitObjects().reduce((r,obj)=>r.concat(obj.traits),[]);}') &&
            (trSrc === 'function(code){returnthis.allTraits().filter(function(trait){returntrait.code===code;});}' ||
             trSrc === 'function(code){returnthis.allTraits().filter(trait=>trait.code===code);}') &&
            (trIdSrc === 'function(code,id){returnthis.allTraits().filter(function(trait){returntrait.code===code&&trait.dataId===id;});}' ||
             trIdSrc === 'function(code,id){returnthis.allTraits().filter(trait=>trait.code===code&&trait.dataId===id);}');
        if (baseTraitsStock) {
            var stockAllTr = bbP.allTraits, stockTr = bbP.traits, stockTrId = bbP.traitsWithId;
            var stBbTo = bbP.traitObjects;
            var stActTo = typeof Game_Actor === 'function' ? Game_Actor.prototype.traitObjects : null;
            var stEnTo = typeof Game_Enemy === 'function' ? Game_Enemy.prototype.traitObjects : null;
            var stockStatesSrc1 = 'function(){returnthis._states.map(function(id){return$dataStates[id];});}';
            var stockStatesSrc2 = 'function(){returnthis._states.map(id=>$dataStates[id]);}';
            var statesSrc = srcLet(bbP.states);
            var statesIsStock = (statesSrc === stockStatesSrc1 || statesSrc === stockStatesSrc2);
            var statesIsAps = !statesIsStock &&
                typeof Yanfly === 'object' && Yanfly && Yanfly.APS &&
                typeof Yanfly.APS.Game_BattlerBase_states === 'function' &&
                (srcLet(Yanfly.APS.Game_BattlerBase_states) === stockStatesSrc1 ||
                 srcLet(Yanfly.APS.Game_BattlerBase_states) === stockStatesSrc2) &&
                statesSrc === 'function(){vararray=Yanfly.APS.Game_BattlerBase_states.call(this);array=array.concat(this.passiveStates());this.sortPassiveStates(array);returnarray;}' &&
                srcLet(bbP.passiveStates) === 'function(){vararray=[];varraw=this.passiveStatesRaw();for(vari=0;i<raw.length;++i){varstate=$dataStates[raw[i]];if(state&&array.contains(state))continue;array.push(state);}returnarray;}';
            var stockEquipsSrc1 = 'function(){returnthis._equips.map(function(item){returnitem.object();});}';
            var stockEquipsSrc2 = 'function(){returnthis._equips.map(item=>item.object());}';
            var equipsSrc = typeof Game_Actor === 'function' ? srcLet(Game_Actor.prototype.equips) : '';
            var equipsIsStock = (equipsSrc === stockEquipsSrc1 || equipsSrc === stockEquipsSrc2);
            var equipsIsYepCore = !equipsIsStock &&
                typeof Yanfly === 'object' && Yanfly && Yanfly.Equip &&
                typeof Yanfly.Equip.Game_Actor_equips === 'function' &&
                (srcLet(Yanfly.Equip.Game_Actor_equips) === stockEquipsSrc1 ||
                 srcLet(Yanfly.Equip.Game_Actor_equips) === stockEquipsSrc2) &&
                equipsSrc === 'function(){for(vari=0;i<this.currentClass().equipSlots.length;++i){if(this._equips[i]===undefined||this._equips[i]===null){this._equips[i]=newGame_Item();}}returnYanfly.Equip.Game_Actor_equips.call(this);}';
            var actorDirectOk = typeof Game_Actor === 'function' && stActTo &&
                (srcLet(stActTo) === 'function(){varobjects=Game_Battler.prototype.traitObjects.call(this);objects=objects.concat([this.actor(),this.currentClass()]);varequips=this.equips();for(vari=0;i<equips.length;i++){varitem=equips[i];if(item){objects.push(item);}}returnobjects;}' ||
                 srcLet(stActTo) === 'function(){varobjects=Game_Battler.prototype.traitObjects.call(this);objects.push(this.actor(),this.currentClass());for(varitemofthis.equips()){if(item){objects.push(item);}}returnobjects;}') &&
                Game_Battler.prototype.traitObjects === stBbTo &&
                srcLet(stBbTo) === 'function(){returnthis.states();}' &&
                (statesIsStock || statesIsAps) &&
                (equipsIsStock || equipsIsYepCore) &&
                srcLet(Game_Actor.prototype.actor) === 'function(){return$dataActors[this._actorId];}' &&
                srcLet(Game_Actor.prototype.currentClass) === 'function(){return$dataClasses[this._classId];}';
            var enemyDirectOk = typeof Game_Enemy === 'function' && stEnTo &&
                srcLet(stEnTo) === 'function(){returnGame_Battler.prototype.traitObjects.call(this).concat(this.enemy());}' &&
                Game_Battler.prototype.traitObjects === stBbTo &&
                srcLet(stBbTo) === 'function(){returnthis.states();}' &&
                (statesIsStock || statesIsAps) &&
                srcLet(Game_Enemy.prototype.enemy) === 'function(){return$dataEnemies[this._enemyId];}';
            var stStatesFn = bbP.states;
            var stPassiveStatesFn = statesIsAps ? bbP.passiveStates : null;
            var stEquipsFn = typeof Game_Actor === 'function' ? Game_Actor.prototype.equips : null;
            var stActorFn = typeof Game_Actor === 'function' ? Game_Actor.prototype.actor : null;
            var stClassFn = typeof Game_Actor === 'function' ? Game_Actor.prototype.currentClass : null;
            var stEnemyFn = typeof Game_Enemy === 'function' ? Game_Enemy.prototype.enemy : null;
            function ensureYepEquips(actor) {
                var cls = $dataClasses[actor._classId];
                var slots = cls && cls.equipSlots;
                var eq = actor._equips;
                if (slots) {
                    for (var i = 0, n = slots.length; i < n; i++) {
                        if (eq[i] === undefined || eq[i] === null) eq[i] = new Game_Item();
                    }
                }
                return eq;
            }
            if ((equipsIsStock || equipsIsYepCore) && !window.__hrpgNoEquipsMemo) {
                var origEquipsFn = Game_Actor.prototype.equips;
                var eqCacheByActor = new WeakMap();
                Game_Actor.prototype.equips = function() {
                    var eq = equipsIsYepCore ? ensureYepEquips(this) : this._equips;
                    if (!eq) return origEquipsFn.call(this);
                    var n = eq.length;
                    var c = eqCacheByActor.get(this);
                    if (c && c.src === eq && c.len === n && c.res.length === n &&
                        c.wTab === $dataWeapons && c.aTab === $dataArmors) {
                        var hit = true, ids = c.ids, cls = c.cls;
                        for (var i = 0; i < n; i++) {
                            var s = eq[i];
                            if (!s) {
                                if (ids[i] !== -1) { hit = false; break; }
                            } else if (s._itemId !== ids[i] || s._dataClass !== cls[i]) {
                                hit = false; break;
                            }
                        }
                        if (hit) return c.res;
                    }
                    var res = new Array(n), nIds = new Array(n), nCls = new Array(n);
                    for (var j = 0; j < n; j++) {
                        var sj = eq[j];
                        if (!sj) {
                            res[j] = null; nIds[j] = -1; nCls[j] = '';
                        } else {
                            nIds[j] = sj._itemId; nCls[j] = sj._dataClass;
                            res[j] = sj.object();
                        }
                    }
                    eqCacheByActor.set(this, { src: eq, len: n, wTab: $dataWeapons, aTab: $dataArmors, ids: nIds, cls: nCls, res: res });
                    return res;
                };
                stEquipsFn = Game_Actor.prototype.equips;
                console.log('[logic-fast] zero-alloc Game_Actor.equips memo on (yep=' + equipsIsYepCore + ')');
            }
            function accTraitsPi(obj, code, id, acc) {
                if (!obj) return acc;
                var tr = obj.traits;
                for (var k = 0, m = tr.length; k < m; k++) {
                    var t = tr[k];
                    if (t.code === code && t.dataId === id) acc *= t.value;
                }
                return acc;
            }
            function accTraitsSum(obj, code, id, acc) {
                if (!obj) return acc;
                var tr = obj.traits;
                for (var k = 0, m = tr.length; k < m; k++) {
                    var t = tr[k];
                    if (t.code === code && t.dataId === id) acc += t.value;
                }
                return acc;
            }
            function accTraitsSumAll(obj, code, acc) {
                if (!obj) return acc;
                var tr = obj.traits;
                for (var k = 0, m = tr.length; k < m; k++) {
                    var t = tr[k];
                    if (t.code === code) acc += t.value;
                }
                return acc;
            }
            if (trPiSrc === 'function(code,id){returnthis.traitsWithId(code,id).reduce(function(r,trait){returnr*trait.value;},1);}' ||
                trPiSrc === 'function(code,id){returnthis.traitsWithId(code,id).reduce((r,trait)=>r*trait.value,1);}') {
                var origTraitsPi = bbP.traitsPi;
                bbP.traitsPi = function(code, id) {
                    if (this.allTraits !== stockAllTr || this.traitsWithId !== stockTrId) return origTraitsPi.call(this, code, id);
                    var r = 1, i, n, raw;
                    if (actorDirectOk && this.traitObjects === stActTo && this.states === stStatesFn &&
                        (!statesIsAps || this.passiveStates === stPassiveStatesFn) &&
                        this.equips === stEquipsFn && this.actor === stActorFn && this.currentClass === stClassFn) {
                        var st = this._states;
                        for (i = 0, n = st.length; i < n; i++) r = accTraitsPi($dataStates[st[i]], code, id, r);
                        if (statesIsAps) {
                            raw = this._passiveStatesRaw !== undefined ? this._passiveStatesRaw : this.passiveStatesRaw();
                            for (i = 0, n = raw.length; i < n; i++) r = accTraitsPi($dataStates[raw[i]], code, id, r);
                        }
                        r = accTraitsPi($dataActors[this._actorId], code, id, r);
                        r = accTraitsPi($dataClasses[this._classId], code, id, r);
                        var eq = equipsIsYepCore ? ensureYepEquips(this) : this._equips;
                        for (i = 0, n = eq.length; i < n; i++) if (eq[i]) r = accTraitsPi(eq[i].object(), code, id, r);
                        return r;
                    }
                    if (enemyDirectOk && this.traitObjects === stEnTo && this.states === stStatesFn &&
                        (!statesIsAps || this.passiveStates === stPassiveStatesFn) && this.enemy === stEnemyFn) {
                        var est = this._states;
                        for (i = 0, n = est.length; i < n; i++) r = accTraitsPi($dataStates[est[i]], code, id, r);
                        if (statesIsAps) {
                            raw = this._passiveStatesRaw !== undefined ? this._passiveStatesRaw : this.passiveStatesRaw();
                            for (i = 0, n = raw.length; i < n; i++) r = accTraitsPi($dataStates[raw[i]], code, id, r);
                        }
                        return accTraitsPi($dataEnemies[this._enemyId], code, id, r);
                    }
                    var objs = this.traitObjects();
                    for (i = 0, n = objs.length; i < n; i++) r = accTraitsPi(objs[i], code, id, r);
                    return r;
                };
            }
            if (trSumSrc === 'function(code,id){returnthis.traitsWithId(code,id).reduce(function(r,trait){returnr+trait.value;},0);}' ||
                trSumSrc === 'function(code,id){returnthis.traitsWithId(code,id).reduce((r,trait)=>r+trait.value,0);}') {
                var origTraitsSum = bbP.traitsSum;
                bbP.traitsSum = function(code, id) {
                    if (this.allTraits !== stockAllTr || this.traitsWithId !== stockTrId) return origTraitsSum.call(this, code, id);
                    var r = 0, i, n, raw;
                    if (actorDirectOk && this.traitObjects === stActTo && this.states === stStatesFn &&
                        (!statesIsAps || this.passiveStates === stPassiveStatesFn) &&
                        this.equips === stEquipsFn && this.actor === stActorFn && this.currentClass === stClassFn) {
                        var st = this._states;
                        for (i = 0, n = st.length; i < n; i++) r = accTraitsSum($dataStates[st[i]], code, id, r);
                        if (statesIsAps) {
                            raw = this._passiveStatesRaw !== undefined ? this._passiveStatesRaw : this.passiveStatesRaw();
                            for (i = 0, n = raw.length; i < n; i++) r = accTraitsSum($dataStates[raw[i]], code, id, r);
                        }
                        r = accTraitsSum($dataActors[this._actorId], code, id, r);
                        r = accTraitsSum($dataClasses[this._classId], code, id, r);
                        var eq = equipsIsYepCore ? ensureYepEquips(this) : this._equips;
                        for (i = 0, n = eq.length; i < n; i++) if (eq[i]) r = accTraitsSum(eq[i].object(), code, id, r);
                        return r;
                    }
                    if (enemyDirectOk && this.traitObjects === stEnTo && this.states === stStatesFn &&
                        (!statesIsAps || this.passiveStates === stPassiveStatesFn) && this.enemy === stEnemyFn) {
                        var est = this._states;
                        for (i = 0, n = est.length; i < n; i++) r = accTraitsSum($dataStates[est[i]], code, id, r);
                        if (statesIsAps) {
                            raw = this._passiveStatesRaw !== undefined ? this._passiveStatesRaw : this.passiveStatesRaw();
                            for (i = 0, n = raw.length; i < n; i++) r = accTraitsSum($dataStates[raw[i]], code, id, r);
                        }
                        return accTraitsSum($dataEnemies[this._enemyId], code, id, r);
                    }
                    var objs = this.traitObjects();
                    for (i = 0, n = objs.length; i < n; i++) r = accTraitsSum(objs[i], code, id, r);
                    return r;
                };
            }
            if (trSumAllSrc === 'function(code){returnthis.traits(code).reduce(function(r,trait){returnr+trait.value;},0);}' ||
                trSumAllSrc === 'function(code){returnthis.traits(code).reduce((r,trait)=>r+trait.value,0);}') {
                var origTraitsSumAll = bbP.traitsSumAll;
                bbP.traitsSumAll = function(code) {
                    if (this.allTraits !== stockAllTr || this.traits !== stockTr) return origTraitsSumAll.call(this, code);
                    var r = 0, i, n, raw;
                    if (actorDirectOk && this.traitObjects === stActTo && this.states === stStatesFn &&
                        (!statesIsAps || this.passiveStates === stPassiveStatesFn) &&
                        this.equips === stEquipsFn && this.actor === stActorFn && this.currentClass === stClassFn) {
                        var st = this._states;
                        for (i = 0, n = st.length; i < n; i++) r = accTraitsSumAll($dataStates[st[i]], code, r);
                        if (statesIsAps) {
                            raw = this._passiveStatesRaw !== undefined ? this._passiveStatesRaw : this.passiveStatesRaw();
                            for (i = 0, n = raw.length; i < n; i++) r = accTraitsSumAll($dataStates[raw[i]], code, r);
                        }
                        r = accTraitsSumAll($dataActors[this._actorId], code, r);
                        r = accTraitsSumAll($dataClasses[this._classId], code, r);
                        var eq = equipsIsYepCore ? ensureYepEquips(this) : this._equips;
                        for (i = 0, n = eq.length; i < n; i++) if (eq[i]) r = accTraitsSumAll(eq[i].object(), code, r);
                        return r;
                    }
                    if (enemyDirectOk && this.traitObjects === stEnTo && this.states === stStatesFn &&
                        (!statesIsAps || this.passiveStates === stPassiveStatesFn) && this.enemy === stEnemyFn) {
                        var est = this._states;
                        for (i = 0, n = est.length; i < n; i++) r = accTraitsSumAll($dataStates[est[i]], code, r);
                        if (statesIsAps) {
                            raw = this._passiveStatesRaw !== undefined ? this._passiveStatesRaw : this.passiveStatesRaw();
                            for (i = 0, n = raw.length; i < n; i++) r = accTraitsSumAll($dataStates[raw[i]], code, r);
                        }
                        return accTraitsSumAll($dataEnemies[this._enemyId], code, r);
                    }
                    var objs = this.traitObjects();
                    for (i = 0, n = objs.length; i < n; i++) r = accTraitsSumAll(objs[i], code, r);
                    return r;
                };
            }
            console.log('[logic-fast] zero-alloc Game_BattlerBase traitsPi/Sum on (actor=' + actorDirectOk + ' enemy=' + enemyDirectOk +
                (statesIsAps ? ' aps=true' : '') + (equipsIsYepCore ? ' yepEquip=true' : '') + ')');
        }
    }

    // --- Zero-closure MV & MZ scene/window/sprite child update loops ---
    // Stock MV uses children.forEach(function(child){...}) (allocating a new
    // closure on every window/sprite every frame); stock MZ uses for..of
    // (allocating an iterator). Plain index loops are allocation-free.
    var loopFastCount = 0;
    if (typeof Sprite === 'function' && Sprite.prototype) {
        var spUpdSrc = srcLet(Sprite.prototype.update);
        var stockSp1 = 'function(){this.children.forEach(function(child){if(child.update){child.update();}});}';
        var stockSp2 = 'function(){for(varchildofthis.children){if(child.update){child.update();}}}';
        if (spUpdSrc === stockSp1 || spUpdSrc === stockSp2) {
            Sprite.prototype.update = function() {
                var ch = this.children, n = ch.length;
                if (n === 0) return;
                for (var i = 0; i < n; i++) {
                    var c = ch[i];
                    if (c && c.update) c.update();
                }
            };
            loopFastCount++;
        } else if (typeof Olivia === 'object' && Olivia && Olivia.HorrorEffects &&
                   typeof Olivia.HorrorEffects.___Sprite_update___ === 'function' &&
                   spUpdSrc === 'function(){this.synchronizeHorrorFiltersWithSource();Olivia.HorrorEffects.___Sprite_update___.call(this);this.updateHorrorEffects();}') {
            var olBaseSrc = srcLet(Olivia.HorrorEffects.___Sprite_update___);
            if (olBaseSrc === stockSp1 || olBaseSrc === stockSp2) {
                var fastSpLoop = function() {
                    var ch = this.children, n = ch.length;
                    if (n === 0) return;
                    for (var i = 0; i < n; i++) {
                        var c = ch[i];
                        if (c && c.update) c.update();
                    }
                };
                Olivia.HorrorEffects.___Sprite_update___ = fastSpLoop;
                var origOlSpUpd = Sprite.prototype.update;
                var olSyncFn = Sprite.prototype.synchronizeHorrorFiltersWithSource;
                var olUpdFxFn = Sprite.prototype.updateHorrorEffects;
                Sprite.prototype.update = function() {
                    if (!this._horrorFiltersSource &&
                        (!this._horrorFilters || (!this._horrorFilters.noiseFilter && !this._horrorFilters.glitchFilter && !this._horrorFilters.tvFilter)) &&
                        this.synchronizeHorrorFiltersWithSource === olSyncFn &&
                        this.updateHorrorEffects === olUpdFxFn) {
                        var ch = this.children, n = ch.length;
                        if (n === 0) return;
                        for (var i = 0; i < n; i++) {
                            var c = ch[i];
                            if (c && c.update) c.update();
                        }
                        return;
                    }
                    return origOlSpUpd.call(this);
                };
                loopFastCount++;
            }
        }
    }
    if (typeof Window === 'function' && Window.prototype) {
        var winUpdSrc = srcLet(Window.prototype.update);
        if (winUpdSrc === 'function(){if(this.active){this._animationCount++;}this.children.forEach(function(child){if(child.update){child.update();}});}' ||
            winUpdSrc === 'function(){if(this.active){this._animationCount++;}for(varchildofthis.children){if(child.update){child.update();}}}') {
            Window.prototype.update = function() {
                if (this.active) this._animationCount++;
                var ch = this.children, n = ch.length;
                for (var i = 0; i < n; i++) {
                    var c = ch[i];
                    if (c && c.update) c.update();
                }
            };
            // Olivia's window decorations can have an empty filter object.
            // A childless sprite with no source or active filter does no work.
            if (origOlSpUpd) {
                var leafUpdate = Sprite.prototype.update;
                Window.prototype.update = function() {
                    if (this.active) this._animationCount++;
                    var ch = this.children, n = ch.length;
                    for (var i = 0; i < n; i++) {
                        var c = ch[i];
                        if (!c || !c.update) continue;
                        if (c.update === leafUpdate && !c.children.length && !c._horrorFiltersSource) {
                            var fx = c._horrorFilters;
                            if ((!fx || (!fx.noiseFilter && !fx.glitchFilter && !fx.tvFilter)) &&
                                c.synchronizeHorrorFiltersWithSource === olSyncFn && c.updateHorrorEffects === olUpdFxFn) continue;
                        }
                        c.update();
                    }
                };
            }
            loopFastCount++;
        }
    }
    if (typeof WindowLayer === 'function' && WindowLayer.prototype) {
        var wlUpdSrc = srcLet(WindowLayer.prototype.update);
        if (wlUpdSrc === 'function(){this.children.forEach(function(child){if(child.update){child.update();}});}' ||
            wlUpdSrc === 'function(){for(varchildofthis.children){if(child.update){child.update();}}}') {
            WindowLayer.prototype.update = function() {
                var ch = this.children, n = ch.length;
                for (var i = 0; i < n; i++) {
                    var c = ch[i];
                    if (c && c.update) c.update();
                }
            };
            loopFastCount++;
        }
    }
    if (typeof Scene_Base === 'function' && Scene_Base.prototype) {
        var sbUpdSrc = srcLet(Scene_Base.prototype.updateChildren);
        if (sbUpdSrc === 'function(){this.children.forEach(function(child){if(child.update){child.update();}});}' ||
            sbUpdSrc === 'function(){for(varchildofthis.children){if(child.update){child.update();}}}') {
            Scene_Base.prototype.updateChildren = function() {
                var ch = this.children, n = ch.length;
                for (var i = 0; i < n; i++) {
                    var c = ch[i];
                    if (c && c.update) c.update();
                }
            };
            loopFastCount++;
        }
    }
    if (typeof Window_Base === 'function' && Window_Base.prototype &&
        typeof Window === 'function' && Window.prototype) {
        var wbUpdSrc = srcLet(Window_Base.prototype.update);
        var isStockWb = wbUpdSrc === 'function(){Window.prototype.update.call(this);this.updateTone();this.updateOpen();this.updateClose();this.updateBackgroundDimmer();}';
        var isPsgWb = wbUpdSrc === 'function(){windowBaseUpdate.call(this);if(this._gauges)for(varbarinthis._gauges)this._gauges[bar].update();}';
        if (isStockWb || isPsgWb) {
            var stockWbTone = Window_Base.prototype.updateTone;
            var stockWbOpen = Window_Base.prototype.updateOpen;
            var stockWbClose = Window_Base.prototype.updateClose;
            var stockWbDim = Window_Base.prototype.updateBackgroundDimmer;
            var stockWinUpdFn = Window.prototype.update;
            var origWbUpd = Window_Base.prototype.update;
            Window_Base.prototype.update = function() {
                if (this._openness <= 0 && !this._opening && !this._closing &&
                    !this.active && !this._dimmerSprite &&
                    (!isPsgWb || !this._gauges) &&
                    this.updateTone === stockWbTone &&
                    this.updateOpen === stockWbOpen &&
                    this.updateClose === stockWbClose &&
                    this.updateBackgroundDimmer === stockWbDim) {
                    if (this._windowSpriteContainer && this.children.length === 6) return;
                    stockWinUpdFn.call(this);
                    return;
                }
                return origWbUpd.call(this);
            };
            loopFastCount++;
        }
    }
    if (typeof Spriteset_Battle === 'function' && Spriteset_Battle.prototype) {
        var sbp = Spriteset_Battle.prototype;
        var bsSrc = srcLet(sbp.battlerSprites);
        var bsStock = bsSrc === 'function(){returnthis._enemySprites.concat(this._actorSprites);}';
        var bsBec = !bsStock && typeof Yanfly === 'object' && Yanfly && Yanfly.BEC &&
            typeof Yanfly.BEC.Spriteset_Battle_battlerSprites === 'function' &&
            srcLet(Yanfly.BEC.Spriteset_Battle_battlerSprites) === 'function(){returnthis._enemySprites.concat(this._actorSprites);}' &&
            bsSrc === 'function(){varsprites=Yanfly.BEC.Spriteset_Battle_battlerSprites.call(this);varlength=sprites.length;varresult=[];for(vari=0;i<length;++i){varsprite=sprites[i];if(!sprite)continue;if(!sprite._battler)continue;result.push(sprite);}returnresult;}';
        if (bsStock || bsBec) {
            var stockBsFn = sbp.battlerSprites;
            var effSrc = srcLet(sbp.isEffecting);
            if (effSrc === 'function(){returnthis.battlerSprites().some(function(sprite){returnsprite.isEffecting();});}' ||
                effSrc === 'function(){returnthis.battlerSprites().some(sprite=>sprite.isEffecting());}') {
                var origEff = sbp.isEffecting;
                sbp.isEffecting = function() {
                    if (this.battlerSprites !== stockBsFn) return origEff.call(this);
                    var a = this._enemySprites, i, n, sp;
                    for (i = 0, n = a.length; i < n; i++) {
                        sp = a[i];
                        if ((!bsBec || (sp && sp._battler)) && sp.isEffecting()) return true;
                    }
                    a = this._actorSprites;
                    for (i = 0, n = a.length; i < n; i++) {
                        sp = a[i];
                        if ((!bsBec || (sp && sp._battler)) && sp.isEffecting()) return true;
                    }
                    return false;
                };
                loopFastCount++;
            }
            var movSrc = srcLet(sbp.isAnyoneMoving);
            if (movSrc === 'function(){returnthis.battlerSprites().some(function(sprite){returnsprite.isMoving();});}' ||
                movSrc === 'function(){returnthis.battlerSprites().some(sprite=>sprite.isMoving());}') {
                var origMov = sbp.isAnyoneMoving;
                sbp.isAnyoneMoving = function() {
                    if (this.battlerSprites !== stockBsFn) return origMov.call(this);
                    var a = this._enemySprites, i, n, sp;
                    for (i = 0, n = a.length; i < n; i++) {
                        sp = a[i];
                        if ((!bsBec || (sp && sp._battler)) && sp.isMoving()) return true;
                    }
                    a = this._actorSprites;
                    for (i = 0, n = a.length; i < n; i++) {
                        sp = a[i];
                        if ((!bsBec || (sp && sp._battler)) && sp.isMoving()) return true;
                    }
                    return false;
                };
                loopFastCount++;
            }
        }
        // Zero-mutation fast path for YEP_BattleEngineCore / Olivia_OctoBattle
        // Spriteset_Battle.updateZCoordinates: avoid 4x removeChild/addChildAt
        // PIXI scene-graph mutations on _back1Sprite/_back2Sprite every frame
        // when battleback order and battler Z order are already valid.
        if (typeof sbp.updateZCoordinates === 'function') {
            var uzSrc = srcLet(sbp.updateZCoordinates);
            var isOliviaUz = typeof BattleManager !== 'undefined' &&
                typeof BattleManager.getSpritePriority === 'function' &&
                uzSrc === 'function(){if(Imported.YEP_ImprovedBattlebacks){this.updateBattlebackGroupRemove();}else{this._battleField.removeChild(this._back1Sprite);this._battleField.removeChild(this._back2Sprite);}if(BattleManager.getSpritePriority()!==0){this._battleField.children.sort(this.battleFieldDepthCompare);}if(Imported.YEP_ImprovedBattlebacks){this.updateBattlebackGroupAdd();}else{this._battleField.addChildAt(this._back2Sprite,0);this._battleField.addChildAt(this._back1Sprite,0);}}';
            var isBecImprovedUz = uzSrc === 'function(){if(Imported.YEP_ImprovedBattlebacks){this.updateBattlebackGroupRemove();}else{this._battleField.removeChild(this._back1Sprite);this._battleField.removeChild(this._back2Sprite);}this._battleField.children.sort(this.battleFieldDepthCompare);if(Imported.YEP_ImprovedBattlebacks){this.updateBattlebackGroupAdd();}else{this._battleField.addChildAt(this._back2Sprite,0);this._battleField.addChildAt(this._back1Sprite,0);}}';
            var isBecUz = uzSrc === 'function(){this._battleField.children.sort(this.battleFieldDepthCompare);this._battleField.removeChild(this._back1Sprite);this._battleField.removeChild(this._back2Sprite);this._battleField.addChildAt(this._back2Sprite,0);this._battleField.addChildAt(this._back1Sprite,0);}';
            if (isOliviaUz || isBecImprovedUz || isBecUz) {
                var origUz = sbp.updateZCoordinates;
                sbp.updateZCoordinates = function() {
                    var imp = window.Imported;
                    if ((isOliviaUz || isBecImprovedUz) && imp && imp.YEP_ImprovedBattlebacks) {
                        return origUz.call(this);
                    }
                    var bf = this._battleField;
                    var ch = bf && bf.children;
                    if (!ch || ch.length < 2 || ch[0] !== this._back1Sprite || ch[1] !== this._back2Sprite) {
                        return origUz.call(this);
                    }
                    if (isOliviaUz && BattleManager.getSpritePriority() === 0) return;
                    var cmp = this.battleFieldDepthCompare;
                    if (typeof cmp !== 'function') return origUz.call(this);
                    var sorted = true;
                    for (var i = 3, n = ch.length; i < n; i++) {
                        if (cmp(ch[i - 1], ch[i]) > 0) { sorted = false; break; }
                    }
                    if (sorted) return;
                    return origUz.call(this);
                };
                loopFastCount++;
            }
        }
        // Zero-alloc insertion sort for VE_BasicModule Spriteset_Battle.sortBattleSprites.
        if (typeof sbp.sortBattleSprites === 'function' && typeof sbp.compareBattleSprites === 'function') {
            var sbsSrc = srcLet(sbp.sortBattleSprites);
            var cbsSrc = srcLet(sbp.compareBattleSprites);
            if (sbsSrc === 'function(){if(this._sortChildrenFrame!==Graphics.frameCount){this._battleField.children.sort(this.compareBattleSprites.bind(this));this._sortChildrenFrame=Graphics.frameCount;}}' &&
                cbsSrc === 'function(a,b){if((a.z||0)!==(b.z||0)){return(a.z||0)-(b.z||0);}elseif((a.h||0)!==(b.h||0)){return(a.h||0)-(b.h||0);}elseif((a.y||0)!==(b.y||0)){return(a.y||0)-(b.y||0);}else{returna.spriteId-b.spriteId;}}') {
                var stockCbsFn = sbp.compareBattleSprites;
                sbp.sortBattleSprites = function() {
                    if (this._sortChildrenFrame === Graphics.frameCount) return;
                    this._sortChildrenFrame = Graphics.frameCount;
                    var ch = this._battleField && this._battleField.children;
                    if (!ch || ch.length <= 1) return;
                    if (this.compareBattleSprites !== stockCbsFn) {
                        ch.sort(this.compareBattleSprites.bind(this));
                        return;
                    }
                    for (var i = 1, n = ch.length; i < n; i++) {
                        var cur = ch[i], cz = cur.z || 0, cH = cur.h || 0, cy = cur.y || 0, cs = cur.spriteId;
                        var prev = ch[i - 1], pz = prev.z || 0, pH = prev.h || 0, py = prev.y || 0;
                        if (pz < cz || (pz === cz && (pH < cH || (pH === cH && (py < cy || (py === cy && prev.spriteId <= cs)))))) continue;
                        var j = i - 1;
                        while (j >= 0) {
                            var p = ch[j], jz = p.z || 0, jH = p.h || 0, jy = p.y || 0;
                            if (jz < cz || (jz === cz && (jH < cH || (jH === cH && (jy < cy || (jy === cy && p.spriteId <= cs)))))) break;
                            ch[j + 1] = p;
                            j--;
                        }
                        ch[j + 1] = cur;
                    }
                };
                loopFastCount++;
            }
        }
    }
    // Zero-alloc empty-map short-circuit for FilterController.js Scene_Battle.updateTKMfilters.
    if (typeof Scene_Battle === 'function' && Scene_Battle.prototype &&
        typeof Scene_Battle.prototype.updateTKMfilters === 'function') {
        var tkmSrc = srcLet(Scene_Battle.prototype.updateTKMfilters);
        if (tkmSrc.indexOf('$gameMap._filterConArr.forEach(') === 11) {
            var origTkmBattle = Scene_Battle.prototype.updateTKMfilters;
            Scene_Battle.prototype.updateTKMfilters = function() {
                if (!$gameMap || !$gameMap._filterConArr || $gameMap._filterConArr.size === 0) return;
                return origTkmBattle.call(this);
            };
            loopFastCount++;
        }
    }
    // YEP Battle Engine Core asks for two fresh battle member arrays per
    // actor, plus one to end the loop, even when no HUD redraw is due.
    // Only answer the all-clean case. Run the original loop from the start
    // for dirty actors so redraw callbacks can still change the party.
    if (typeof Window_BattleStatus === 'function' && typeof Game_Party === 'function' &&
        typeof Game_Actors === 'function' && typeof Game_Actor === 'function' &&
        typeof BattleManager !== 'undefined') {
        var statusWindow = Window_BattleStatus.prototype;
        var statusRequests = statusWindow.updateStatusRequests;
        var statusParty = Game_Party.prototype;
        var statusMembers = statusParty.battleMembers, statusAll = statusParty.allMembers;
        var statusLimit = statusParty.maxBattleMembers, statusActor = Game_Actors.prototype.actor;
        var statusAppeared = Game_Actor.prototype.isAppeared, statusHidden = Game_Actor.prototype.isHidden;
        var statusRequested = Game_Actor.prototype.isStatusRefreshRequested;
        if (srcLet(statusRequests) === 'function(){if(BattleManager._victoryPhase)return;for(vari=0;i<$gameParty.battleMembers().length;++i){varactor=$gameParty.battleMembers()[i];if(!actor)continue;if(actor.isStatusRefreshRequested())this.processStatusRefresh(i);}}' &&
            srcLet(statusMembers) === 'function(){returnthis.allMembers().slice(0,this.maxBattleMembers()).filter(function(actor){returnactor.isAppeared();});}' &&
            srcLet(statusAll) === 'function(){returnthis._actors.map(function(id){return$gameActors.actor(id);});}' &&
            srcLet(statusLimit) === 'function(){return4;}' &&
            srcLet(statusActor) === 'function(actorId){if($dataActors[actorId]){if(!this._data[actorId]){this._data[actorId]=newGame_Actor(actorId);}returnthis._data[actorId];}returnnull;}' &&
            srcLet(statusAppeared) === 'function(){return!this.isHidden();}' &&
            srcLet(statusHidden) === 'function(){returnthis._hidden;}' &&
            srcLet(statusRequested) === 'function(){returnthis._statusRefreshRequested;}') {
            function visibleStatusMembers(checkRefresh) {
                var party = $gameParty, ids = party._actors, actors = $gameActors;
                if (party.battleMembers !== statusMembers || party.allMembers !== statusAll ||
                    party.maxBattleMembers !== statusLimit || actors.actor !== statusActor ||
                    !Array.isArray(ids) || ids.constructor !== Array || ids.length > 4 ||
                    ids.map !== Array.prototype.map || !Array.isArray(actors._data))
                    return -1;
                var count = 0;
                for (var i = 0; i < ids.length; i++) {
                    var id = ids[i];
                    if (typeof id !== 'number') return -1;
                    var actor = actors._data[id];
                    if (!actor || !$dataActors[id] || actor.isAppeared !== statusAppeared ||
                        actor.isHidden !== statusHidden) return -1;
                    if (actor._hidden) continue;
                    if (checkRefresh && (actor.isStatusRefreshRequested !== statusRequested ||
                        actor._statusRefreshRequested)) return -1;
                    count++;
                }
                return count;
            }
            statusWindow.updateStatusRequests = function() {
                if (!BattleManager._victoryPhase && visibleStatusMembers(true) < 0)
                    return statusRequests.call(this);
            };
            // Arrow layout also asks for the party length every update.
            var statusSize = statusWindow.maxItems;
            if (srcLet(statusSize) === 'function(){return$gameParty.battleMembers().length;}') {
                statusWindow.maxItems = function() {
                    var n = visibleStatusMembers(false);
                    return n < 0 ? statusSize.call(this) : n;
                };
            }
            console.log('[logic-fast] YEP clean battle status check on');
        }
    }

    // MV Window_Selectable closed inactive fast path.
    if (typeof Window_Selectable === 'function' && Window_Selectable.prototype &&
        typeof Window_Base === 'function' && Window_Base.prototype) {
        var wselSrc = srcLet(Window_Selectable.prototype.update);
        if (wselSrc === 'function(){Window_Base.prototype.update.call(this);this.updateArrows();this.processCursorMove();this.processHandling();this.processWheel();this.processTouch();this._stayCount++;}') {
            var origMvSelUpd = Window_Selectable.prototype.update;
            var stockMvSelArrows = Window_Selectable.prototype.updateArrows;
            var stockMvSelCursor = Window_Selectable.prototype.processCursorMove;
            var stockMvSelHandle = Window_Selectable.prototype.processHandling;
            var stockMvSelWheel = Window_Selectable.prototype.processWheel;
            var stockMvSelTouch = Window_Selectable.prototype.processTouch;
            Window_Selectable.prototype.update = function() {
                if (!this.active && this._openness <= 0 && !this._opening && !this._closing &&
                    !this._touching &&
                    this.updateArrows === stockMvSelArrows &&
                    this.processCursorMove === stockMvSelCursor &&
                    this.processHandling === stockMvSelHandle &&
                    this.processWheel === stockMvSelWheel &&
                    this.processTouch === stockMvSelTouch) {
                    Window_Base.prototype.update.call(this);
                    this._stayCount++;
                    return;
                }
                return origMvSelUpd.call(this);
            };
            loopFastCount++;
        }
    }
    // Steady-state fast path for YEP_X_ActSeqPack2 Sprite_Battler.update:
    // skip redundant anchor/stateSprite/weapon/opacity recalculation on frames
    // where a battler is neither floating, jumping, nor changing opacity and
    // its anchorY / spriteHeight / scale.y are unchanged.
    if (typeof Sprite_Battler === 'function' && Sprite_Battler.prototype &&
        window.Yanfly && Yanfly.ASP2 && typeof Yanfly.ASP2.Sprite_Battler_update === 'function') {
        var sbAspSrc = srcLet(Sprite_Battler.prototype.update);
        if (sbAspSrc === 'function(){Yanfly.ASP2.Sprite_Battler_update.call(this);if(this._battler){this.updateFloat();this.updateStateSprites();this.updateWeapon();this.updateOpacity();}}') {
            var origAspBase = Yanfly.ASP2.Sprite_Battler_update;
            var stockAspFloat = Sprite_Battler.prototype.updateFloat;
            var stockAspState = Sprite_Battler.prototype.updateStateSprites;
            var stockAspWeap = Sprite_Battler.prototype.updateWeapon;
            var stockAspOpac = Sprite_Battler.prototype.updateOpacity;
            var stockAspAntiOp = Sprite_Battler.prototype.antiOpacityChange;
            if (srcLet(stockAspAntiOp) === 'function(){if(!this._opacityChanging)returntrue;returnfalse;}') {
                Sprite_Battler.prototype.update = function() {
                    origAspBase.call(this);
                    var b = this._battler;
                    if (!b) return;
                    if (this._floatDur <= 0 && this._jumpDur <= 0 && !this._opacityChanging &&
                        !this._floatTarget && !this._floatHeight &&
                        this.updateFloat === stockAspFloat &&
                        this.updateStateSprites === stockAspState &&
                        this.updateWeapon === stockAspWeap &&
                        this.updateOpacity === stockAspOpac &&
                        this.antiOpacityChange === stockAspAntiOp &&
                        !(window.Imported && Imported.YEP_X_AnimatedSVEnemies && this._enemy && this._enemy.isFloating())) {
                        var baseY = b.anchorY();
                        var sh = b.spriteHeight();
                        var sy = this.scale.y;
                        var ms = this._mainSprite;
                        var hasMsBm = !!(ms && ms.bitmap);
                        var cache = this._hrpgAsp2;
                        if (cache && cache.baseY === baseY && cache.sh === sh && cache.sy === sy &&
                            cache.ms === ms && cache.hasMsBm === hasMsBm &&
                            cache.si === this._stateIconSprite && cache.ss === this._stateSprite &&
                            cache.ws === this._weaponSprite &&
                            (hasMsBm ? ms.anchor.y === baseY : this.anchor.y === baseY) &&
                            (!b.isActor() || !this._weaponSprite || this._weaponSprite.anchor.y === baseY)) {
                            return;
                        }
                        this.updateFloat();
                        this.updateStateSprites();
                        this.updateWeapon();
                        this.updateOpacity();
                        if (!cache) {
                            this._hrpgAsp2 = {
                                baseY: baseY, sh: sh, sy: sy, ms: ms, hasMsBm: hasMsBm,
                                si: this._stateIconSprite, ss: this._stateSprite, ws: this._weaponSprite
                            };
                        } else {
                            cache.baseY = baseY; cache.sh = sh; cache.sy = sy;
                            cache.ms = ms; cache.hasMsBm = hasMsBm;
                            cache.si = this._stateIconSprite; cache.ss = this._stateSprite;
                            cache.ws = this._weaponSprite;
                        }
                        return;
                    }
                    this._hrpgAsp2 = null;
                    this.updateFloat();
                    this.updateStateSprites();
                    this.updateWeapon();
                    this.updateOpacity();
                };
                loopFastCount++;
            }
        }
    }
    if (loopFastCount > 0) console.log('[logic-fast] zero-alloc child/battle update loops on (' + loopFastCount + ')');

    // Native C++ LZString Base64 codec: removes 1-3 s pure-JS stalls on
    // autosaves (Coffin performTransfer) and manual saves (F&H1/Termina).
    if (typeof LZString === 'object' && LZString && !window.__hrpgNoFastLzString &&
        typeof window.__hrpgLzCompressToBase64 === 'function' &&
        typeof window.__hrpgLzDecompressFromBase64 === 'function') {
        var origLzComp = LZString.compressToBase64;
        var origLzDecomp = LZString.decompressFromBase64;
        LZString.compressToBase64 = function(input) {
            if (input == null) return '';
            var r = window.__hrpgLzCompressToBase64(String(input));
            return (typeof r === 'string') ? r : origLzComp.call(this, input);
        };
        LZString.decompressFromBase64 = function(input) {
            if (input == null) return '';
            if (input === '') return null;
            var r = window.__hrpgLzDecompressFromBase64(String(input));
            return (typeof r === 'string') ? r : origLzDecomp.call(this, input);
        };
        console.log('[logic-fast] native C++ LZString Base64 codec on');
    }

    // Preserve logical asset URL on decrypted blob Image elements so native
    // decode-time artwork downscaling works identically for encrypted MV/MZ games.
    if (typeof Sprite_Character === 'function' && Sprite_Character.prototype &&
        typeof Sprite_Character.prototype.updateBitmap === 'function' &&
        typeof Sprite_Character.prototype.isImageChanged === 'function' &&
        typeof ImageManager !== 'undefined' && typeof ImageManager.loadCharacter === 'function' &&
        !window.__hrpgNoAsyncSwapHold && !Sprite_Character.prototype.updateBitmap.__hrpgSwapHold) {
        var origScUpdateBitmap = Sprite_Character.prototype.updateBitmap;
        // While the old sheet is held, the frame must stay on it too: stock
        // updateFrame reads the character's NEW index/pose, which cut another
        // cell out of the old sheet (another character, or the wrong pose)
        // for the frames the new sheet took to load (F&H2 sewer ladders).
        var holdFrame = function() {};
        Sprite_Character.prototype.updateBitmap = function() {
            var ch = this._character;
            if (ch && this.isImageChanged()) {
                var nextTile = ch.tileId();
                var nextName = ch.characterName();
                if (nextTile === 0 && nextName && nextName !== this._characterName &&
                    this._bitmap && typeof this._bitmap.isReady === 'function' && this._bitmap.isReady()) {
                    var pending = ImageManager.loadCharacter(nextName);
                    if (pending && !pending.isReady() &&
                        !(typeof pending.isError === 'function' && pending.isError())) {
                        this._hrpgPendingCharBmp = pending;
                        if (this.updateFrame !== holdFrame) this.updateFrame = holdFrame;
                        return;
                    }
                    this._hrpgPendingCharBmp = null;
                } else {
                    this._hrpgPendingCharBmp = null;
                }
            }
            if (this.updateFrame === holdFrame) delete this.updateFrame;
            return origScUpdateBitmap.call(this);
        };
        Sprite_Character.prototype.updateBitmap.__hrpgSwapHold = true;
        console.log('[logic-fast] Sprite_Character async swap double-buffer on');
    }

    if (typeof Bitmap === 'function' && Bitmap.prototype &&
        typeof Bitmap.prototype._startLoading === 'function' &&
        !Bitmap.prototype._startLoading.__hrpgUrlTagged) {
        var origStartLoading = Bitmap.prototype._startLoading;
        Bitmap.prototype._startLoading = function() {
            var r = origStartLoading.apply(this, arguments);
            if (this._image && this._url && !this._image.__hrpgUrl) {
                this._image.__hrpgUrl = this._url;
            }
            return r;
        };
        Bitmap.prototype._startLoading.__hrpgUrlTagged = true;
    }
    if (typeof Decrypter === 'function' &&
        typeof Decrypter.decryptImg === 'function' &&
        !Decrypter.decryptImg.__hrpgUrlTagged) {
        var origDecryptImg = Decrypter.decryptImg;
        // The stock MV loader owns its XHR privately. After decryption has
        // sliced a distinct buffer, V8 can free the encrypted input now.
        var tryEarlyImage = (function() {
            if (typeof XMLHttpRequest !== 'function' || !XMLHttpRequest.prototype ||
                typeof ArrayBuffer !== 'function' || !ArrayBuffer.prototype) return;
            // Check the stock MV functions once. A plugin can retain or share
            // the response, so leave custom implementations untouched.
            function matches(fn, length, hash) {
                var s = srcLet(fn), h = 0;
                for (var i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) >>> 0;
                return s.length === length && h === hash;
            }
            function nativeFn(fn, name) {
                return typeof fn === 'function' &&
                    Function.prototype.toString.call(fn).replace(/\s+/g, '') === 'function' + name + '(){[nativecode]}';
            }
            var d = Decrypter, a = ArrayBuffer.prototype, xhr = XMLHttpRequest;
            var decrypt = d.decryptArrayBuffer, cut = d.cutArrayHeader, slice = a.slice;
            var extension = d.extToEncryptExt;
            var transfer = a.transfer, open = xhr.prototype.open, send = xhr.prototype.send;
            if (!matches(extension, 261, 0xfc19bde0) ||
                !matches(d.decryptImg, 669, 0xdd92f4a7) || !matches(decrypt, 698, 0x33c973f5) ||
                !matches(cut, 62, 0x496a5a8f) || !nativeFn(transfer, 'transfer') ||
                !nativeFn(xhr, 'XMLHttpRequest') || !nativeFn(open, 'open') ||
                !nativeFn(send, 'send') || !nativeFn(slice, 'slice')) return;
            console.log('[logic-fast] release stock encrypted image responses after copying');
            return function(url, bitmap) {
                if (this !== d || xhr !== XMLHttpRequest || xhr.prototype.open !== open || xhr.prototype.send !== send ||
                    d !== Decrypter || d.extToEncryptExt !== extension ||
                    d.decryptArrayBuffer !== decrypt || d.cutArrayHeader !== cut ||
                    a.slice !== slice || a.transfer !== transfer)
                    return origDecryptImg.apply(this, arguments);
                var path = this.extToEncryptExt(url);
                var request = new xhr();
                open.call(request, 'GET', path);
                request.responseType = 'arraybuffer';
                send.call(request);
                request.onload = function() {
                    if (!(this.status < Decrypter._xhrOk)) return;
                    var encrypted = request.response;
                    var own = Decrypter === d && d.decryptArrayBuffer === decrypt &&
                        d.cutArrayHeader === cut && a.slice === slice;
                    var decoded = Decrypter.decryptArrayBuffer(encrypted);
                    // A zero-length transfer detaches the old storage. Only
                    // this private request owned the encrypted data. Blob receives
                    // the independent copy made by cutArrayHeader.
                    if (own && encrypted && decoded && encrypted !== decoded &&
                        decoded.byteLength + 16 === encrypted.byteLength) {
                        try { transfer.call(encrypted, 0); } catch (_) { /* V8 will collect the buffer normally. */ }
                    }
                    bitmap._image.src = Decrypter.createBlobUrl(decoded);
                    bitmap._image.addEventListener('load', bitmap._loadListener = Bitmap.prototype._onLoad.bind(bitmap));
                    bitmap._image.addEventListener('error', bitmap._errorListener = bitmap._loader || Bitmap.prototype._onError.bind(bitmap));
                };
                request.onerror = function() {
                    if (bitmap._loader) bitmap._loader();
                    else bitmap._onError();
                };
            };
        }());
        Decrypter.decryptImg = function(url, bitmap) {
            if (bitmap && bitmap._image && url) {
                bitmap._image.__hrpgUrl = url;
            }
            return (tryEarlyImage || origDecryptImg).apply(this, arguments);
        };
        Decrypter.decryptImg.__hrpgUrlTagged = true;
    }

    // (Game_Map.prototype.events zero-alloc cache is installed above at eventsIsStock.)

    // Zero-alloc Game_Map tile flag queries (checkLayeredTilesFlags, terrainTag,
    // checkPassage): stock MV/MZ allocates layeredTiles() + allTiles() arrays
    // and closure callbacks on every movement / bush / ladder / passability test.
    if (typeof Game_Map === 'function' && Game_Map.prototype && !window.__hrpgNoTileFlagFast) {
        var GMt = Game_Map.prototype;
        var tiStock = srcLet(GMt.tileId) === 'function(x,y,z){varwidth=$dataMap.width;varheight=$dataMap.height;return$dataMap.data[(z*height+y)*width+x]||0;}';
        var ltStock = srcLet(GMt.layeredTiles) === 'function(x,y){vartiles=[];for(vari=0;i<4;i++){tiles.push(this.tileId(x,y,3-i));}returntiles;}';
        var cltfSrc = srcLet(GMt.checkLayeredTilesFlags);
        var cltfStock = cltfSrc === 'function(x,y,bit){varflags=this.tilesetFlags();returnthis.layeredTiles(x,y).some(function(tileId){return(flags[tileId]&bit)!==0;});}' ||
                        cltfSrc === 'function(x,y,bit){varflags=this.tilesetFlags();returnthis.layeredTiles(x,y).some(tileId=>(flags[tileId]&bit)!==0);}';
        var ttStock = srcLet(GMt.terrainTag) === 'function(x,y){if(this.isValid(x,y)){varflags=this.tilesetFlags();vartiles=this.layeredTiles(x,y);for(vari=0;i<tiles.length;i++){vartag=flags[tiles[i]]>>12;if(tag>0){returntag;}}}return0;}';
        var atSrc = srcLet(GMt.allTiles);
        var atStock = atSrc === 'function(x,y){vartiles=this.tileEventsXy(x,y).map(function(event){returnevent.tileId();});returntiles.concat(this.layeredTiles(x,y));}' ||
                      atSrc === 'function(x,y){vartiles=this.tileEventsXy(x,y).map(event=>event.tileId());returntiles.concat(this.layeredTiles(x,y));}';
        var cpStock = srcLet(GMt.checkPassage) === 'function(x,y,bit){varflags=this.tilesetFlags();vartiles=this.allTiles(x,y);for(vari=0;i<tiles.length;i++){varflag=flags[tiles[i]];if((flag&0x10)!==0)continue;if((flag&bit)===0)returntrue;if((flag&bit)===bit)returnfalse;}returnfalse;}';
        var tfStock = srcLet(GMt.tilesetFlags) === 'function(){vartileset=this.tileset();if(tileset){returntileset.flags;}else{return[];}}';
        var tileFastCnt = 0;
        if (tiStock && ltStock && cltfStock) {
            GMt.checkLayeredTilesFlags = function(x, y, bit) {
                var flags = tfStock ? ($dataTilesets[this._tilesetId] ? $dataTilesets[this._tilesetId].flags : null) : this.tilesetFlags();
                if (!flags) return false;
                var dm = $dataMap, w = dm.width, h = dm.height, data = dm.data, wh = w * h, base = y * w + x;
                return ((flags[data[3 * wh + base] || 0] & bit) !== 0) ||
                       ((flags[data[2 * wh + base] || 0] & bit) !== 0) ||
                       ((flags[data[1 * wh + base] || 0] & bit) !== 0) ||
                       ((flags[data[base] || 0] & bit) !== 0);
            };
            tileFastCnt++;
        }
        if (tiStock && ltStock && ttStock) {
            GMt.terrainTag = function(x, y) {
                if (this.isValid(x, y)) {
                    var flags = tfStock ? ($dataTilesets[this._tilesetId] ? $dataTilesets[this._tilesetId].flags : null) : this.tilesetFlags();
                    if (flags) {
                        var dm = $dataMap, w = dm.width, h = dm.height, data = dm.data, wh = w * h, base = y * w + x;
                        var t = flags[data[3 * wh + base] || 0] >> 12; if (t > 0) return t;
                        t = flags[data[2 * wh + base] || 0] >> 12; if (t > 0) return t;
                        t = flags[data[1 * wh + base] || 0] >> 12; if (t > 0) return t;
                        t = flags[data[base] || 0] >> 12; if (t > 0) return t;
                    }
                }
                return 0;
            };
            tileFastCnt++;
        }
        if (tiStock && ltStock && atStock && cpStock) {
            GMt.checkPassage = function(x, y, bit) {
                var flags = tfStock ? ($dataTilesets[this._tilesetId] ? $dataTilesets[this._tilesetId].flags : null) : this.tilesetFlags();
                if (!flags) return false;
                var tev = this.tileEventsXy(x, y);
                for (var i = 0, n = tev.length; i < n; i++) {
                    var tf = flags[tev[i].tileId()];
                    if ((tf & 0x10) !== 0) continue;
                    if ((tf & bit) === 0) return true;
                    if ((tf & bit) === bit) return false;
                }
                var dm = $dataMap, w = dm.width, h = dm.height, data = dm.data, wh = w * h, base = y * w + x;
                for (var z = 3; z >= 0; z--) {
                    var flag = flags[data[z * wh + base] || 0];
                    if ((flag & 0x10) !== 0) continue;
                    if ((flag & bit) === 0) return true;
                    if ((flag & bit) === bit) return false;
                }
                return false;
            };
            tileFastCnt++;
        }
        if (tileFastCnt > 0) console.log('[logic-fast] zero-alloc Game_Map tile flag queries on (' + tileFastCnt + ')');
    }

    // Zero-alloc QMovement Polygon_Collider.refreshVertices + setBounds (Felvidek):
    // reuses _edges array/objects and mutates center Point in-place instead of
    // allocating ~25,000 objects per 10 seconds while walking.
    if (typeof Polygon_Collider === 'function' && Polygon_Collider.prototype && !window.__hrpgNoQMoveFast) {
        var PCp = Polygon_Collider.prototype;
        var rvStock = srcLet(PCp.refreshVertices) === 'function(){this._edges=[];vari,j;for(i=0,j=this._vertices.length;i<j;i++){varvertex=this._vertices[i];vertex.x=this.x+this._baseVertices[i].x+this.ox;vertex.y=this.y+this._baseVertices[i].y+this.oy;if(i!==0){varprev=this._vertices[i-1];this._edges.push({x1:prev.x,x2:vertex.x,y1:prev.y,y2:vertex.y})}if(i===j-1){varfirst=this._vertices[0];this._edges.push({x1:vertex.x,x2:first.x,y1:vertex.y,y2:first.y})}}this.setBounds();}';
        var sbStock = srcLet(PCp.setBounds) === 'function(){this._xMin=null;this._xMax=null;this._yMin=null;this._yMax=null;for(vari=0;i<this._baseVertices.length;i++){varx=this._baseVertices[i].x;vary=this._baseVertices[i].y;if(this._xMin===null||this._xMin>x){this._xMin=x;}if(this._xMax===null||this._xMax<x){this._xMax=x;}if(this._yMin===null||this._yMin>y){this._yMin=y;}if(this._yMax===null||this._yMax<y){this._yMax=y;}}this.width=Math.abs(this._xMax-this._xMin);this.height=Math.abs(this._yMax-this._yMin);varx1=this._xMin+this.x+this.ox;vary1=this._yMin+this.y+this.oy;this.center=newPoint(x1+this.width/2,y1+this.height/2);}';
        if (rvStock && sbStock) {
            PCp.setBounds = function() {
                var bv = this._baseVertices, bn = bv.length;
                if (bn > 0) {
                    var xMin = bv[0].x, xMax = xMin, yMin = bv[0].y, yMax = yMin;
                    for (var i = 1; i < bn; i++) {
                        var bx = bv[i].x, by = bv[i].y;
                        if (bx < xMin) xMin = bx; else if (bx > xMax) xMax = bx;
                        if (by < yMin) yMin = by; else if (by > yMax) yMax = by;
                    }
                    this._xMin = xMin; this._xMax = xMax; this._yMin = yMin; this._yMax = yMax;
                    this.width = xMax - xMin;
                    this.height = yMax - yMin;
                } else {
                    this._xMin = null; this._xMax = null; this._yMin = null; this._yMax = null;
                    this.width = 0; this.height = 0;
                }
                var cx = (this._xMin || 0) + this.x + this.ox + this.width * 0.5;
                var cy = (this._yMin || 0) + this.y + this.oy + this.height * 0.5;
                if (this.center) { this.center.x = cx; this.center.y = cy; }
                else { this.center = new Point(cx, cy); }
            };
            PCp.refreshVertices = function() {
                var verts = this._vertices, bverts = this._baseVertices, j = verts.length;
                var ox = this.x + this.ox, oy = this.y + this.oy;
                var edges = this._edges;
                if (!edges || edges.length !== j) {
                    edges = new Array(j);
                    for (var k = 0; k < j; k++) edges[k] = { x1: 0, x2: 0, y1: 0, y2: 0 };
                    this._edges = edges;
                }
                for (var i = 0; i < j; i++) {
                    var v = verts[i], bv = bverts[i];
                    v.x = ox + bv.x;
                    v.y = oy + bv.y;
                    if (i > 0) {
                        var prev = verts[i - 1], e = edges[i - 1];
                        e.x1 = prev.x; e.x2 = v.x; e.y1 = prev.y; e.y2 = v.y;
                    }
                }
                if (j > 0) {
                    var last = verts[j - 1], first = verts[0], ef = edges[j - 1];
                    ef.x1 = last.x; ef.x2 = first.x; ef.y1 = last.y; ef.y2 = first.y;
                }
                this.setBounds();
            };
            console.log('[logic-fast] zero-alloc QMovement Polygon_Collider on');
        }
    }

    // Zero-alloc Game_BattlerBase.prototype.states() cache (stock MV allocates a
    // fresh mapped array 70+ times per frame). Validates length + state IDs in O(k)
    // so direct _states mutations by plugins can never read stale entries.
    if (typeof Game_BattlerBase === 'function' && Game_BattlerBase.prototype &&
        typeof Game_BattlerBase.prototype.states === 'function' &&
        srcLet(Game_BattlerBase.prototype.states) === 'function(){returnthis._states.map(function(id){return$dataStates[id];});}' &&
        !window.__hrpgNoStatesCache) {
        var stCacheByBattler = new WeakMap();
        Game_BattlerBase.prototype.states = function() {
            var st = this._states;
            if (!st) return [];
            var n = st.length;
            var c = stCacheByBattler.get(this);
            if (c && c.ids.length === n) {
                var same = true, ids = c.ids;
                for (var i = 0; i < n; i++) {
                    if (ids[i] !== st[i]) { same = false; break; }
                }
                if (same) return c.arr.slice();
            }
            var nIds = new Array(n);
            var nArr = new Array(n);
            for (var j = 0; j < n; j++) {
                var id = st[j];
                nIds[j] = id;
                nArr[j] = $dataStates[id];
            }
            stCacheByBattler.set(this, { ids: nIds, arr: nArr });
            return nArr.slice();
        };
        console.log('[logic-fast] zero-alloc Game_BattlerBase.states cache on');
    }

    // YEP_BuffsStatesCore Sprite_StateAnimation.update: when no state animation
    // is assigned and no flash/hiding timer is active, skip the full
    // Sprite_Animation.update chain (10x/frame in multi-part boss battles).
    if (typeof Sprite_StateAnimation === 'function' && Sprite_StateAnimation.prototype &&
        typeof Sprite_Animation === 'function' && Sprite_Animation.prototype &&
        typeof Sprite_StateAnimation.prototype.update === 'function' &&
        srcLet(Sprite_StateAnimation.prototype.update) === 'function(){Sprite_Animation.prototype.update.call(this);if(this._animation){this.updateLoop();}else{this.opacity=0;}}') {
        var origStateAnimUpd = Sprite_StateAnimation.prototype.update;
        var stockAnimUpdForState = Sprite_Animation.prototype.update;
        var stockSpUpdForState = Sprite.prototype.update;
        Sprite_StateAnimation.prototype.update = function() {
            if (!this._animation && !(this._duration > 0) &&
                !(this._flashDuration > 0) && !(this._screenFlashDuration > 0) &&
                !(this._hidingDuration > 0) &&
                Sprite_Animation.prototype.update === stockAnimUpdForState &&
                (!this._screenFlashSprite || this._screenFlashSprite.update === stockSpUpdForState) &&
                this.children.length <= (this._cellSprites ? this._cellSprites.length + (this._screenFlashSprite ? 1 : 0) : 0)) {
                this.opacity = 0;
                return;
            }
            return origStateAnimUpd.call(this);
        };
        console.log('[logic-fast] idle Sprite_StateAnimation.update skip on');
    }

    // Stock Sprite_Enemy.updateFrame: skip redundant setFrame(0, 0, w, h) calls
    // when frame dimensions are unchanged (8-12x/frame in multi-part battles).
    if (typeof Sprite_Enemy === 'function' && Sprite_Enemy.prototype &&
        typeof Sprite_Battler === 'function' && Sprite_Battler.prototype &&
        typeof Sprite === 'function' && Sprite.prototype &&
        typeof Sprite_Enemy.prototype.updateFrame === 'function' &&
        srcLet(Sprite_Enemy.prototype.updateFrame) === 'function(){Sprite_Battler.prototype.updateFrame.call(this);varframeHeight=this.bitmap.height;if(this._effectType===\'bossCollapse\'){frameHeight=this._effectDuration;}this.setFrame(0,0,this.bitmap.width,frameHeight);}' &&
        srcLet(Sprite_Battler.prototype.updateFrame) === 'function(){}') {
        var stockEnemySetFrame = Sprite.prototype.setFrame;
        Sprite_Enemy.prototype.updateFrame = function() {
            var bm = this.bitmap;
            var bw = bm.width;
            var fh = this._effectType === 'bossCollapse' ? this._effectDuration : bm.height;
            if (this.setFrame === stockEnemySetFrame) {
                var fr = this._frame;
                if (fr && fr.x === 0 && fr.y === 0 && fr.width === bw && fr.height === fh && !this._refreshFrame) {
                    return;
                }
            }
            this.setFrame(0, 0, bw, fh);
        };
        console.log('[logic-fast] Sprite_Enemy.updateFrame unchanged-rect skip on');
    }

    // YEP Base Param Control and Buffs & States Core use eval even for
    // their default arithmetic. Check the plugin bodies once, then compare
    // the live formula string at each calculation. Leave custom formulas,
    // modifiers, stat limits, refresh hooks and the plugin caches alone.
    if (typeof Game_BattlerBase === 'function' && window.Yanfly && Yanfly.Param &&
        Yanfly.Param.BPCFormula && Yanfly.Param.BPCMinimum && Yanfly.Param.BPCMaximum) {
        var bpc = Game_BattlerBase.prototype;
        var rawParam = bpc.param, rawMin = bpc.paramMin, rawMax = bpc.paramMax, rawBuff = bpc.paramBuffRate;
        var matchesBpc = function(fn, length, signature) {
            var text = srcLet(fn), h = 5381;
            if (text.length !== length) return false;
            for (var i = 0; i < length; i++) h = ((h * 33) ^ text.charCodeAt(i)) | 0;
            return (h >>> 0) === signature;
        };
        if (matchesBpc(rawParam, 778, 4184815732) && matchesBpc(rawMin, 360, 1175401785) &&
            matchesBpc(rawMax, 360, 140519993)) {
            bpc.param = function(id) {
                var cache = this._baseParamCache;
                if (cache && cache[id]) return cache[id];
                var code = Yanfly.Param.BPCFormula[id];
                if (code !== '(base + plus) * paramRate * buffRate + flat') return rawParam.call(this, id);
                if (!cache) this._baseParamCache = [];
                var base = this.paramBase(id), plus = this.paramPlus(id);
                var rate = this.paramRate(id), buff = this.paramBuffRate(id), flat = this.paramFlat(id);
                var lo = this.paramMin(id), hi = Math.max(lo, this.paramMax(id)), value;
                try { value = (base + plus) * rate * buff + flat; }
                catch (e) { value = 0; Yanfly.Util.displayError(e, code, 'CUSTOM PARAM FORMULA ERROR'); }
                this._baseParamCache[id] = Math.round(value.clamp(lo, hi));
                return this._baseParamCache[id];
            };
            bpc.paramMin = function(id) {
                var code = Yanfly.Param.BPCMinimum[id];
                if (code !== 'customMin || 1' && code !== 'customMin || 0') return rawMin.call(this, id);
                return Math.ceil(this.customParamMin(id) || (code === 'customMin || 1' ? 1 : 0));
            };
            bpc.paramMax = function(id) {
                var code = Yanfly.Param.BPCMaximum[id], a, e;
                if (code === 'customMax || (user.isActor() ? 9999 : 999999)') { a = 9999; e = 999999; }
                else if (code === 'customMax || (user.isActor() ? 9999 : 9999)') { a = e = 9999; }
                else if (code === 'customMax || (user.isActor() ? 999 : 999)') { a = e = 999; }
                else return rawMax.call(this, id);
                var value = this.customParamMax(id);
                try { value = value || (this.isActor() ? a : e); }
                catch (err) { value = 0; Yanfly.Util.displayError(err, code, 'CUSTOM PARAM MAX FORMULA ERROR'); }
                return Math.ceil(value);
            };
            var bpcBuffOn = false;
            if (matchesBpc(rawBuff, 398, 4051532555)) {
                bpc.paramBuffRate = function(id) {
                    var code = Yanfly.Param.BSCBuffFormula;
                    if (code !== 'this._buffs[paramId] * 0.25 + 1.0') return rawBuff.call(this, id);
                    if (this._cacheParamBuffRate === undefined) this._cacheParamBuffRate = {};
                    if (this._cacheParamBuffRate[id] !== undefined) return this._cacheParamBuffRate[id];
                    var rate;
                    try { rate = this._buffs[id] * 0.25 + 1.0; }
                    catch (err) { rate = 1; Yanfly.Util.displayError(err, code, 'PARAM BUFF RATE FORMULA ERROR'); }
                    this._cacheParamBuffRate[id] = rate;
                    return rate;
                };
                bpcBuffOn = true;
            }
            console.log('[logic-fast] YEP BaseParamControl eval-free default formulas on (buff=' + bpcBuffOn + ')');
        }
    }
}

// Apply once every plugin has loaded: at the first Scene_Boot (or, if a plugin
// replaced Scene_Boot.start without calling it, the first Scene_Map) start.
(function() {
    var bootStart = Scene_Boot.prototype.start;
    Scene_Boot.prototype.start = function() {
        __hrpgApplyLogicFast();
        return bootStart.apply(this, arguments);
    };
    var mapStart = Scene_Map.prototype.start;
    Scene_Map.prototype.start = function() {
        __hrpgApplyLogicFast();
        return mapStart.apply(this, arguments);
    };
    // Memoize DataManager.isDatabaseLoaded() once it returns true so plugins without
    // one-time guards (e.g. Archeia_Steamworks, YED_SideviewBattler, YEP_KeyboardConfig,
    // HIME_SyncSaveData, YEP_TargetCore) do not re-scan the entire database every frame
    // while Scene_Boot waits on images/audio. Reset if loadDatabase() is called again.
    if (typeof DataManager !== 'undefined' &&
        typeof DataManager.isDatabaseLoaded === 'function' &&
        !DataManager.__hrpgDbLoadedMemo) {
        DataManager.__hrpgDbLoadedMemo = true;
        var origDbLoaded = DataManager.isDatabaseLoaded;
        var dbLoadedOnce = false;
        if (typeof DataManager.loadDatabase === 'function') {
            var origLoadDb = DataManager.loadDatabase;
            DataManager.loadDatabase = function() {
                dbLoadedOnce = false;
                return origLoadDb.apply(this, arguments);
            };
        }
        DataManager.isDatabaseLoaded = function() {
            if (dbLoadedOnce) return true;
            var r = origDbLoaded.apply(this, arguments);
            if (r) dbLoadedOnce = true;
            return r;
        };
        console.log('[logic-fast] DataManager.isDatabaseLoaded memo on');
    }

    if (typeof SceneManager !== 'undefined' && typeof SceneManager.run === 'function') {
        var origRun = SceneManager.run;
        SceneManager.run = function(sceneClass) {
            // Vita runtime is Canvas2D: override any plugin (e.g. OMORI) that forces
            // 'webgl' in preferableRendererType() or throws in checkWebGL().
            if (typeof Graphics !== 'undefined' && typeof Graphics.hasWebGL === 'function' && !Graphics.hasWebGL()) {
                SceneManager.preferableRendererType = function() { return 'canvas'; };
                SceneManager.checkWebGL = function() {};
            }
            if (typeof SceneManager.catchException === 'function' && !SceneManager.__hrpgCatchLogged) {
                SceneManager.__hrpgCatchLogged = true;
                var origCatch = SceneManager.catchException;
                SceneManager.catchException = function(e) {
                    console.error('[SceneManager.catchException] ' + (e && e.stack ? e.stack : String(e)));
                    return origCatch.apply(this, arguments);
                };
            }
            return origRun.apply(this, arguments);
        };
    }
})();
