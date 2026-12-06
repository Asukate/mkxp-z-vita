/* Isolated stock MZ fixture only: shop UI, persistence, and real battle actions. */
(function () {
    const fs = require('fs'), checks = [], actions = [];
    let phase = 'boot', error = null, tick = 0, frame = 0, last = 0, seed = 12345;
    let actorId, itemId, skillId, weaponId, beforeShop, battleResult = null;
    function check(value, label) { if (!value) throw Error(label); checks.push(label); }
    function actor() { return $gameActors.actor(actorId); }
    function started(scene) {
        return !!(scene && (typeof scene.isStarted === 'function' ? scene.isStarted() : SceneManager._sceneStarted));
    }
    function fading(scene) {
        return !!(scene && (typeof scene.isFading === 'function' ? scene.isFading() : scene._fadeDuration > 0));
    }
    function init() {
        Math.random = function () { seed = (Math.imul(seed, 1664525) + 1013904223) | 0; return (seed >>> 0) / 4294967296; };
        actorId = $gameParty.leader().actorId();
        for (const a of $gameParty.members().slice()) if (a.actorId() !== actorId) $gameParty.removeActor(a.actorId());
        const a = actor(); a.recoverAll();
        const item = $dataItems.find(i => i && i.price > 0 && i.effects.some(e => e.code === 11 && (e.value1 > 0 || e.value2 > 0)));
        const skillTypes = a.skillTypes ? a.skillTypes() : a.addedSkillTypes();
        const skill = $dataSkills.find(s => s && skillTypes.includes(s.stypeId) && s.scope === 1 && s.damage.type === 1 && s.hitType === 2 && s.mpCost > 0 && s.mpCost <= a.mmp);
        const weapon = $dataWeapons.find(w => w && a.canEquip(w) && !a.weapons().includes(w));
        check(item && skill && weapon, 'fixture has healing item, affordable magic, and alternate weapon');
        itemId = item.id; skillId = skill.id; weaponId = weapon.id;
        $gameParty.gainItem(item, 2); a.setHp(1);
        const heal = new Game_Action(a); heal.setItem(itemId); a.useItem(item); heal.apply(a);
        check(a.hp > 1 && $gameParty.numItems(item) === 1, 'item heals and is consumed');
        $gameParty.gainItem(weapon, 1); a.changeEquip(0, weapon);
        check(a.weapons().includes(weapon) && $gameParty.numItems(weapon) === 0, 'equipment transfers from inventory');
        a.learnSkill(skillId); a.addState(2);
        check(a.isStateAffected(2), 'status can be applied');
        $gameVariables.setValue(1, 314159); $gameSwitches.setValue(1, true);
        $gameParty.gainGold(2000 - $gameParty.gold()); beforeShop = $gameParty.numItems(item);
        phase = 'shop'; SceneManager.push(Scene_Shop);
        SceneManager.prepareNextScene([[0, itemId, 0, 0]], false);
    }
    function saveRoundtrip() {
        phase = 'saving';
        const expected = {gold: $gameParty.gold(), items: $gameParty.numItems($dataItems[itemId]),
            weapon: actor().weapons()[0].id, hp: actor().hp, map: $gameMap.mapId()};
        Promise.resolve(DataManager.saveGame(91)).then(value => {
            check(value !== false, 'save promise completed');
            $gameVariables.setValue(1, 0); $gameSwitches.setValue(1, false);
            $gameParty.gainGold(99); actor().setHp(1); actor().removeState(2);
            return DataManager.loadGame(91);
        }).then(value => {
            check(value !== false, 'load promise completed');
            check($gameVariables.value(1) === 314159 && $gameSwitches.value(1), 'save restores variables and switches');
            check($gameParty.gold() === expected.gold && $gameParty.numItems($dataItems[itemId]) === expected.items,
                'save restores gold and inventory');
            check(actor().hp === expected.hp && actor().isStateAffected(2) && actor().weapons()[0].id === expected.weapon,
                'save restores HP, status, and equipment');
            check($gameMap.mapId() === expected.map, 'save restores map');
            actor().recoverAll(); phase = 'victory';
            BattleManager.setup(1, false, false);
            SceneManager.push(Scene_Battle);
        }).catch(e => { error = String(e) + '\n' + String(e.stack || ''); phase = 'error'; });
    }
    const startAction = BattleManager.startAction;
    BattleManager.startAction = function () {
        const a = this._subject.currentAction(), item = a.item();
        const mpBefore = this._subject.mp, actorAction = this._subject.isActor();
        actions.push({phase: phase, actor: this._subject.isActor(), item: item.id, skill: DataManager.isSkill(item)});
        if (actions.length > 256) throw Error('battle action limit');
        const value = startAction.apply(this, arguments);
        if (actorAction && phase === 'victory' && item.id === skillId && DataManager.isSkill(item))
            check(this._subject.mp === mpBefore - this._subject.skillMpCost(item), 'battle skill pays MP cost');
        return value;
    };
    const endBattle = BattleManager.endBattle;
    BattleManager.endBattle = function (result) {
        battleResult = result;
        return endBattle.apply(this, arguments);
    };
    const caught = SceneManager.catchException;
    SceneManager.catchException = function (e) {
        error = String(e) + '\n' + String(e.stack || ''); phase = 'error';
        write(); return caught.apply(this, arguments);
    };
    function write() {
        const scene = SceneManager._scene, wins = scene && scene._windowLayer ? scene._windowLayer.children : [];
        fs.writeFileSync('ux0:/data/gameplay_state.json', JSON.stringify({tick: ++tick, frame: frame,
            phase: phase, error: error, checks: checks, actions: actions, skillId: skillId,
            skillType: skillId ? $dataSkills[skillId].stypeId : null,
            scene: scene ? scene.constructor.name : 'none', battleResult: battleResult,
            ready: !!(started(scene) && !fading(scene)),
            keysDown: Object.keys(Input._currentState).filter(k => Input._currentState[k]),
            text: globalThis.$gameMessage ? $gameMessage._texts.join('\n') : '',
            windows: wins.filter(w => w.active && w.visible).map(w => ({name: w.constructor.name, open: w.openness,
                index: w.index ? w.index() : w._index, cols: w.maxCols ? w.maxCols() : 1,
                list: w._list || [], data: Array.isArray(w._data) ? w._data.map(d => d && d.id) : []}))}));
    }
    const update = SceneManager.updateMain;
    SceneManager.updateMain = function () {
        const value = update.apply(this, arguments); frame++;
        try {
            const scene = this._scene;
            const readyMap = scene instanceof Scene_Map && started(scene) && !fading(scene) && !this.isSceneChanging();
            if (phase === 'victory' && scene instanceof Scene_Gameover)
                throw Error('Victory fixture lost its battle; check test party balance');
            if (phase === 'boot' && readyMap) init();
            else if (phase === 'shop' && $gameParty.numItems($dataItems[itemId]) > beforeShop) {
                check($gameParty.numItems($dataItems[itemId]) === beforeShop + 1 && $gameParty.gold() === 2000 - $dataItems[itemId].price,
                    'shop UI purchases one item at database price'); phase = 'leave-shop';
            } else if (phase === 'leave-shop' && readyMap) saveRoundtrip();
            else if (phase === 'victory' && readyMap && battleResult !== null) {
                check(battleResult === 0, 'battle ends in victory');
                check(actions.some(a => a.actor && a.phase === 'victory' && a.skill && a.item === skillId), 'battle executes selected magic skill');
                check(actions.some(a => a.actor && a.phase === 'victory' && a.skill && a.item === 1), 'battle executes attack');
                actor().recoverAll(); actor().addParam(3, 1 - actor().def); actor().setHp(1);
                phase = 'defeat'; battleResult = null;
                BattleManager.setup(1, false, false); SceneManager.push(Scene_Battle);
            } else if (phase === 'defeat' && scene instanceof Scene_Gameover && started(scene) && !fading(scene)) {
                check(actions.some(a => !a.actor && a.phase === 'defeat'), 'enemy acts in defeat battle');
                check(actor().isDead(), 'enemy damage leads to game over'); phase = 'complete';
            }
        } catch (e) { error = String(e) + '\n' + String(e.stack || ''); phase = 'error'; }
        if (Date.now() - last >= 250) { last = Date.now(); write(); }
        return value;
    };
})();
