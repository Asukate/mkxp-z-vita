// HardRPG keyboard adapter for RPG Maker MV and MZ (loaded after game plugins).
//
// Never auto-opens any keyboard over Scene_Name: MV/MZ games already have their
// own on-screen character grid. When the player opens HardRPG's custom frosted
// glass keyboard manually and types, plugins like DK_Name_Input.js already
// handle document keypress + Backspace natively; for stock MV/MZ Scene_Name
// without such a plugin, this listener forwards typed characters and Backspace
// into Window_NameEdit without interfering with the game's own grid or Enter.
(function (root) {
  'use strict';
  if (root.__hrpgOskInstalled) return;
  root.__hrpgOskInstalled = true;

  function activeStockNameScene() {
    if (typeof root.SceneManager === 'undefined' || typeof root.Scene_Name === 'undefined') {
      return null;
    }
    var sc = root.SceneManager._scene;
    if (!sc || !(sc instanceof root.Scene_Name) || !sc._editWindow) {
      return null;
    }
    // Games with DK_Name_Input (e.g. Fear & Hunger 1) already listen to
    // document keypress + Backspace themselves; do not double-insert.
    if (typeof root.NameInputManager !== 'undefined') {
      return null;
    }
    return sc;
  }

  if (typeof root.document !== 'undefined' && typeof root.document.addEventListener === 'function') {
    root.document.addEventListener('keypress', function (e) {
      var sc = activeStockNameScene();
      if (!sc) return;
      var ch = (e && typeof e.key === 'string' && e.key.length === 1)
        ? e.key
        : (e && typeof e.charCode === 'number' && e.charCode >= 32 ? String.fromCharCode(e.charCode) : '');
      if (!ch) return;
      try {
        if (typeof sc._editWindow.add === 'function') {
          if (sc._editWindow.add(ch)) {
            if (typeof root.SoundManager !== 'undefined' && root.SoundManager.playOk) {
              root.SoundManager.playOk();
            }
          } else if (typeof root.SoundManager !== 'undefined' && root.SoundManager.playBuzzer) {
            root.SoundManager.playBuzzer();
          }
        }
      } catch (_) {}
    });

    root.document.addEventListener('keydown', function (e) {
      if (!e || e.keyCode !== 8) return;
      var sc = activeStockNameScene();
      if (!sc) return;
      try {
        if (typeof sc._editWindow.back === 'function' && sc._editWindow.back()) {
          if (typeof root.SoundManager !== 'undefined' && root.SoundManager.playCancel) {
            root.SoundManager.playCancel();
          }
        }
      } catch (_) {}
    });
  }
})(typeof window !== 'undefined' ? window : globalThis);
