#ifndef COMMON_KEYBOARD_H
#define COMMON_KEYBOARD_H

#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <XPT2046_Touchscreen.h>
#include <string.h>
#include "common.h"

// ==========================================
// Simple on-screen keyboard for password entry
// on the CYD touch display.
//
// Layout:
//   Row 1: letter keys (a-z, or A-Z in caps,
//          0-9 in numbers, symbols in sym mode)
//          Password entry has all symbols, in 3 rows.
//   Row 2: mode buttons "abc" "caps" "123" "sym"
//          + backspace (arrow icon) + OK
//
// Only one of abc/caps/123/sym is active at a
// time; the active button is black text on a
// white background.
//
// Usage:
//   CydKbState kb;
//   cydKeyboardBegin(tft, ts, kb, 0, 70, 320, 170);
//
//   ...in loop():
//   int event = cydKeyboardUpdate(tft, ts, kb);
//   if (event == 1)  { /* OK pressed, read cydKeyboardBuffer() */ }
//
// cydKeyboardBuffer() holds the current text (max 64 chars).
// ==========================================

#define CYD_KB_MAX_LEN 64

extern char cydKeyboardBuffer[CYD_KB_MAX_LEN + 1];

enum CydKbMode { KB_MODE_ABC, KB_MODE_CAPS, KB_MODE_NUM, KB_MODE_SYM };

struct CydKbState {
  int x, y, width, height;
  CydKbMode mode;
  bool wasTouched;
  bool allSymbols;
};

