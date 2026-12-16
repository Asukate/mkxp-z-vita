// HardRPG Crash Rescue & Quick Save for RPG Maker MV and MZ.
//
// Writes background zlib-compressed snapshots via HardRPGRescueNative on map
// transfers, menu opens, periodic safe idle moments, and before battles;
// clears them on manual saves and clean quits; flushes on uncaught JS errors
// or quick exit (L+R+Select / Back to library); and restores when the launcher
// requests Resume (<key>.resume).
(function (root) {
  'use strict';
  if (root.__hrpgRescueInstalled) return;
  if (typeof root.HardRPGRescueNative === 'undefined') return;
  root.__hrpgRescueInstalled = true;

  var N = root.HardRPGRescueNative;
  var GAP_MIN = 10;
  var GAP_TRANSFER_MIN = 3;
  var GAP_PERIODIC_SEC = 30;
  var GAP_MAX = 120;
  // A snapshot runs in one frame. Fear & Hunger 2's ~1 MB of event state
  // takes ~1 s even with the native writer, so expensive snapshots are spaced
  // to about 1% of play time (up to 5 minutes apart) instead of 5%; a map
  // change still takes one after GAP_TRANSFER_MIN.
  var EXPENSIVE_MS = 150;
  var GAP_EXPENSIVE_MAX = 300;
  // Time budget: a snapshot that took longer than EXPENSIVE_MS is only taken
  // again at map changes, while the screen is black (never mid-play: no
  // periodic, menu, battle-start or map-ready copies). If even those take
  // longer than PAUSE_MS twice in a row, rescue pauses for this session and
  // the in-game menu says why. Quick exit (the player's own choice) still
  // takes its copy.
  var PAUSE_MS = 1000;
  var slowTransfers = 0;
  var paused = false;
  var lastWriteMs = 0;
  var lastPeriodicCheckMs = 0;
  var lastCostMs = 0;
  var lastMapId = 0;
  var mapNeedInitialSnap = false;
  var resuming = false;
  var reportedError = false;
  var gameplayHooksInstalled = false;
  var wantResume = !!N.hasResumeRequest();

  function g(name) { return root[name]; }
  function isMz() { return !!(g('Utils') && g('Utils').RPGMAKER_NAME === 'MZ'); }
  function nowSec() { return Math.floor(Date.now() / 1000); }
  function ready() {
    return !!(g('$gameSystem') && g('$gameParty') && g('$gamePlayer') &&
              g('$gameMap') && g('DataManager') && g('JsonEx'));
  }

  function currentScene() {
    var sm = g('SceneManager');
    return sm ? sm._scene : null;
  }

  function isPreTitleMap(mapId) {
    var th = g('TH');
    if (th && th.PreTitleEvents) {
      if (!th.PreTitleEvents.ShownOnce) return true;
      if (!th.PreTitleEvents.UseAsTitle && mapId && mapId === th.PreTitleEvents.MapID) {
        var sc = currentScene();
        var cls = g('Scene_Map');
        if (!sc || !cls || sc.constructor !== cls) return true;
      }
    }
    return false;
  }

  function onMapScene() {
    var sc = currentScene();
    var cls = g('Scene_Map');
    // Strict constructor match excludes pre-title subclasses such as
    // HIME_PreTitleEvents's Scene_PretitleMap (which inherits from Scene_Map).
    if (!cls || !sc || sc.constructor !== cls) return false;
    var map = g('$gameMap');
    var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
    if (mapId <= 0 || isPreTitleMap(mapId)) return false;
    return true;
  }

  function onMenuScene() {
    var sc = currentScene();
    if (!sc) return false;
    var party = g('$gameParty');
    if (party && typeof party.inBattle === 'function' && party.inBattle()) return false;
    var map = g('$gameMap');
    var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
    if (mapId <= 0 || isPreTitleMap(mapId)) return false;
    var names = ['Scene_Menu', 'Scene_Item', 'Scene_Skill', 'Scene_Equip', 'Scene_Status', 'Scene_Options'];
    for (var i = 0; i < names.length; i++) {
      var c = g(names[i]);
      if (c && sc instanceof c) return true;
    }
    return false;
  }

  function messageHasPrompt() {
    var gm = g('$gameMessage');
    if (!gm) return false;
    if (typeof gm.isChoice === 'function' && gm.isChoice()) return true;
    if (typeof gm.isNumberInput === 'function' && gm.isNumberInput()) return true;
    if (typeof gm.isItemChoice === 'function' && gm.isItemChoice()) return true;
    return false;
  }

  function unsafe(allowedCodes) {
    if (!ready()) return true;
    var gm = g('$gameMessage');
    if (gm && typeof gm.isBusy === 'function' && gm.isBusy()) return true;
    var map = g('$gameMap');
    var interp = map && map._interpreter;
    if (interp && typeof interp.isRunning === 'function' && interp.isRunning()) {
      var cmd = typeof interp.currentCommand === 'function' ? interp.currentCommand() : null;
      var code = cmd ? cmd.code : 0;
      var allowTransfer = !!(allowedCodes && allowedCodes.indexOf(201) >= 0);
      var okTransfer = false;
      if (allowTransfer) {
        // performTransfer runs one frame after command201, when _index has
        // already incremented past 201 and _waitMode is 'transfer' (or list ended).
        if (interp._waitMode === 'transfer' || code === 0) {
          okTransfer = true;
        } else if (interp._list && interp._index > 0) {
          var prev = interp._list[interp._index - 1];
          if (prev && prev.code === 201) okTransfer = true;
        }
      }
      if (!okTransfer && (!allowedCodes || allowedCodes.indexOf(code) < 0)) return true;
    }
    return false;
  }

  function mapDisplayName(mapId) {
    try {
      var map = g('$gameMap');
      if (map && typeof map.displayName === 'function') {
        var dn = map.displayName();
        if (dn) return String(dn);
      }
      var infos = g('$dataMapInfos');
      if (infos && infos[mapId] && infos[mapId].name) return String(infos[mapId].name);
    } catch (_) {}
    return '';
  }

  function buildMeta(reason, saveLen) {
    var sys = g('$gameSystem');
    var party = g('$gameParty');
    var player = g('$gamePlayer');
    var map = g('$gameMap');
    var leader = (party && typeof party.leader === 'function') ? party.leader() : null;
    var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
    var playtime = (sys && typeof sys.playtime === 'function') ? (sys.playtime() | 0) : 0;
    var saveEnabled = (sys && typeof sys.isSaveEnabled === 'function') ? !!sys.isSaveEnabled() : true;
    return {
      format: 3,
      engine: isMz() ? 'mz' : 'mv',
      reason: String(reason || 'checkpoint'),
      map_id: mapId,
      map_name: mapDisplayName(mapId),
      x: player ? (player.x | 0) : 0,
      y: player ? (player.y | 0) : 0,
      leader: leader && typeof leader.name === 'function' ? String(leader.name() || '') : '',
      level: leader && typeof leader.level === 'number' ? (leader.level | 0) : 0,
      playtime_s: playtime,
      save_count: sys ? (sys._saveCount | 0) : 0,
      save_disabled: !saveEnabled,
      bytes: saveLen | 0,
      written_at: nowSec()
    };
  }

  // Rewind the deepest active interpreter waiting on 'message' back to its
  // Show Text (101) command so resuming mid-dialogue replays the current line
  // cleanly instead of skipping it.
  function findActiveInterpreter(interp) {
    while (interp && interp._childInterpreter &&
           typeof interp._childInterpreter.isRunning === 'function' &&
           interp._childInterpreter.isRunning()) {
      interp = interp._childInterpreter;
    }
    return interp;
  }

  // Static event lists as references. A running interpreter's _list is the
  // database's own command list ($dataCommonEvents[id].list or a page list
  // of $dataMap); saving it in full made Fear & Hunger 2's snapshot 1.3 MB
  // (90% parallel common-event lists) and its stringify took 0.9-2.5 s in one
  // frame at every transfer, menu open and map-ready checkpoint. The snapshot
  // stores {"__hrpgListRef": "c:<id>"} or "m:<mapId>:<eventId>:<page>"
  // instead, and the resume links the database list back. Lists that are not
  // the database's own array (copies, generated lists) stay inline.
  var LIST_REF = '__hrpgListRef';
  var pendingMapRefs = [];

  // A list read from a save (or a resume) is a copy, not the database's own
  // array, so each interpreter's list is checked against where it came from:
  // its common event, its event's pages, or the common event its parent
  // called. A copy with the same commands is swapped for the database array
  // once (what a fresh setup would have given it); anything else stays inline.
  var noMatch = typeof WeakSet === 'function' ? new WeakSet() : null;

  function sameValue(a, b, depth) {
    if (a === b) return true;
    if (a === null || b === null || typeof a !== 'object' || typeof b !== 'object' || depth > 32) return false;
    if (Array.isArray(a)) {
      if (!Array.isArray(b) || a.length !== b.length) return false;
      for (var i = 0; i < a.length; i++) if (!sameValue(a[i], b[i], depth + 1)) return false;
      return true;
    }
    if (Array.isArray(b)) return false;
    var ka = Object.keys(a), kb = Object.keys(b);
    if (ka.length !== kb.length) return false;
    for (var k = 0; k < ka.length; k++) {
      if (!Object.prototype.hasOwnProperty.call(b, ka[k]) || !sameValue(a[ka[k]], b[ka[k]], depth + 1)) return false;
    }
    return true;
  }

  function sameList(a, b) {
    if (a === b) return true;
    if (!Array.isArray(b) || a.length !== b.length) return false;
    for (var i = 0; i < a.length; i++) {
      var x = a[i], y = b[i];
      if (x === y) continue;
      if (!x || !y || x.code !== y.code || x.indent !== y.indent || !sameValue(x.parameters, y.parameters, 0)) return false;
    }
    return true;
  }

  function commonEventRef(id) {
    var ces = g('$dataCommonEvents'), ce = ces && ces[id | 0];
    return ce ? { ref: 'c:' + (id | 0), list: ce.list } : null;
  }

  // Candidate origins for one interpreter, most likely first.
  function listOrigins(it, parent, owner, kind) {
    var out = [], dm = g('$dataMap'), map = g('$gameMap');
    var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
    if (parent) {
      var pl = parent._list, pi = parent._index | 0;
      if (Array.isArray(pl)) {
        for (var d = 0; d <= 1; d++) {
          var c = pl[pi - d];
          if (c && c.code === 117 && c.parameters) { var r = commonEventRef(c.parameters[0]); if (r) out.push(r); }
        }
      }
      return out;
    }
    if (kind === 'ce' && owner) {
      var rc = commonEventRef(owner._commonEventId);
      if (rc) out.push(rc);
      return out;
    }
    var evId = it._eventId | 0;
    if (evId > 0 && mapId > 0 && dm && dm.events && dm.events[evId] && dm.events[evId].pages) {
      var pages = dm.events[evId].pages, first = owner && owner._pageIndex >= 0 ? owner._pageIndex | 0 : -1;
      if (first < 0 && map._events && map._events[evId]) first = map._events[evId]._pageIndex | 0;
      if (first >= 0 && pages[first]) out.push({ ref: 'm:' + mapId + ':' + evId + ':' + first, list: pages[first].list });
      for (var p = 0; p < pages.length; p++) {
        if (p !== first && pages[p]) out.push({ ref: 'm:' + mapId + ':' + evId + ':' + p, list: pages[p].list });
      }
    }
    if (kind === 'map') {
      var ces = g('$dataCommonEvents');
      if (ces) for (var i = 1; i < ces.length; i++) {
        if (ces[i] && ces[i].trigger === 1) out.push({ ref: 'c:' + i, list: ces[i].list });
      }
    }
    return out;
  }

  function forEachInterpreter(fn) {
    var map = g('$gameMap');
    if (!map) return;
    var visit = function (it, owner, kind) {
      for (var d = 0, parent = null; it && d < 64; d++) {
        fn(it, parent, owner, kind);
        parent = it;
        it = it._childInterpreter;
      }
    };
    visit(map._interpreter, null, 'map');
    var ces = map._commonEvents;
    if (ces) for (var i = 0; i < ces.length; i++) if (ces[i]) visit(ces[i]._interpreter, ces[i], 'ce');
    var evs = map._events;
    if (evs) for (var j = 0; j < evs.length; j++) if (evs[j]) visit(evs[j]._interpreter, evs[j], 'ev');
  }

  // Swaps database lists for refs; returns the undo list.
  function refStaticLists() {
    var undo = [];
    forEachInterpreter(function (it, parent, owner, kind) {
      var list = it._list;
      if (!list || !Array.isArray(list) || list.length < 8) return;
      if (noMatch && noMatch.has(list)) return;
      var origins = listOrigins(it, parent, owner, kind), ref = null;
      for (var i = 0; i < origins.length && !ref; i++) {
        var o = origins[i];
        if (!o.list || !Array.isArray(o.list)) continue;
        if (o.list === list) { ref = o.ref; break; }
        if (sameList(list, o.list)) {
          it._list = list = o.list;  // the copy becomes the database array
          ref = o.ref;
        }
      }
      if (!ref) { if (noMatch) noMatch.add(list); return; }
      undo.push(it, list);
      var marker = {};
      marker[LIST_REF] = ref;
      it._list = marker;
    });
    return undo;
  }

  function undoStaticLists(undo) {
    for (var i = 0; i + 1 < undo.length; i += 2) undo[i]._list = undo[i + 1];
  }

  function resolveListRef(ref, dataMap) {
    var p = String(ref).split(':');
    if (p[0] === 'c') {
      var ces = g('$dataCommonEvents'), ce = ces && ces[p[1] | 0];
      return ce && ce.list ? ce.list : null;
    }
    if (p[0] === 'm' && dataMap && dataMap.events) {
      var ev = dataMap.events[p[2] | 0], pg = ev && ev.pages && ev.pages[p[3] | 0];
      return pg && pg.list ? pg.list : null;
    }
    return null;
  }

  // After JsonEx.parse: common-event refs now; map-event refs once the
  // rescued map's data is loaded (Scene_Map.onMapLoaded).
  function linkListRefs() {
    pendingMapRefs = [];
    forEachInterpreter(function (it) {
      var l = it._list;
      if (!l || Array.isArray(l) || typeof l[LIST_REF] !== 'string') return;
      var ref = l[LIST_REF];
      if (ref.charAt(0) === 'm') {
        pendingMapRefs.push(it, ref);
        return;
      }
      var list = resolveListRef(ref, null);
      if (list) it._list = list;
      else it.clear();
    });
  }

  function linkPendingMapRefs() {
    if (!pendingMapRefs.length) return;
    var map = g('$gameMap'), dm = g('$dataMap');
    var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
    for (var i = 0; i + 1 < pendingMapRefs.length; i += 2) {
      var it = pendingMapRefs[i], ref = pendingMapRefs[i + 1];
      if (it._list === null || Array.isArray(it._list)) continue;
      var list = (ref.split(':')[1] | 0) === mapId ? resolveListRef(ref, dm) : null;
      if (list) it._list = list;
      else it.clear();
    }
    pendingMapRefs = [];
  }

  function makeSnapshot(reason, isBattleStart, rewindMessage) {
    var t0 = Date.now();
    var sys = g('$gameSystem');
    var dm = g('DataManager');
    var jsonEx = g('JsonEx');
    var map = g('$gameMap');
    var interp = map && map._interpreter;
    var activeInterp = rewindMessage ? findActiveInterpreter(interp) : interp;
    var savedCount = sys._saveCount;
    var savedIndex = activeInterp ? activeInterp._index : 0;
    var savedWaitMode = activeInterp ? activeInterp._waitMode : '';
    var savedBgm = sys._bgmOnSave;
    var savedBgs = sys._bgsOnSave;
    var adjustedInterp = false;
    var saveJson = '';
    var listUndo = [];
    try {
      if (isBattleStart) {
        if (activeInterp && typeof activeInterp.isRunning === 'function' &&
            activeInterp.isRunning() && activeInterp._index > 0) {
          activeInterp._index -= 1;
          adjustedInterp = true;
        }
        var bm = g('BattleManager');
        if (bm) {
          if (bm._mapBgm) sys._bgmOnSave = bm._mapBgm;
          if (bm._mapBgs) sys._bgsOnSave = bm._mapBgs;
        }
      } else {
        if (rewindMessage && activeInterp && activeInterp._list &&
            activeInterp._waitMode === 'message' && activeInterp._index > 0) {
          var back = activeInterp._index - 1;
          while (back > 0 && activeInterp._list[back] && activeInterp._list[back].code === 401) {
            back -= 1;
          }
          if (activeInterp._list[back] && activeInterp._list[back].code === 101) {
            activeInterp._index = back;
            activeInterp._waitMode = '';
            adjustedInterp = true;
          }
        }
        if (typeof sys.onBeforeSave === 'function') {
          sys.onBeforeSave();
        }
      }
      listUndo = refStaticLists();
      saveJson = jsonEx.stringify(dm.makeSaveContents());
    } finally {
      undoStaticLists(listUndo);
      sys._saveCount = savedCount;
      if (adjustedInterp && activeInterp) {
        activeInterp._index = savedIndex;
        activeInterp._waitMode = savedWaitMode;
      }
      if (isBattleStart) {
        sys._bgmOnSave = savedBgm;
        sys._bgsOnSave = savedBgs;
      }
    }
    lastCostMs = Math.max(1, Date.now() - t0);
    var meta = buildMeta(reason, saveJson.length);
    var metaJson = JSON.stringify(meta);
    return { saveJson: saveJson, metaJson: metaJson, launcherJson: metaJson, mapId: meta.map_id };
  }

  function maybeCheckpoint(reason, allowedCodes, isBattleStart, allowMenu) {
    if (resuming || paused || !N.enabled()) return;
    if (lastCostMs > EXPENSIVE_MS && reason !== 'transfer') return;
    if (!(onMapScene() || (allowMenu && onMenuScene()))) return;
    if (unsafe(allowedCodes)) return;
    var now = Date.now();
    var map = g('$gameMap');
    var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
    var mapChanged = (reason === 'transfer' && mapId > 0 && mapId !== lastMapId);
    var expensive = lastCostMs > EXPENSIVE_MS;
    var scaled = expensive ? Math.min(GAP_EXPENSIVE_MAX, Math.floor(lastCostMs / 10))
                           : Math.min(GAP_MAX, Math.floor(lastCostMs / 20));
    var gapSec = mapChanged
      ? GAP_TRANSFER_MIN
      : Math.max(reason === 'periodic' ? GAP_PERIODIC_SEC : GAP_MIN, scaled);
    if (lastWriteMs && (now - lastWriteMs) < gapSec * 1000) return;
    try {
      var snap = makeSnapshot(reason, isBattleStart, false);
      if (reason === 'transfer') {
        slowTransfers = lastCostMs > PAUSE_MS ? slowTransfers + 1 : 0;
        if (slowTransfers >= 2) {
          paused = true;
          if (typeof N.setPausedNote === 'function') {
            N.setPausedNote('Paused for this game: its copies took too long and slowed it down. ' +
                            'It turns on again the next time the game starts.');
          }
          if (root.console) console.log('[rescue] paused: map-change copies took ' + lastCostMs + ' ms');
        }
      }
      if (snap && snap.saveJson) {
        lastWriteMs = now;
        lastMapId = snap.mapId || mapId;
        N.flush(snap.saveJson, snap.metaJson, snap.launcherJson);
      }
    } catch (e) {
      if (root.console) console.log('[rescue] checkpoint skipped (' + reason + '): ' + e);
    }
  }

  function quickExit() {
    if (!N.enabled()) return false;
    try {
      // 1. Clean map or in-game menu state: exact live snapshot.
      if ((onMapScene() || onMenuScene()) && !unsafe([])) {
        var snap = makeSnapshot('quick-exit', false, false);
        if (snap && snap.saveJson) {
          lastMapId = snap.mapId || lastMapId;
          if (root.console) console.log('[rescue] quickExit live map=' + snap.mapId + ' bytes=' + snap.saveJson.length);
          return !!N.flushSync(snap.saveJson, snap.metaJson, snap.launcherJson, true, '');
        }
      }
      // 2. Mid-cutscene / mid-dialogue on strict Scene_Map (not inside a choice/input prompt):
      //    capture the current map + interpreter state so long intros (e.g. Termina) never lose progress.
      if (onMapScene() && ready() && !messageHasPrompt()) {
        var evSnap = makeSnapshot('quick-exit-event', false, true);
        if (evSnap && evSnap.saveJson) {
          lastMapId = evSnap.mapId || lastMapId;
          if (root.console) console.log('[rescue] quickExit event map=' + evSnap.mapId + ' bytes=' + evSnap.saveJson.length);
          return !!N.flushSync(evSnap.saveJson, evSnap.metaJson, evSnap.launcherJson, true, '');
        }
      }
      // 3. Battle, choice prompt, or title: commit latest safe checkpoint if any.
      return !!N.flushSync('', '', '', true, '');
    } catch (e) {
      if (root.console) console.log('[rescue] quickExit error: ' + e);
      try { return !!N.flushSync('', '', '', true, ''); } catch (_) {}
    }
    return false;
  }

  function reportError(err) {
    if (reportedError) return;
    reportedError = true;
    var msg = '';
    try {
      if (err && typeof err === 'object') {
        msg = (err.name ? err.name + ': ' : '') + (err.message || String(err));
        if (err.stack) msg += '\n' + String(err.stack).slice(0, 600);
      } else {
        msg = String(err || 'Unknown JavaScript error');
      }
    } catch (_) {
      msg = 'JavaScript error';
    }
    try {
      N.flushSync('', '', '', false, msg);
    } catch (_) {}
  }

  function performResume() {
    resuming = true;
    try {
      var payload = N.readRescue();
      if (!payload || !payload.saveJson || !payload.metaJson) {
        throw new Error('Empty rescue payload');
      }
      restorePayload(payload, 'resumed');
      resuming = false;
      return true;
    } catch (e) {
      resuming = false;
      if (root.console) console.log('[rescue] resume failed: ' + (e && e.stack ? e.stack : e));
      try { N.writeFailed(String(e)); } catch (_) {}
      try { g('DataManager').createGameObjects(); } catch (_) {}
      return false;
    }
  }

  // Puts a snapshot (crash copy or save state) in place of the running game
  // and goes to its map, as the game's own Load does.
  function restorePayload(payload, what) {
      var meta = JSON.parse(payload.metaJson);
      // Reject stale pre-title checkpoints saved by older builds (e.g. HIME_PreTitleEvents Map 72).
      var th = g('TH');
      if (th && th.PreTitleEvents && !th.PreTitleEvents.UseAsTitle &&
          meta && meta.map_id && meta.map_id === th.PreTitleEvents.MapID) {
        throw new Error('Stale pre-title map checkpoint (' + meta.map_id + ')');
      }
      if (th && th.PreTitleEvents) th.PreTitleEvents.ShownOnce = true;

      var dm = g('DataManager');
      var jsonEx = g('JsonEx');
      dm.createGameObjects();
      dm.extractSaveContents(jsonEx.parse(payload.saveJson));
      linkListRefs();
      if (typeof dm.correctDataErrors === 'function') dm.correctDataErrors();
      var sys = g('$gameSystem');
      var player = g('$gamePlayer');
      var map = g('$gameMap');
      var ds = g('$dataSystem');
      var mapId = (map && typeof map.mapId === 'function') ? (map.mapId() | 0) : 0;
      if (mapId <= 0) {
        throw new Error('Invalid rescued mapId=' + mapId);
      }
      if (sys && typeof meta.save_count === 'number') sys._saveCount = meta.save_count;
      if (sys && typeof sys.onAfterLoad === 'function') sys.onAfterLoad();
      if (sys && ds && player && map && sys.versionId() !== ds.versionId) {
        if (typeof player.reserveTransfer === 'function') {
          player.reserveTransfer(mapId, player.x, player.y);
          if (typeof player.requestMapReload === 'function') player.requestMapReload();
        }
      }
      lastMapId = mapId;
      g('SceneManager').goto(g('Scene_Map'));
      if (root.console) {
        console.log('[rescue] ' + what + ' map=' + mapId + ' at ' +
                    (player ? (player.x + ',' + player.y) : '?') +
                    ' reason=' + (meta.reason || '?'));
      }
  }

  // ---- Save anywhere (in-game menu, see cheats.js) -------------------------
  // Save states are HardRPG's own files, apart from the game's saves: saving
  // ignores the game's no-save rules and never touches its save slots.
  function canSaveState() {
    if (!ready() || typeof N.writeState !== 'function') return 'Save states are not available in this game.';
    var party = g('$gameParty');
    if (party && typeof party.inBattle === 'function' && party.inBattle()) return 'Save on the map, not during a battle.';
    var map = g('$gameMap');
    if (!map || typeof map.mapId !== 'function' || (map.mapId() | 0) <= 0) return 'Start or load a game first.';
    var sc = currentScene();
    var bad = ['Scene_Boot', 'Scene_Title', 'Scene_Gameover', 'Scene_Battle'];
    for (var i = 0; i < bad.length; i++) {
      var C = g(bad[i]);
      if (C && sc instanceof C) return 'Start or load a game first.';
    }
    return '';
  }
  function saveState(slot) {
    var why = canSaveState();
    if (why) return {ok: false, why: why};
    var snap = makeSnapshot('state', false, true);
    if (!snap || !snap.saveJson) return {ok: false, why: 'The game could not be copied.'};
    if (!N.writeState(slot, snap.saveJson, snap.metaJson)) return {ok: false, why: 'The memory card could not be written.'};
    return {ok: true, meta: JSON.parse(snap.metaJson)};
  }
  function stateInfo(slot) {
    if (typeof N.stateMeta !== 'function') return null;
    try { var m = N.stateMeta(slot); return m ? JSON.parse(m) : null; } catch (_) { return null; }
  }
  // A blank scene between the running game and the loaded state. The loaded
  // game objects go in only once the old scene has terminated: the old map
  // keeps updating (and Scene_Map.terminate updates its spriteset once more)
  // until the scene change, and its sprites must never see the new $gameMap
  // (F&H2: GALV layer sprites of the old map read the new map's layer list,
  // TypeError 'graphic').
  var pendingLoad = null, LoadScene = null;
  function loadScene() {
    if (LoadScene) return LoadScene;
    var Base = g('Scene_Base');
    LoadScene = function () { this.initialize.apply(this, arguments); };
    LoadScene.prototype = Object.create(Base.prototype);
    LoadScene.prototype.constructor = LoadScene;
    LoadScene.prototype.start = function () {
      Base.prototype.start.call(this);
      var job = pendingLoad;
      pendingLoad = null;
      if (!job) { g('SceneManager').goto(g('Scene_Map')); return; }
      resuming = true;
      try {
        restorePayload(job.payload, 'loaded state ' + job.slot);
        lastWriteMs = Date.now();
      } catch (e) {
        if (root.console) console.log('[rescue] state ' + job.slot + ' load failed: ' + (e && e.stack ? e.stack : e));
        // The running game is already gone: start from the title.
        try { g('DataManager').createGameObjects(); } catch (_) {}
        g('SceneManager').goto(g('Scene_Title'));
      } finally {
        resuming = false;
      }
    };
    return LoadScene;
  }
  // Runs from a scene's update (never inside the menu): leaves a battle or
  // menu as the game's own Load would.
  function loadState(slot) {
    var payload = typeof N.readState === 'function' ? N.readState(slot) : null;
    if (!payload || !payload.saveJson || !payload.metaJson) return false;
    try { JSON.parse(payload.metaJson); } catch (_) { return false; }
    var am = g('AudioManager');
    if (am && typeof am.stopAll === 'function') am.stopAll();
    var bm = g('BattleManager');
    if (bm && g('$gameParty') && g('$gameParty').inBattle && g('$gameParty').inBattle()) bm._phase = '';
    pendingLoad = {payload: payload, slot: slot};
    g('SceneManager').goto(loadScene());
    return true;
  }

  // Install gameplay hooks AFTER all game plugins have loaded so plugins that
  // wrap performTransfer/callBattle/saveGame/Scene_Map do not bypass us.
  function installGameplayHooksOnce() {
    if (gameplayHooksInstalled) return;
    gameplayHooksInstalled = true;

    // 1. Map transfer checkpoint.
    if (typeof root.Game_Player !== 'undefined' && root.Game_Player.prototype &&
        typeof root.Game_Player.prototype.performTransfer === 'function') {
      var origTransfer = root.Game_Player.prototype.performTransfer;
      root.Game_Player.prototype.performTransfer = function () {
        var wasTransferring = typeof this.isTransferring === 'function' ? this.isTransferring() : true;
        origTransfer.apply(this, arguments);
        if (wasTransferring) {
          mapNeedInitialSnap = true;
          maybeCheckpoint('transfer', [201], false, false);
        }
      };
    }

    // 2. Scene_Map start + low-overhead periodic safe checkpoint.
    if (typeof root.Scene_Map !== 'undefined' && root.Scene_Map.prototype) {
      if (typeof root.Scene_Map.prototype.onMapLoaded === 'function') {
        var origOnMapLoaded = root.Scene_Map.prototype.onMapLoaded;
        root.Scene_Map.prototype.onMapLoaded = function () {
          if (pendingMapRefs.length) linkPendingMapRefs();
          return origOnMapLoaded.apply(this, arguments);
        };
      }
      if (typeof root.Scene_Map.prototype.start === 'function') {
        var origMapStart = root.Scene_Map.prototype.start;
        root.Scene_Map.prototype.start = function () {
          origMapStart.apply(this, arguments);
          if (onMapScene()) mapNeedInitialSnap = true;
        };
      }
      if (typeof root.Scene_Map.prototype.update === 'function') {
        var origMapUpdate = root.Scene_Map.prototype.update;
        root.Scene_Map.prototype.update = function () {
          origMapUpdate.apply(this, arguments);
          if (!resuming && N.enabled()) {
            var now = Date.now();
            if (mapNeedInitialSnap && now - lastPeriodicCheckMs >= 1000) {
              lastPeriodicCheckMs = now;
              if (onMapScene() && !unsafe([])) {
                var p = g('$gamePlayer');
                if (!p || !p.isTransferring || !p.isTransferring()) {
                  mapNeedInitialSnap = false;
                  maybeCheckpoint('map-ready', [], false, false);
                }
              }
            } else if (now - lastPeriodicCheckMs >= 5000) {
              lastPeriodicCheckMs = now;
              maybeCheckpoint('periodic', [], false, false);
            }
          }
        };
      }
      // 3. Battle start checkpoint.
      if (typeof root.Scene_Map.prototype.callBattle === 'function') {
        var origCallBattle = root.Scene_Map.prototype.callBattle;
        root.Scene_Map.prototype.callBattle = function () {
          maybeCheckpoint('battle', [301], true, false);
          return origCallBattle.apply(this, arguments);
        };
      }
    }

    // 4. Menu open checkpoint (clean map state, even in games without manual save).
    if (typeof root.Scene_Menu !== 'undefined' && root.Scene_Menu.prototype &&
        typeof root.Scene_Menu.prototype.start === 'function') {
      var origMenuStart = root.Scene_Menu.prototype.start;
      root.Scene_Menu.prototype.start = function () {
        origMenuStart.apply(this, arguments);
        maybeCheckpoint('menu', [], false, true);
      };
    }

    // 5. Clear rescue on manual save.
    if (typeof root.DataManager !== 'undefined') {
      if (typeof root.DataManager.saveGameWithoutRescue === 'function') {
        var origSaveMv = root.DataManager.saveGameWithoutRescue;
        root.DataManager.saveGameWithoutRescue = function () {
          var ok = origSaveMv.apply(this, arguments);
          if (ok) {
            lastWriteMs = Date.now();
            try { N.clear(); } catch (_) {}
          }
          return ok;
        };
      } else if (typeof root.DataManager.saveGame === 'function') {
        var origSaveMz = root.DataManager.saveGame;
        root.DataManager.saveGame = function () {
          var res = origSaveMz.apply(this, arguments);
          if (res && typeof res.then === 'function') {
            return res.then(function (v) {
              lastWriteMs = Date.now();
              try { N.clear(); } catch (_) {}
              return v;
            });
          }
          return res;
        };
      }
    }

    // 6. Error & clean exit hooks.
    if (typeof root.SceneManager !== 'undefined') {
      if (typeof root.SceneManager.catchException === 'function') {
        var origCatch = root.SceneManager.catchException;
        root.SceneManager.catchException = function (e) {
          reportError(e);
          return origCatch.apply(this, arguments);
        };
      }
      if (typeof root.SceneManager.exit === 'function') {
        var origExit = root.SceneManager.exit;
        root.SceneManager.exit = function () {
          try { N.clear(); } catch (_) {}
          return origExit.apply(this, arguments);
        };
      }
    }
  }

  // ---- Boot hook (runs after PluginManager.setup in both MV and MZ) ---------
  if (typeof root.Scene_Boot !== 'undefined' && root.Scene_Boot.prototype) {
    if (isMz() && typeof root.Scene_Boot.prototype.startNormalGame === 'function') {
      var origStartNormal = root.Scene_Boot.prototype.startNormalGame;
      root.Scene_Boot.prototype.startNormalGame = function () {
        installGameplayHooksOnce();
        if (wantResume) {
          wantResume = false;
          if (typeof this.checkPlayerLocation === 'function') this.checkPlayerLocation();
          if (performResume()) {
            if (typeof this.updateDocumentTitle === 'function') this.updateDocumentTitle();
            return;
          }
        }
        return origStartNormal.apply(this, arguments);
      };
    } else if (typeof root.Scene_Boot.prototype.start === 'function') {
      var origBootStart = root.Scene_Boot.prototype.start;
      root.Scene_Boot.prototype.start = function () {
        installGameplayHooksOnce();
        if (wantResume) {
          wantResume = false;
          // Ensure MV fast-logic / tilemap hooks still install on Quick Resume.
          if (typeof root.__hrpgApplyLogicFast === 'function') {
            try { root.__hrpgApplyLogicFast(); } catch (e) {
              if (root.console) console.log('[rescue] applyLogicFast warning: ' + e);
            }
          }
          if (typeof root.Scene_Base !== 'undefined') {
            root.Scene_Base.prototype.start.call(this);
          }
          if (typeof root.SoundManager !== 'undefined' && root.SoundManager.preloadImportantSounds) {
            root.SoundManager.preloadImportantSounds();
          }
          if (performResume()) {
            if (typeof this.updateDocumentTitle === 'function') this.updateDocumentTitle();
            return;
          }
        }
        return origBootStart.apply(this, arguments);
      };
    }
  } else {
    installGameplayHooksOnce();
  }

  root.HardRPGRescue = {
    quickExit: quickExit,
    report: reportError,
    canSaveState: canSaveState,
    saveState: saveState,
    loadState: loadState,
    stateInfo: stateInfo
  };
})(typeof window !== 'undefined' ? window : globalThis);
