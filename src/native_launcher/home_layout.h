#pragma once
#include <algorithm>
#include <cmath>

// Geometry of the home screen, shared by drawing (view) and touch (ui).
namespace hardrpg {
namespace homeLayout {
constexpr int topHeight = 62;
// Top bar, right to left: settings gear, battery, clock, About.
constexpr int gearX = 896, aboutX = 696, topIconY = 2, topIcon = 58;
// Toolbar row: buttons 50 px, icons 31 px.
constexpr int barY = 66, barH = 50;
constexpr int viewX = 14, addX = 70, addW = 170, searchX = 840, filterX = 896, barIcon = 50;
constexpr int tabH = 40, tabPad = 38;
// Carousel.
constexpr int cardW = 154, cardH = 231, cardGap = 172, cardPush = 52;
constexpr int shelfX = 480, shelfY = 284, detailsShelfX = 182, detailsShelfY = 280;
constexpr double focusScale = 1.4, detailsScale = 1.25;
constexpr int captionY = 457;
// Grid.
constexpr int gridCols = 5, gridGapX = 22, gridGapY = 18, gridTop = 150, gridLabel = 22;
constexpr int gridRowH = cardH + gridLabel + gridGapY;
constexpr int gridX = (960 - (gridCols * cardW + (gridCols - 1) * gridGapX)) / 2;
// List: one row per game, names only.
constexpr int listX = 36, listW = 960 - 2 * listX, listTop = 126, listRowH = 37, listRows = 10;
constexpr int listBottom = listTop + listRowH * listRows;
constexpr int listSizeRight = listX + listW - 14 - 110; // sizes end here, left of the engines
// Details panel; its Play and Options buttons sit under the cover.
constexpr int detailsX = 344, detailsY = 70, detailsBottom = 494;
constexpr int playX = 33, playY = 434, playW = 129, optionsX = 170, optionsW = 161, buttonH = 51;
// Its screenshots, four across along the bottom of the panel.
constexpr int shotW = 135, shotH = 76, shotGap = 12, shotY = detailsBottom - shotH;
constexpr int progressW = 4 * shotW + 3 * shotGap, progressH = 48;
inline int progressY(bool screenshots) { return (screenshots ? shotY - 10 : detailsBottom) - progressH; }
// Side panel (filter) and options menu.
constexpr int panelX = 490, panelY = 120, panelW = 470, panelRowH = 33;
constexpr int menuX = 612, menuY = 150, menuW = 290, menuRowH = 44;
// Hint bar.
constexpr int hintsY = 502;
// Sheets (every screen but home): a header, then rows in one centred column.
// Seven rows show at a time; RTP rows are taller (two lines), browser rows
// shorter.
constexpr int sheetX = 130, sheetW = 700, sheetTitleY = 72, sheetTop = 151, sheetRowH = 42, sheetRows = 7;
constexpr int rtpRowH = 54, browserRowH = 40, browserRows = 8;
// The achievements page: a header with the cover, the counts and a progress
// bar, then the list in two sections (unlocked, then locked), each under a
// heading, scrolling between the header and the hint bar.
constexpr int achX = 16, achW = 928, achCoverW = 80, achCoverH = 120, achHeaderY = 70;
constexpr int achTextX = achX + achCoverW + 18, achBarY = 140, achBarH = 50;
constexpr int achListTop = 202, achListBottom = hintsY - 4, achSectionH = 34, achRowH = 64, achIcon = 50;
// Where entry i starts in the list (0 at the top of the first heading), with
// the first `unlocked` entries in the first section; i == total is the end.
inline int achievementRowY(int i, int unlocked, int total) {
  int y = unlocked > 0 ? achSectionH : 0;
  if (i < unlocked)
    return y + i * achRowH;
  y += unlocked * achRowH + (total > unlocked ? achSectionH : 0);
  return y + (i - unlocked) * achRowH;
}
// The Storage page: a card for each device with its bar, then the games.
constexpr int storageCardY = 132, storageCardH = 82, storageCardGap = 12, storageTop = 226;
constexpr int storageRowH = 54, storageRowsShown = 5, storageBarX = 560, storageBarW = 220;
// Over a running game the sheets use the whole width and taller rows with
// bigger text, easier to read over the game and to hit with a thumb. Seven
// rows still fit, so scrolling is the same.
struct SheetGeom {
  int x, w, top, rowH;
};
constexpr int wideSheetX = 16, wideSheetW = 928, wideSheetTitleY = 64, wideSheetTop = 132, wideSheetRowH = 48;
constexpr int wideRtpRowH = 56, keysRowsShown = 5;
// The menu over a running game (its first page): six taller rows; its help
// is one line just above the hint bar.
constexpr int inGameMenuRowH = 56, inGameMenuFooterY = hintsY - 26;
constexpr int rescueRowW = 520, rescuePreviewGap = 24, rescuePreviewH = 288;
// The "What's new" picture: text lines it covers (25 px each).
constexpr int newsBannerLines = 8;
// Seven rows (with Cheats) are a little shorter, eight (with Save anywhere)
// shorter still, so they still end above the help.
inline int inGameMenuRowHeight(int rows) { return rows > 7 ? 43 : rows > 6 ? 49 : inGameMenuRowH; }
inline SheetGeom sheetGeom(bool wide) {
  return wide ? SheetGeom{wideSheetX, wideSheetW, wideSheetTop, wideSheetRowH} : SheetGeom{sheetX, sheetW, sheetTop, sheetRowH};
}
// Artwork chooser: a row per kind (cover, background, logo), thumbnails left
// to right with the source named underneath.
constexpr int pickerX = 168, pickerGap = 16, pickerLabel = 18;
inline void pickerSlot(int kind, int i, int &x, int &y, int &w, int &h) {
  static const int ws[3] = {80, 144, 144}, hs[3] = {120, 81, 54}, ys[3] = {118, 274, 391};
  w = ws[kind];
  h = hs[kind];
  x = pickerX + i * (w + pickerGap);
  y = ys[kind];
}

// Where card i sits when the carousel is at position p, blended between the
// centred shelf (amount 0) and the details layout (amount 1).
struct CardRect {
  double x, y, w, h;
  double nearness; // 1 for the focused card, 0 one card away or more
};
// side moves the shelf into the left half while the filter panel is open.
constexpr int sideShelfX = 245;
inline CardRect card(int i, double p, double amount, double side = 0) {
  double cx = shelfX + (detailsShelfX - shelfX) * amount, cy = shelfY + (detailsShelfY - shelfY) * amount;
  cx += (sideShelfX - cx) * side;
  double fs = focusScale + (detailsScale - focusScale) * amount;
  double d = i - p, ad = std::fabs(d), near = std::max(0.0, 1 - ad);
  double scale = 1 + (fs - 1) * near;
  double centre = cx + d * cardGap + (d > 0 ? 1 : d < 0 ? -1 : 0) * std::min(ad, 1.0) * cardPush;
  double w = cardW * scale, h = cardH * scale;
  return {centre - w / 2, cy + (1 - near) * 10 - h / 2, w, h, near};
}
inline bool inside(int x, int y, int rx, int ry, int rw, int rh) {
  return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}
} // namespace homeLayout
} // namespace hardrpg