namespace cyd_kb {

const int KEY_GAP = 4;

struct Key {
  char label[8];   // displayed text
  char insert;     // character appended to buffer ('\0' = mode/action key)
  uint8_t action;  // 0 = none/OK, 1 = backspace, 2 = mode switch
  CydKbMode actionMode;
  int x, y, w, h;
  bool active;     // mode buttons: currently selected
};

Key keys[40];
int keyCount = 0;

const char LOWER[] = "abcdefghijklmnopqrstuvwxyz";
const char DIGITS[] = "0123456789";
const char SYMS[] = "!@#$%^&*()";
// Every ASCII symbol. With the 7 keys of the mode row this fits in keys[].
const char ALL_SYMS[] = "!@#$%^&*()-_=+[]{}\\|;:'\",.<>/?`~";
const int ALL_SYMS_PER_ROW = 11;

// Characters for the letter row based on mode.
const char* rowChars(const CydKbState& kb) {
  switch (kb.mode) {
    case KB_MODE_CAPS: return LOWER; // upper-cased when drawn/inserted
    case KB_MODE_NUM: return DIGITS;
    case KB_MODE_SYM: return kb.allSymbols ? ALL_SYMS : SYMS;
    default: return LOWER;
  }
}

void drawKey(Adafruit_ILI9341& tft, const Key& key) {
  uint16_t bg = key.active ? ILI9341_WHITE : ILI9341_DARKGREY;
  uint16_t fg = key.active ? ILI9341_BLACK : ILI9341_WHITE;

  tft.fillRoundRect(key.x, key.y, key.w, key.h, 4, bg);
  tft.drawRoundRect(key.x, key.y, key.w, key.h, 4, ILI9341_LIGHTGREY);

  tft.setTextSize(1);
  tft.setTextColor(fg);

  if (key.action == 1) {
    // Backspace: draw a left-pointing arrow icon.
    int cx = key.x + key.w / 2;
    int cy = key.y + key.h / 2;
    tft.fillTriangle(cx - 10, cy, cx - 2, cy - 6, cx - 2, cy + 6, fg);
    tft.fillRect(cx - 2, cy - 6, 12, 12, fg);
  } else {
    int16_t tx, ty;
    uint16_t tw, th;
    tft.getTextBounds(key.label, 0, 0, &tx, &ty, &tw, &th);
    tft.setCursor(key.x + (key.w - tw) / 2 - tx,
                   key.y + (key.h - th) / 2 - ty);
    tft.print(key.label);
  }
}

void addKey(const char* label, char insert, uint8_t action,
            CydKbMode actionMode, int x, int y, int w, int h,
            bool active = false) {
  if (keyCount >= 40) {
    return;
  }
  Key& key = keys[keyCount++];
  strncpy(key.label, label, sizeof(key.label) - 1);
  key.label[sizeof(key.label) - 1] = '\0';
  key.insert = insert;
  key.action = action;
  key.actionMode = actionMode;
  key.x = x;
  key.y = y;
  key.w = w;
  key.h = h;
  key.active = active;
}

void layout(CydKbState& kb) {
  keyCount = 0;

  const int gap = KEY_GAP;
  // Letter/mode rows must fit in kb.height without overlap:
  // two letter rows + mode row + 3 gaps.
  const int modeRowH = 30;
  const int row1H = (kb.height - modeRowH - 3 * gap) / 2;

  // Letter rows: row 1 = a-m, row 2 = n-z.
  // Numbers/symbols use a single row of smaller keys.
  const char* chars = rowChars(kb);
  int count = strlen(chars);

  if (kb.mode == KB_MODE_ABC || kb.mode == KB_MODE_CAPS) {
    // Two letter rows.
    const int half1 = 13; // a-m
    const int half2 = count - half1; // n-z
    const int row1W = kb.width - gap * (half1 - 1);
    const int keyW1 = row1W / half1;
    const int row2W = kb.width - gap * (half2 - 1);
    const int keyW2 = row2W / half2;

    for (int c = 0; c < count; c++) {
      char ch = chars[c];
      char label[2] = { ch, '\0' };
      char insert = ch;
      if (kb.mode == KB_MODE_CAPS) {
        insert = toupper(ch);
        label[0] = toupper(ch);
      }
      int row = (c < half1) ? 0 : 1;
      int col = (c < half1) ? c : c - half1;
      int keyW = (row == 0) ? keyW1 : keyW2;
      int ky = kb.y + row * (row1H + gap);
      addKey(label, insert, 0, KB_MODE_ABC,
             kb.x + col * (keyW + gap), ky, keyW, row1H);
    }
  } else if (kb.mode == KB_MODE_SYM && kb.allSymbols) {
    // Three rows in the height of the two letter rows.
    const int rowH = (2 * row1H - gap) / 3;
    const int keyW = (kb.width - gap * (ALL_SYMS_PER_ROW - 1)) / ALL_SYMS_PER_ROW;

    for (int c = 0; c < count; c++) {
      char label[2] = { chars[c], '\0' };
      addKey(label, chars[c], 0, KB_MODE_ABC,
             kb.x + (c % ALL_SYMS_PER_ROW) * (keyW + gap),
             kb.y + (c / ALL_SYMS_PER_ROW) * (rowH + gap), keyW, rowH);
    }
  } else {
    // Single row for numbers/symbols.
    int row1W = kb.width - gap * (count - 1);
    int keyW = row1W / count;

    for (int c = 0; c < count; c++) {
      char ch = chars[c];
      char label[2] = { ch, '\0' };
      addKey(label, ch, 0, KB_MODE_ABC,
             kb.x + c * (keyW + gap), kb.y, keyW, row1H);
    }
  }

  // Mode row: mode buttons + space + backspace + OK.
  int y2 = kb.y + 2 * (row1H + gap);

  struct ModeBtn {
    const char* label;
    CydKbMode mode;
  };
  const ModeBtn modeBtns[] = {
    { "abc", KB_MODE_ABC },
    { "caps", KB_MODE_CAPS },
    { "123", KB_MODE_NUM },
    { "sym", KB_MODE_SYM }
  };
  const int modeBtnW = 40;
  int mx = kb.x;

  for (int i = 0; i < 4; i++) {
    bool active = (kb.mode == modeBtns[i].mode);
    addKey(modeBtns[i].label, '\0', 2, modeBtns[i].mode,
           mx, y2, modeBtnW, modeRowH, active);
    mx += modeBtnW + gap;
  }

  // Space button
  int spaceW = 36;
  addKey("' '", ' ', 0, KB_MODE_ABC, mx, y2, spaceW, modeRowH);
  mx += spaceW + gap;

  // Backspace (arrow icon)
  int bsW = 44;
  addKey("", '\0', 1, KB_MODE_ABC, mx, y2, bsW, modeRowH);
  mx += bsW + gap;

  // OK fills the remaining width.
  int okW = kb.x + kb.width - mx;
  addKey("OK", '\0', 0, KB_MODE_ABC, mx, y2, okW, modeRowH);
}

void redraw(Adafruit_ILI9341& tft, CydKbState& kb) {
  // Clear the keyboard area first so leftover keys from the
  // previous mode (e.g. 26 letter buttons) are erased.
  tft.fillRect(kb.x, kb.y, kb.width, kb.height, ILI9341_BLACK);
  layout(kb);
  for (int i = 0; i < keyCount; i++) {
    drawKey(tft, keys[i]);
  }
}

} // namespace cyd_kb

