(function() {
  var w = SceneManager._scene && SceneManager._scene._commandWindow;
  if (!w) return 'no cmd window';
  var bmp = w.contents;
  var ctx = bmp._context;
  return 'contentsW=' + bmp.width + ' contentsH=' + bmp.height +
    ' font=' + ctx.font +
    ' fontFace=' + bmp.fontFace +
    ' fontSize=' + bmp.fontSize +
    ' outlineWidth=' + bmp.outlineWidth;
})();
