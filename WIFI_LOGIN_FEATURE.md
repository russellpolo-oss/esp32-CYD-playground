# ESP32 CYD WiFi Login App - Password Entry Feature

## Overview

This update adds an on-screen QWERTY keyboard for entering WiFi passwords on the ESP32 CYD (Cheap Yellow Display) touch screen. The feature is implemented as a reusable keyboard module that can be used by other applications.

## Features

### On-Screen Keyboard (`common_keyboard.h`)
- **QWERTY layout** with three rows of letters
- **Shift toggle** for capital letters (one-shot: clears after typing)
- **Symbols page** (123/ABC toggle) for special characters: `!@#$%^&*()_-+=.,?&`
- **Space, backspace, and OK buttons**
- **Password buffer** (max 64 characters) accessible via `cydKeyboardBuffer[]`
- **Edge-detect touch handling** - processes only the first touch of each press

### WiFi Login Flow (`wifi-login.cpp`)
1. **Scan page**: displays available networks in a scrollable list
2. **Tap to login**: selecting a network opens the login page (skips for open networks)
3. **Login page**: shows "Login to <SSID>" header, masked password input box, and on-screen keyboard
4. **Connection attempt**: waits up to 15 seconds for WiFi connection
5. **Success/failure feedback**: shows IP address on success, error message on failure
6. **Credential persistence**: saves successful logins to NVS flash for auto-connect (future feature)

## Architecture

### Keyboard Module (`include/common_keyboard.h`)

**State structure:**
```cpp
struct CydKbState {
  int x, y, width, height;  // keyboard area on screen
  bool shift;                // uppercase mode
  bool symbols;              // symbols mode
  bool wasTouched;           // edge detection
  bool dirty;                // (reserved for future use)
};
```

**Key API:**
- `cydKeyboardBegin(tft, ts, kb, x, y, width, height)` - initialize keyboard
- `cydKeyboardUpdate(tft, ts, kb)` - returns 1 on OK, -1 on cancel, 0 otherwise
- `cydKeyboardBuffer[]` - global char array holding entered text (max 64 chars)

**Key layout:**
- Rows 0-2: QWERTY letters (lowercase or uppercase based on shift state)
- Row 3 (special): `abc`/`CAP` shift, `123`/`ABC` symbols, space, backspace, OK

### WiFi Login Integration

**Page state machine:**
- `PAGE_SCAN`: showing network list, auto-rescans every 30 seconds
- `PAGE_LOGIN`: password entry with on-screen keyboard

**Touch handling:**
- Scan page: detects taps on network rows (y 53-224, 24px per row)
- Login page: delegates to `cydKeyboardUpdate()` for keyboard interaction

**NVS persistence:**
- Uses ESP32 `Preferences` library to save SSID/password
- Namespace: `"wifi_creds"`
- Keys: `"ssid"`, `"pass"`

## File Changes

### New File
- `include/common_keyboard.h` - reusable on-screen keyboard module

### Modified Files
- `src/wifi-login.cpp` - added login page, keyboard integration, NVS credential storage

## Usage Example

```cpp
#include "common_keyboard.h"

CydKbState kb;
String networkName = "MyWiFi";

// Draw login page
tft.fillRect(0, 0, 320, 30, ILI9341_BLUE);
tft.print("Login to " + networkName);
cydKeyboardBegin(tft, ts, kb, 0, 70, 320, 170);

// In main loop
int event = cydKeyboardUpdate(tft, ts, kb);
if (event == 1) {
  // OK pressed - attempt connection
  WiFi.begin(networkName.c_str(), cydKeyboardBuffer);
  // ... handle connection result
}
```

## Design Decisions

1. **Shift toggle (one-shot)**: Tap `abc` to enable capitals; clears after typing one letter. Simple and predictable.

2. **Symbols on separate page**: Keeps the main QWERTY layout clean; users tap `123` to access `!@#$%^&*()_-+=.,?&`.

3. **No auto-shift**: Unlike some mobile keyboards, this doesn't auto-capitalize the first letter. Users explicitly toggle shift.

4. **Password masking**: The input box shows `*` characters instead of the actual password. Future enhancement: tap the box to toggle show/hide.

5. **Reusable module**: The keyboard is in `include/` so other apps (e.g., social media login, settings) can use it without duplicating code.

6. **NVS persistence**: Successful logins are saved to flash. Future: add "Auto-connect" toggle on the login page.

## Future Enhancements

- **Auto-connect**: On startup, try saved credentials before scanning
- **Password visibility toggle**: Tap the input box to show/hide plaintext
- **Keyboard themes**: Different color schemes for different apps
- **Landscape/portrait rotation**: Adaptive keyboard layout
- **Multitap for numbers**: Long-press letters to enter numbers (like old phone keyboards)
- **Predictive text**: Suggest common passwords or SSIDs
- **Keyboard size adjustment**:让用户可调整键盘大小

## Build Instructions

The `wifi-login` environment is already configured in `platformio.ini`:

```bash
pio run -e wifi-login
pio run -e wifi-login --target upload
pio device monitor
```

## Testing Checklist

- [ ] Scan page displays networks correctly
- [ ] Tapping a network opens login page
- [ ] Keyboard layout is correct (QWERTY, shift, symbols)
- [ ] Password masking works (shows `*` characters)
- [ ] Backspace deletes last character
- [ ] Space inserts space character
- [ ] OK attempts WiFi connection
- [ ] Success shows IP address
- [ ] Failure shows error message
- [ ] Credentials are saved to NVS (check with `nvs_read` example)
- [ ] Auto-rescan works (every 30 seconds)
- [ ] Touch is responsive and accurate

## Notes

- The touchscreen uses the XPT2046 controller (pins 32, 33, 36, 39, 25)
- Display is ILI9341 (320x240 pixels, landscape orientation)
- WiFi credentials are stored in plain text in NVS flash (acceptable for most use cases; use encrypted NVS for production)
- The keyboard module is header-only for easy inclusion in multiple projects