char cydKeyboardBuffer[CYD_KB_MAX_LEN + 1];

// allSymbols is for passwords. Leave it off for text that is used as a file name.
void cydKeyboardBegin(Adafruit_ILI9341& tft, XPT2046_Touchscreen& ts,
                      CydKbState& kb,
                      int x, int y, int width, int height,
                      bool allSymbols = false) {
  kb.x = x;
  kb.y = y;
  kb.width = width;
  kb.height = height;
  kb.mode = KB_MODE_ABC;
  kb.wasTouched = false;
  kb.allSymbols = allSymbols;
  cydKeyboardBuffer[0] = '\0';

  tft.fillRect(x, y, width, height, ILI9341_BLACK);
  cyd_kb::redraw(tft, kb);
}

// Returns 1 on OK, 0 otherwise.
int cydKeyboardUpdate(Adafruit_ILI9341& tft, XPT2046_Touchscreen& ts,
                      CydKbState& kb) {
  bool touched = ts.touched();

  if (touched && !kb.wasTouched) {
    // Edge detect: process only the first touch of a press.
    TS_Point point = ts.getPoint();

    int px = constrain(map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1),
                       0, SCREEN_WIDTH - 1);
    int py = constrain(map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1),
                       0, SCREEN_HEIGHT - 1);

    // Ignore touches outside the keyboard area.
    if (px >= kb.x && px < kb.x + kb.width &&
        py >= kb.y && py < kb.y + kb.height) {

      for (int i = 0; i < cyd_kb::keyCount; i++) {
        const cyd_kb::Key& key = cyd_kb::keys[i];
        if (px >= key.x && px < key.x + key.w &&
            py >= key.y && py < key.y + key.h) {

          if (key.action == 1) {
            // Backspace: delete last character.
            int len = strlen(cydKeyboardBuffer);
            if (len > 0) {
              cydKeyboardBuffer[len - 1] = '\0';
            }
          } else if (key.action == 2) {
            // Mode switch: only one mode active at a time.
            if (kb.mode != key.actionMode) {
              kb.mode = key.actionMode;
              cyd_kb::redraw(tft, kb);
            }
          } else if (key.insert != '\0') {
            // Character key.
            int len = strlen(cydKeyboardBuffer);
            if (len < CYD_KB_MAX_LEN) {
              cydKeyboardBuffer[len] = key.insert;
              cydKeyboardBuffer[len + 1] = '\0';
            }
          } else {
            // OK key.
            return 1;
          }
          break;
        }
      }
    }
  }

  kb.wasTouched = touched;
  return 0;
}

#endif // COMMON_KEYBOARD_H