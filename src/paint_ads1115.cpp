
// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_sdcard.h"

#include <Wire.h>
#include <Adafruit_ADS1X15.h>
#include <PNGdec.h>
#include <SD.h>
#include <new>

// CYD Application Package Information
#define CYD_APP_NAME       "Paint_ads1115"
#define CYD_APP_VERSION    "1.0.4"
#define CYD_APP_ICON       "art/paint.png"
#define CYD_APP_ID "paint_ads1115"

// Everything can be done by touch. A joystick and two buttons on an ADS1115 are
// optional: they move a cursor, draw (fire button) and fill (paint button).

/* ===== ADS1115 CONTROLS ===== */
#define ADS1115_SDA_PIN 27
#define ADS1115_SCL_PIN 22
#define ADS1115_ADDRESS 0x48
#define ADS1115_CENTER 13200           // nominal centered reading (half of 3.3V)
#define ADS1115_CENTER_TOLERANCE 4000  // max offset accepted when calibrating center
#define ADS1115_DEADZONE 3000          // offset from center that counts as "centered"
#define ADS1115_FIRE_THRESHOLD 20000   // A3 above this = fire button
#define ADS1115_PAINT_THRESHOLD 4000   // A3 below this = shockwave (paint) button

#define ADS1115_TIMEOUT_MS 20          // no reading after this = disconnected

// Screen direction of a higher voltage: 1 = right/down, -1 = left/up.
#define JOYSTICK_X_DIRECTION -1
#define JOYSTICK_Y_DIRECTION -1

/* ===== CURSOR ===== */
#define FRAME_TIME_MS 20
#define CURSOR_ARM 5            // length of each arm of the cross
#define CURSOR_SLOW_SPEED 1     // pixels per frame when the joystick is first moved
#define CURSOR_FAST_SPEED 3     // pixels per frame once it has been held
#define CURSOR_FAST_AFTER 15    // frames held before switching to fast speed

#define MAX_BRUSH_RADIUS 10     // 0 = a single pixel
#define MESSAGE_TIME_MS 3000
#define TOUCH_RELEASE_MS 60     // shorter gaps in a touch do not end it

/* ===== COLORS ===== */
// The canvas stores indexes into this table: background, palette, divider.
static const uint16_t colors[] = {
    ILI9341_BLACK,
    ILI9341_WHITE,
    ILI9341_RED,
    ILI9341_GREEN,
    ILI9341_BLUE,
    ILI9341_YELLOW,
    ILI9341_CYAN,
    ILI9341_MAGENTA,
    ILI9341_ORANGE,
    ILI9341_DARKGREY
};
static const uint8_t COLOR_BLACK = 0;
static const uint8_t COLOR_WHITE = 1;
static const uint8_t COLOR_BLUE = 4;
static const uint8_t COLOR_DARKGREY = 9;
static const uint8_t FIRST_PALETTE_COLOR = 1;
static const int PALETTE_COUNT = 8;

static const int PALETTE_WIDTH = 40;
static const int PALETTE_BOX_LEFT = 8;
static const int PALETTE_BOX_WIDTH = 24;
static const int PALETTE_BOX_HEIGHT = 21;
static const int PALETTE_BOX_TOP = 30;
static const int PALETTE_BOX_GAP = 5;
static const int MENU_BOX = -1; // above the others, switches between colors and commands

// Commands shown in the palette boxes, from the top.
enum Command {
    COMMAND_SAVE,
    COMMAND_CLEAR,
    COMMAND_LOAD,
    COMMAND_BRUSH_LARGER,
    COMMAND_BRUSH_SMALLER,
    COMMAND_FILL,
    COMMAND_COUNT
};
static const int BRUSH_PREVIEW_BOX = COMMAND_COUNT; // box below the commands

static const int ICON_SIZE = 16;
static const uint16_t menuIcon[ICON_SIZE] = { // three lines
    0b0000000000000000,
    0b0000000000000000,
    0b0111111111111110,
    0b0111111111111110,
    0b0000000000000000,
    0b0000000000000000,
    0b0000000000000000,
    0b0111111111111110,
    0b0111111111111110,
    0b0000000000000000,
    0b0000000000000000,
    0b0000000000000000,
    0b0111111111111110,
    0b0111111111111110,
    0b0000000000000000,
    0b0000000000000000
};
static const uint16_t backIcon[ICON_SIZE] = { // arrow, back to the colors
    0b0000000000000000,
    0b0000000100000000,
    0b0000001100000000,
    0b0000011100000000,
    0b0000111100000000,
    0b0001111100000000,
    0b0011111111111110,
    0b0111111111111110,
    0b0111111111111110,
    0b0011111111111110,
    0b0001111100000000,
    0b0000111100000000,
    0b0000011100000000,
    0b0000001100000000,
    0b0000000100000000,
    0b0000000000000000
};
static const uint16_t commandIcons[COMMAND_COUNT][ICON_SIZE] = {
    { // Save: disk
        0b1111111111111100,
        0b1110000000111110,
        0b1110000110111111,
        0b1110000110111111,
        0b1110000000111111,
        0b1111111111111111,
        0b1111111111111111,
        0b1111111111111111,
        0b1110000000000111,
        0b1110000000000111,
        0b1110111111110111,
        0b1110000000000111,
        0b1110111111110111,
        0b1110000000000111,
        0b1110000000000111,
        0b1111111111111111
    },
    { // Clear: eraser
        0b0000000001110000,
        0b0000000011111000,
        0b0000000111111100,
        0b0000001111111110,
        0b0000011111111111,
        0b0000111111111110,
        0b0001011111111100,
        0b0010001111111000,
        0b0100000111110000,
        0b1000000011100000,
        0b1000000011000000,
        0b0100000110000000,
        0b0010001100000000,
        0b0001111000000000,
        0b0000000000000000,
        0b1111111111111111
    },
    { // Load: open folder
        0b0000000000000000,
        0b0111110000000000,
        0b1000001000000000,
        0b1000000111111100,
        0b1000000000000100,
        0b1000000000000100,
        0b1001111111111111,
        0b1001000000000001,
        0b1010000000000010,
        0b1010000000000010,
        0b1100000000000100,
        0b1100000000000100,
        0b1000000000001000,
        0b1111111111111000,
        0b0000000000000000,
        0b0000000000000000
    },
    { // Larger brush: plus
        0b0000000000000000,
        0b0000000000000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0011111111111100,
        0b0011111111111100,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000110000000,
        0b0000000000000000,
        0b0000000000000000
    },
    { // Smaller brush: minus
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0011111111111100,
        0b0011111111111100,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000,
        0b0000000000000000
    },
    { // Fill: tilted bucket with a drop
        0b0000001000000000,
        0b0000010100000000,
        0b0000010110000000,
        0b0000011101000000,
        0b0000110000100000,
        0b0001010000010000,
        0b0010010000001000,
        0b0100000000000100,
        0b1111111111111110,
        0b0111111111111101,
        0b0011111111111001,
        0b0001111111110011,
        0b0000111111100011,
        0b0000011111000011,
        0b0000001110000000,
        0b0000000100000000
    }
};

// Copy of everything on screen except the cursor.
static uint8_t canvas[SCREEN_HEIGHT][SCREEN_WIDTH];

Adafruit_ADS1115 ads;
bool adsInitialized = false; // stays false without an ADS1115: touch only
int centerX = ADS1115_CENTER;
int centerY = ADS1115_CENTER;

uint8_t penColor = COLOR_WHITE;
int cursorX = (PALETTE_WIDTH + SCREEN_WIDTH) / 2;
int cursorY = SCREEN_HEIGHT / 2;
int brushRadius = 0;
int framesHeld = 0;
bool fireDown = false;
bool paintDown = false;
bool drawing = false;         // fire was pressed in the drawing area and is still held
bool cursorVisible = false;   // shown while the joystick is being used
bool fillTool = false;        // fill areas instead of drawing with the brush
bool touchHeld = true;        // ignores a finger that is down at startup
bool touchOnPicture = false;  // the current touch began in the drawing area
unsigned long lastTouchTime = 0;
bool touchDrawing = false;    // the last frame had a touch in the drawing area
int previousTouchX = 0;
int previousTouchY = 0;
bool showingCommands = false; // the side bar shows commands instead of colors

struct Rect {
    int x;
    int y;
    int width;
    int height;

    bool contains(int px, int py) const {
        return px >= x && px < x + width && py >= y && py < y + height;
    }
};

// Dialogs and messages sit on top of the picture without changing the canvas.
// They use screen coordinates; set bits are white, the rest OVERLAY_BACKGROUND.
static const uint16_t OVERLAY_BACKGROUND = ILI9341_NAVY;
GFXcanvas1 overlay(SCREEN_WIDTH, SCREEN_HEIGHT);
Rect overlayArea = {0, 0, 0, 0};
bool overlayVisible = false;
bool messageVisible = false;
unsigned long messageStart = 0;

/* ===== CANVAS ===== */
// What the screen shows at a pixel, ignoring the cursor.
uint16_t screenColor(int x, int y) {
    if (overlayVisible && overlayArea.contains(x, y)) {
        return overlay.getPixel(x, y) ? ILI9341_WHITE : OVERLAY_BACKGROUND;
    }
    return colors[canvas[y][x]];
}

void refreshScreen(const Rect &area) {
    static uint16_t line[SCREEN_WIDTH];
    tft.startWrite();
    tft.setAddrWindow(area.x, area.y, area.width, area.height);
    for (int y = area.y; y < area.y + area.height; y++) {
        for (int x = 0; x < area.width; x++) {
            line[x] = screenColor(area.x + x, y);
        }
        tft.writePixels(line, area.width);
    }
    tft.endWrite();
}

void fillCanvasRect(int x, int y, int width, int height, uint8_t color) {
    const int right = min(x + width, SCREEN_WIDTH);
    const int bottom = min(y + height, SCREEN_HEIGHT);
    x = max(x, 0);
    y = max(y, 0);
    if (x >= right || y >= bottom) return;

    for (int row = y; row < bottom; row++) {
        memset(&canvas[row][x], color, right - x);
    }
    tft.fillRect(x, y, right - x, bottom - y, colors[color]);
}

// Draws a filled circle; radius 0 is a single pixel. Nothing left of minX changes.
void fillCanvasCircle(int centerX, int centerY, int radius, int minX, uint8_t color) {
    for (int dy = -radius; dy <= radius; dy++) {
        int half = 0;
        while ((half + 1) * (half + 1) + dy * dy < radius * (radius + 1)) half++;
        const int left = max(centerX - half, minX);
        fillCanvasRect(left, centerY + dy, centerX + half + 1 - left, 1, color);
    }
}

/* ===== SIDE BAR ===== */
int paletteBoxTop(int box) {
    return PALETTE_BOX_TOP + box * (PALETTE_BOX_HEIGHT + PALETTE_BOX_GAP);
}

// Returns the side bar box nearest to a height, so there is no need to aim well.
int sideBarBoxAt(int y) {
    const int pitch = PALETTE_BOX_HEIGHT + PALETTE_BOX_GAP;
    const int firstTop = PALETTE_BOX_TOP - PALETTE_BOX_GAP / 2;
    return y < firstTop ? MENU_BOX : min((y - firstTop) / pitch, PALETTE_COUNT - 1);
}

void drawIcon(int box, const uint16_t *icon, uint8_t color) {
    const int left = PALETTE_BOX_LEFT + (PALETTE_BOX_WIDTH - ICON_SIZE) / 2;
    const int top = paletteBoxTop(box) + (PALETTE_BOX_HEIGHT - ICON_SIZE) / 2;
    for (int y = 0; y < ICON_SIZE; y++) {
        for (int x = 0; x < ICON_SIZE; x++) {
            if (icon[y] & (0x8000 >> x)) {
                fillCanvasRect(left + x, top + y, 1, 1, color);
            }
        }
    }
}

// Draws a box, with a white frame around it if it is selected.
void drawBox(int box, uint8_t color, bool selected) {
    const int boxTop = paletteBoxTop(box);
    // 2 pixel frame, separated from the box by a black gap
    fillCanvasRect(PALETTE_BOX_LEFT - 3, boxTop - 3,
                   PALETTE_BOX_WIDTH + 6, PALETTE_BOX_HEIGHT + 6,
                   selected ? COLOR_WHITE : COLOR_BLACK);
    fillCanvasRect(PALETTE_BOX_LEFT - 1, boxTop - 1,
                   PALETTE_BOX_WIDTH + 2, PALETTE_BOX_HEIGHT + 2, COLOR_BLACK);
    fillCanvasRect(PALETTE_BOX_LEFT, boxTop,
                   PALETTE_BOX_WIDTH, PALETTE_BOX_HEIGHT, color);
}

void drawBrushPreview() {
    const int boxTop = paletteBoxTop(BRUSH_PREVIEW_BOX);
    fillCanvasRect(PALETTE_BOX_LEFT, boxTop,
                   PALETTE_BOX_WIDTH, PALETTE_BOX_HEIGHT, COLOR_BLACK);
    fillCanvasCircle(PALETTE_BOX_LEFT + PALETTE_BOX_WIDTH / 2,
                     boxTop + PALETTE_BOX_HEIGHT / 2, brushRadius, 0, penColor);
}

void drawFillBox() {
    drawBox(COMMAND_FILL, COLOR_DARKGREY, fillTool);
    drawIcon(COMMAND_FILL, commandIcons[COMMAND_FILL], COLOR_WHITE);
}

void drawCommandBoxes() {
    for (int i = 0; i < COMMAND_COUNT; i++) {
        if (i == COMMAND_FILL) continue; // last, its frame reaches into the gaps
        drawBox(i, COLOR_DARKGREY, false);
        drawIcon(i, commandIcons[i], COLOR_WHITE);
    }
    drawFillBox();
    drawBrushPreview();
}

void drawColorBoxes() {
    const int selected = penColor - FIRST_PALETTE_COLOR;
    for (int i = 0; i < PALETTE_COUNT; i++) {
        if (i != selected) drawBox(i, FIRST_PALETTE_COLOR + i, false);
    }
    drawBox(selected, penColor, true); // last, its frame reaches into the gaps
    if (fillTool) {
        drawIcon(selected, commandIcons[COMMAND_FILL],
                 penColor == COLOR_BLUE ? COLOR_WHITE : COLOR_BLACK);
    }
}

void drawSideBar() {
    fillCanvasRect(0, 0, PALETTE_WIDTH, SCREEN_HEIGHT, COLOR_BLACK);
    fillCanvasRect(PALETTE_WIDTH - 1, 0, 1, SCREEN_HEIGHT, COLOR_DARKGREY);
    drawBox(MENU_BOX, COLOR_DARKGREY, false);
    drawIcon(MENU_BOX, showingCommands ? backIcon : menuIcon, COLOR_WHITE);
    if (showingCommands) {
        drawCommandBoxes();
    } else {
        drawColorBoxes();
    }
}

void showCommands(bool show) {
    if (showingCommands == show) return;
    showingCommands = show;
    drawSideBar();
}

/* ===== CURSOR DRAWING ===== */
void drawCursorPixel(int x, int y, bool visible) {
    if (x < 0 || x >= SCREEN_WIDTH || y < 0 || y >= SCREEN_HEIGHT) return;

    uint16_t color = screenColor(x, y);
    if (visible) {
        // White cross, except over white where it would disappear.
        color = color == ILI9341_WHITE ? ILI9341_BLACK : ILI9341_WHITE;
    }
    tft.drawPixel(x, y, color);
}

// Draws the cross, or restores the picture underneath it.
void drawCursor(bool visible) {
    for (int i = -CURSOR_ARM; i <= CURSOR_ARM; i++) {
        drawCursorPixel(cursorX + i, cursorY, visible);
        if (i != 0) drawCursorPixel(cursorX, cursorY + i, visible);
    }
}

/* ===== PAINT (FLOOD FILL) ===== */
struct FillSeed {
    int16_t x;
    int16_t y;
};

#ifndef FILL_STACK_SIZE
#define FILL_STACK_SIZE 1024
#endif
static const uint8_t FILL_MARK = 0x80; // flags pixels painted by the current fill
static FillSeed fillStack[FILL_STACK_SIZE];
static int fillStackCount = 0;
static bool fillStackOverflowed = false;

void pushFillSeed(int x, int y) {
    if (fillStackCount < FILL_STACK_SIZE) {
        fillStack[fillStackCount].x = x;
        fillStack[fillStackCount].y = y;
        fillStackCount++;
    } else {
        fillStackOverflowed = true;
    }
}

// Paints whole horizontal runs, queueing the matching runs above and below.
void processFillSeeds(uint8_t oldColor, uint8_t newColor) {
    while (fillStackCount > 0) {
        fillStackCount--;
        const int y = fillStack[fillStackCount].y;
        int left = fillStack[fillStackCount].x;
        int right = left;
        if (canvas[y][left] != oldColor) continue; // already painted

        while (left > PALETTE_WIDTH && canvas[y][left - 1] == oldColor) left--;
        while (right < SCREEN_WIDTH - 1 && canvas[y][right + 1] == oldColor) right++;

        memset(&canvas[y][left], newColor | FILL_MARK, right - left + 1);
        tft.drawFastHLine(left, y, right - left + 1, colors[newColor]);

        for (int row = y - 1; row <= y + 1; row += 2) {
            if (row < 0 || row >= SCREEN_HEIGHT) continue;
            for (int x = left; x <= right; x++) {
                if (canvas[row][x] == oldColor &&
                    (x == left || canvas[row][x - 1] != oldColor)) {
                    pushFillSeed(x, row);
                }
            }
        }
    }
}

// Paints every pixel connected to (startX, startY) that shares its color.
void paintRegion(int startX, int startY, uint8_t newColor) {
    if (startX < PALETTE_WIDTH) return;
    const uint8_t oldColor = canvas[startY][startX];
    if (oldColor == newColor) return;

    fillStackCount = 0;
    fillStackOverflowed = false;
    pushFillSeed(startX, startY);
    processFillSeeds(oldColor, newColor);

    // A very intricate shape can overflow the stack. Runs dropped that way
    // always touch a marked pixel, so look for them and carry on from there.
    while (fillStackOverflowed) {
        fillStackOverflowed = false;
        for (int y = 0; y < SCREEN_HEIGHT; y++) {
            for (int x = PALETTE_WIDTH; x < SCREEN_WIDTH; x++) {
                if (canvas[y][x] != oldColor) continue;
                if ((y > 0 && (canvas[y - 1][x] & FILL_MARK)) ||
                    (y < SCREEN_HEIGHT - 1 && (canvas[y + 1][x] & FILL_MARK))) {
                    pushFillSeed(x, y);
                    processFillSeeds(oldColor, newColor);
                }
            }
        }
    }

    for (int y = 0; y < SCREEN_HEIGHT; y++) {
        for (int x = PALETTE_WIDTH; x < SCREEN_WIDTH; x++) {
            canvas[y][x] &= ~FILL_MARK;
        }
    }
}
/* ===== END PAINT ===== */

/* ===== INPUT ===== */
// Reads a channel, or returns fallback if there is no ADS1115. The library's own
// read function would wait forever if it gets disconnected.
int readAds(uint8_t channel, int fallback) {
    if (!adsInitialized) return fallback;

    ads.startADCReading(MUX_BY_CHANNEL[channel], false);
    const unsigned long start = millis();
    while (!ads.conversionComplete()) {
        if (millis() - start > ADS1115_TIMEOUT_MS) {
            adsInitialized = false;
            Serial.println("ADS1115 disconnected, using touch only");
            return fallback;
        }
    }
    return ads.getLastConversionResults();
}

// Use the resting position as center, unless the stick is being held.
int calibrateCenter(uint8_t channel) {
    const int reading = readAds(channel, ADS1115_CENTER);
    return abs(reading - ADS1115_CENTER) <= ADS1115_CENTER_TOLERANCE
        ? reading : ADS1115_CENTER;
}

// Returns -1, 0 or 1: which way the joystick is pushed along one axis.
int joystickDirection(int reading, int center) {
    const int offset = reading - center;
    if (offset > ADS1115_DEADZONE) return 1;
    if (offset < -ADS1115_DEADZONE) return -1;
    return 0;
}

struct Input {
    int dx;
    int dy;
    bool moving;
    bool firePressed;
    bool fireTapped;
    bool paintTapped;
};

Input readInput() {
    Input input;
    int xReading = readAds(0, centerX);
    int yReading = readAds(1, centerY);
    int buttonReading = readAds(3, ADS1115_CENTER);
    if (adsInitialized) {
        // A reading is wrong if the ADS1115 was disconnected in the meantime
        Wire.beginTransmission(ADS1115_ADDRESS);
        adsInitialized = Wire.endTransmission() == 0;
    }
    if (!adsInitialized) {
        xReading = centerX;
        yReading = centerY;
        buttonReading = ADS1115_CENTER; // no button pressed
    }
    input.dx = joystickDirection(xReading, centerX) * JOYSTICK_X_DIRECTION;
    input.dy = joystickDirection(yReading, centerY) * JOYSTICK_Y_DIRECTION;
    input.moving = input.dx != 0 || input.dy != 0;
    framesHeld = input.moving ? framesHeld + 1 : 0;

    const bool paintPressed = buttonReading < ADS1115_PAINT_THRESHOLD;
    input.firePressed = buttonReading > ADS1115_FIRE_THRESHOLD;
    input.fireTapped = input.firePressed && !fireDown;
    input.paintTapped = paintPressed && !paintDown;
    fireDown = input.firePressed;
    paintDown = paintPressed;
    return input;
}

struct Touch {
    bool down;
    bool pressed; // the finger was put down in this frame
    int x;
    int y;
};

Touch readTouch() {
    Touch touch = {false, false, 0, 0};
    touch.down = readStartupTouch(&touch.x, &touch.y);
    if (touch.down) {
        touch.pressed = !touchHeld;
        touchHeld = true;
        lastTouchTime = millis();
        if (touch.pressed) touchOnPicture = false; // until it turns out that it is
    } else if (touchHeld && millis() - lastTouchTime >= TOUCH_RELEASE_MS) {
        touchHeld = false;
    }
    return touch;
}

// Number of pixels the cursor moves this frame.
int cursorSteps(const Input &input) {
    if (!input.moving) return 0;
    return framesHeld > CURSOR_FAST_AFTER ? CURSOR_FAST_SPEED : CURSOR_SLOW_SPEED;
}

void moveCursorOneStep(const Input &input) {
    cursorX = constrain(cursorX + input.dx, 0, SCREEN_WIDTH - 1);
    cursorY = constrain(cursorY + input.dy, 0, SCREEN_HEIGHT - 1);
}

void waitForNextFrame(unsigned long frameStart) {
    const unsigned long elapsed = millis() - frameStart;
    if (elapsed < FRAME_TIME_MS) delay(FRAME_TIME_MS - elapsed);
}

/* ===== MESSAGES AND DIALOGS ===== */
// Everything here expects the cursor to be hidden by the caller.
void beginOverlay(const Rect &area) {
    overlayArea = area;
    overlay.fillRect(area.x, area.y, area.width, area.height, 0);
    overlay.drawRect(area.x, area.y, area.width, area.height, 1);
    overlay.setTextColor(1);
    overlay.setTextSize(2);
    overlay.setTextWrap(false);
}

void showOverlay() {
    overlayVisible = true;
    refreshScreen(overlayArea);
}

void hideOverlay() {
    overlayVisible = false;
    messageVisible = false;
    refreshScreen(overlayArea);
}

void drawOverlayText(const char *text, const Rect &area) {
    const int width = strlen(text) * 12;
    overlay.setCursor(area.x + (area.width - width) / 2,
                      area.y + (area.height - 14) / 2);
    overlay.print(text);
}

void drawOverlayButton(const char *text, const Rect &area) {
    overlay.drawRect(area.x, area.y, area.width, area.height, 1);
    drawOverlayText(text, area);
}

// Shows a message that disappears by itself. Up to 22 characters fit.
void showMessage(const char *text) {
    const int width = strlen(text) * 12 + 14;
    const Rect area = {
        PALETTE_WIDTH + (SCREEN_WIDTH - PALETTE_WIDTH - width) / 2, 100, width, 32};
    beginOverlay(area);
    drawOverlayText(text, area);
    showOverlay();
    messageVisible = true;
    messageStart = millis();
    Serial.println(text);
}

// Returns the button that the user touches, or presses fire on with the cursor.
// The cursor starts on startButton and afterwards goes back to where it was.
int waitForButton(const Rect *buttons, int count, int startButton) {
    const int savedX = cursorX;
    const int savedY = cursorY;
    const bool savedVisible = cursorVisible;
    cursorVisible = adsInitialized;
    cursorX = buttons[startButton].x + buttons[startButton].width / 2;
    cursorY = buttons[startButton].y + buttons[startButton].height - 6;
    if (cursorVisible) drawCursor(true);

    int pressed = -1;
    while (pressed < 0) {
        const unsigned long frameStart = millis();
        const Input input = readInput();
        if (input.moving) {
            drawCursor(false);
            for (int i = cursorSteps(input); i > 0; i--) moveCursorOneStep(input);
            drawCursor(true);
        }
        if (input.fireTapped) {
            for (int i = 0; i < count; i++) {
                if (buttons[i].contains(cursorX, cursorY)) pressed = i;
            }
        }
        const Touch touch = readTouch();
        if (touch.pressed) {
            for (int i = 0; i < count; i++) {
                if (buttons[i].contains(touch.x, touch.y)) pressed = i;
            }
        }
        waitForNextFrame(frameStart);
    }

    drawCursor(false);
    cursorVisible = savedVisible;
    cursorX = savedX;
    cursorY = savedY;
    return pressed;
}

/* ===== PICTURE FILES ===== */
// Pictures are the drawing area only, as 16 color PNGs without compression.
static const int PICTURE_WIDTH = SCREEN_WIDTH - PALETTE_WIDTH;
static const int PICTURE_HEIGHT = SCREEN_HEIGHT;
static const int MAX_PICTURE_NUMBER = 9999;
static const int PICTURE_COLOR_COUNT = FIRST_PALETTE_COLOR + PALETTE_COUNT;

static File pictureFile;
static PNG *pngDecoder = nullptr;

void picturePath(int number, char *path, size_t size) {
    snprintf(path, size, "/paint%04d.png", number);
}

// Returns the number in "paintNNNN.png", or -1 for any other name.
int pictureNumber(const char *name) {
    const char *slash = strrchr(name, '/');
    if (slash != nullptr) name = slash + 1;
    if (strlen(name) != 13 || strncasecmp(name, "paint", 5) != 0 ||
        strcasecmp(name + 9, ".png") != 0) {
        return -1;
    }
    int number = 0;
    for (int i = 5; i < 9; i++) {
        if (name[i] < '0' || name[i] > '9') return -1;
        number = number * 10 + (name[i] - '0');
    }
    return number;
}

uint32_t updateCrc(uint32_t crc, const uint8_t *data, size_t length) {
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320 : 0);
        }
    }
    return crc;
}

void putBigEndian(uint8_t *out, uint32_t value) {
    out[0] = value >> 24;
    out[1] = value >> 16;
    out[2] = value >> 8;
    out[3] = value;
}

// Writes a PNG file piece by piece, keeping the checksum of the current chunk.
struct PngWriter {
    File &file;
    uint32_t crc;
    size_t written;
    bool ok;

    explicit PngWriter(File &output) : file(output), crc(0), written(0), ok(true) {}

    void raw(const uint8_t *data, size_t length) {
        if (ok && file.write(data, length) != length) ok = false;
        written += length;
    }

    void data(const uint8_t *bytes, size_t length) {
        crc = updateCrc(crc, bytes, length);
        raw(bytes, length);
    }

    void beginChunk(const char *type, uint32_t length) {
        uint8_t header[4];
        putBigEndian(header, length);
        raw(header, sizeof(header));
        crc = 0xFFFFFFFF;
        data(reinterpret_cast<const uint8_t *>(type), 4);
    }

    void endChunk() {
        uint8_t footer[4];
        putBigEndian(footer, ~crc);
        raw(footer, sizeof(footer));
    }
};

// Returns the size of the finished file, or 0 if writing failed.
size_t writePicture(File &file) {
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    static const int ROW_BYTES = 1 + PICTURE_WIDTH / 2; // filter type + 4 bits per pixel
    static const int BLOCK_BYTES = 5 + ROW_BYTES;       // each row is one stored block
    PngWriter png(file);
    png.raw(signature, sizeof(signature));

    uint8_t header[13] = {0};
    putBigEndian(header, PICTURE_WIDTH);
    putBigEndian(header + 4, PICTURE_HEIGHT);
    header[8] = 4; // bits per pixel
    header[9] = 3; // indexed color
    png.beginChunk("IHDR", sizeof(header));
    png.data(header, sizeof(header));
    png.endChunk();

    png.beginChunk("PLTE", PICTURE_COLOR_COUNT * 3);
    for (int i = 0; i < PICTURE_COLOR_COUNT; i++) {
        const uint8_t red = colors[i] >> 11;
        const uint8_t green = (colors[i] >> 5) & 0x3F;
        const uint8_t blue = colors[i] & 0x1F;
        const uint8_t rgb[3] = {
            static_cast<uint8_t>((red << 3) | (red >> 2)),
            static_cast<uint8_t>((green << 2) | (green >> 4)),
            static_cast<uint8_t>((blue << 3) | (blue >> 2))};
        png.data(rgb, sizeof(rgb));
    }
    png.endChunk();

    png.beginChunk("IDAT", 2 + PICTURE_HEIGHT * BLOCK_BYTES + 4);
    const uint8_t zlibHeader[2] = {0x78, 0x01};
    png.data(zlibHeader, sizeof(zlibHeader));
    uint32_t sumA = 1;
    uint32_t sumB = 0;
    for (int y = 0; y < PICTURE_HEIGHT; y++) {
        uint8_t block[BLOCK_BYTES];
        block[0] = y == PICTURE_HEIGHT - 1 ? 1 : 0; // last block flag
        block[1] = ROW_BYTES & 0xFF;
        block[2] = ROW_BYTES >> 8;
        block[3] = ~block[1];
        block[4] = ~block[2];
        block[5] = 0; // no filter
        for (int x = 0; x < PICTURE_WIDTH; x += 2) {
            const uint8_t *pixels = &canvas[y][PALETTE_WIDTH + x];
            block[6 + x / 2] = (pixels[0] << 4) | pixels[1];
        }
        for (int i = 5; i < BLOCK_BYTES; i++) {
            sumA = (sumA + block[i]) % 65521;
            sumB = (sumB + sumA) % 65521;
        }
        png.data(block, sizeof(block));
    }
    uint8_t checksum[4];
    putBigEndian(checksum, (sumB << 16) | sumA);
    png.data(checksum, sizeof(checksum));
    png.endChunk();

    png.beginChunk("IEND", 0);
    png.endChunk();
    return png.ok ? png.written : 0;
}

void *pngOpen(const char *filename, int32_t *size) {
    pictureFile = SD.open(filename, FILE_READ);
    *size = pictureFile ? static_cast<int32_t>(pictureFile.size()) : 0;
    return pictureFile ? &pictureFile : nullptr;
}

void pngClose(void *) {
    if (pictureFile) pictureFile.close();
}

int32_t pngRead(PNGFILE *, uint8_t *buffer, int32_t length) {
    return pictureFile.read(buffer, length);
}

int32_t pngSeek(PNGFILE *, int32_t position) {
    return pictureFile.seek(position) ? 1 : 0;
}

uint8_t nearestColor(uint16_t color) {
    uint8_t best = 0;
    int bestDistance = INT_MAX;
    for (int i = 0; i < PICTURE_COLOR_COUNT; i++) {
        const int red = ((color >> 11) - (colors[i] >> 11)) * 2;
        const int green = ((color >> 5) & 0x3F) - ((colors[i] >> 5) & 0x3F);
        const int blue = ((color & 0x1F) - (colors[i] & 0x1F)) * 2;
        const int distance = red * red + green * green + blue * blue;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best;
}

int pngCheckRow(PNGDRAW *) {
    return 1;
}

int pngDrawRow(PNGDRAW *draw) {
    static uint16_t line[SCREEN_WIDTH];
    if (draw->y >= PICTURE_HEIGHT) return 1;

    pngDecoder->getLineAsRGB565(draw, line, PNG_RGB565_LITTLE_ENDIAN, 0x000000);
    const int width = min(draw->iWidth, PICTURE_WIDTH);
    for (int x = 0; x < width; x++) {
        uint8_t *pixel = &canvas[draw->y][PALETTE_WIDTH + x];
        *pixel = x > 0 && line[x] == line[x - 1] ? pixel[-1] : nearestColor(line[x]);
    }
    return 1;
}

bool decodePicture(const char *path, PNG_DRAW_CALLBACK *drawRow) {
    if (pngDecoder->open(path, pngOpen, pngClose, pngRead, pngSeek, drawRow) != PNG_SUCCESS) {
        pngClose(nullptr);
        return false;
    }
    const bool ok = pngDecoder->getWidth() <= SCREEN_WIDTH &&
                    pngDecoder->decode(nullptr, 0) == PNG_SUCCESS;
    pngDecoder->close();
    return ok;
}

// Reads a picture into the canvas. The canvas is only touched if the file is good.
bool readPicture(const char *path) {
    pngDecoder = new (std::nothrow) PNG(); // about 48 KB, so only while loading
    if (pngDecoder == nullptr) {
        Serial.println("Not enough memory to load a picture");
        return false;
    }
    bool ok = decodePicture(path, pngCheckRow);
    if (ok) {
        for (int y = 0; y < PICTURE_HEIGHT; y++) {
            memset(&canvas[y][PALETTE_WIDTH], COLOR_BLACK, PICTURE_WIDTH);
        }
        ok = decodePicture(path, pngDrawRow);
    }
    delete pngDecoder;
    pngDecoder = nullptr;
    return ok;
}
/* ===== END PICTURE FILES ===== */

/* ===== COMMANDS ===== */
// Gets the SD card ready for use, mounting it again after an earlier failure.
// Call selectTouchBus() when done with the card.
bool openSdCard() {
    if (!sdCardMounted) {
        SD.end();
        initSdCard();
    }
    return sdCardMounted && selectSdBus();
}

void saveCommand() {
    if (!openSdCard()) {
        showMessage("SD card not available");
        return;
    }

    char path[24];
    int number = 1;
    picturePath(number, path, sizeof(path));
    while (number <= MAX_PICTURE_NUMBER && SD.exists(path)) {
        picturePath(++number, path, sizeof(path));
    }
    if (number > MAX_PICTURE_NUMBER) {
        selectTouchBus();
        showMessage("No free file names");
        return;
    }

    bool saved = false;
    File file = SD.open(path, FILE_WRITE);
    if (file) {
        const size_t size = writePicture(file);
        file.close();
        // Closing can fail silently on a full card, so check what was stored.
        file = SD.open(path, FILE_READ);
        saved = size > 0 && file && file.size() == size;
        if (file) file.close();
        if (!saved) SD.remove(path);
    }
    if (!saved) sdCardMounted = false; // the card may have been removed
    selectTouchBus();

    char message[40];
    snprintf(message, sizeof(message), "saved as %s", path + 1);
    showMessage(saved ? message : "Save failed");
}

void clearCommand() {
    const Rect area = {70, 70, 220, 100};
    const Rect buttons[] = {{90, 120, 80, 32}, {190, 120, 80, 32}};
    beginOverlay(area);
    drawOverlayText("Are you sure?", {area.x, area.y + 8, area.width, 32});
    drawOverlayButton("Yes", buttons[0]);
    drawOverlayButton("No", buttons[1]);
    showOverlay();
    const bool confirmed = waitForButton(buttons, 2, 1) == 0;

    if (confirmed) {
        fillCanvasRect(PALETTE_WIDTH, 0, PICTURE_WIDTH, PICTURE_HEIGHT, COLOR_BLACK);
    }
    hideOverlay();
}

// Finds the highest numbered pictures, newest first. Returns -1 on a card error.
int findRecentPictures(int *numbers, int capacity) {
    File root = SD.open("/");
    if (!root) return -1;

    int count = 0;
    for (File file = root.openNextFile(); file; file = root.openNextFile()) {
        const int number = file.isDirectory() ? -1 : pictureNumber(file.name());
        file.close();
        if (number < 0) continue;

        int position = count;
        while (position > 0 && numbers[position - 1] < number) position--;
        if (position >= capacity) continue;
        if (count < capacity) count++;
        for (int i = count - 1; i > position; i--) numbers[i] = numbers[i - 1];
        numbers[position] = number;
    }
    root.close();
    return count;
}

void loadCommand() {
    static const int MAX_LISTED = 7;
    static const int ROW_HEIGHT = 24;
    if (!openSdCard()) {
        showMessage("SD card not available");
        return;
    }
    int numbers[MAX_LISTED];
    const int count = findRecentPictures(numbers, MAX_LISTED);
    if (count < 0) sdCardMounted = false;
    selectTouchBus();
    if (count <= 0) {
        showMessage(count < 0 ? "Cannot read SD card" : "No saved pictures");
        return;
    }

    const Rect area = {70, 6, 220, 32 + (count + 1) * ROW_HEIGHT + 4};
    beginOverlay(area);
    drawOverlayText("Load picture", {area.x, area.y, area.width, 32});
    Rect buttons[MAX_LISTED + 1];
    char path[24];
    for (int i = 0; i <= count; i++) {
        buttons[i] = {area.x + 10, area.y + 32 + i * ROW_HEIGHT,
                      area.width - 20, ROW_HEIGHT - 2};
        if (i < count) picturePath(numbers[i], path, sizeof(path));
        drawOverlayButton(i < count ? path + 1 : "Cancel", buttons[i]);
    }
    showOverlay();
    const int choice = waitForButton(buttons, count + 1, 0);
    hideOverlay();
    if (choice == count) return;

    picturePath(numbers[choice], path, sizeof(path));
    const bool loaded = openSdCard() && readPicture(path);
    if (!loaded) sdCardMounted = false;
    selectTouchBus();
    refreshScreen({PALETTE_WIDTH, 0, PICTURE_WIDTH, PICTURE_HEIGHT});
    if (!loaded) showMessage("Load failed");
}

void runCommand(int command) {
    switch (command) {
        case COMMAND_SAVE:
            saveCommand();
            break;
        case COMMAND_CLEAR:
            clearCommand();
            break;
        case COMMAND_LOAD:
            loadCommand();
            break;
        case COMMAND_BRUSH_LARGER:
            brushRadius = min(brushRadius + 1, MAX_BRUSH_RADIUS);
            drawBrushPreview();
            break;
        case COMMAND_BRUSH_SMALLER:
            brushRadius = max(brushRadius - 1, 0);
            drawBrushPreview();
            break;
        case COMMAND_FILL:
            fillTool = !fillTool;
            drawFillBox();
            break;
    }
}

void pressSideBar(int y) {
    const int box = sideBarBoxAt(y);
    if (box == MENU_BOX) {
        showCommands(!showingCommands);
    } else if (showingCommands) {
        runCommand(box);
    } else {
        penColor = FIRST_PALETTE_COLOR + box;
        drawSideBar();
    }
}

void drawBrushAt(int x, int y) {
    fillCanvasCircle(x, y, brushRadius, PALETTE_WIDTH, penColor);
}

// Draws at a touched point, joined to the previous one while the touch is held.
void drawTouch(int x, int y) {
    if (x < PALETTE_WIDTH) {
        touchDrawing = false;
        return;
    }
    const int fromX = touchDrawing ? previousTouchX : x;
    const int fromY = touchDrawing ? previousTouchY : y;
    const int steps = max(abs(x - fromX), abs(y - fromY));
    for (int i = 1; i < steps; i++) {
        drawBrushAt(fromX + (x - fromX) * i / steps, fromY + (y - fromY) * i / steps);
    }
    drawBrushAt(x, y);
    previousTouchX = x;
    previousTouchY = y;
    touchDrawing = true;
}

// A touch keeps the meaning it began with: a finger that slides off the side bar
// does not draw.
void handleTouch(const Touch &touch) {
    if (touch.pressed) {
        if (touch.x < PALETTE_WIDTH) {
            pressSideBar(touch.y);
            return;
        }
        touchOnPicture = true;
        showCommands(false);
        if (fillTool) paintRegion(touch.x, touch.y, penColor);
    }
    if (touchOnPicture && !fillTool) drawTouch(touch.x, touch.y);
}

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }

    tft.fillScreen(ILI9341_BLACK);
    Wire.begin(ADS1115_SDA_PIN, ADS1115_SCL_PIN);
    adsInitialized = ads.begin(ADS1115_ADDRESS, &Wire);
    if (adsInitialized) {
        ads.setGain(GAIN_ONE);
        ads.setDataRate(RATE_ADS1115_860SPS); // three reads per frame
        centerX = calibrateCenter(0);
        centerY = calibrateCenter(1);
        Serial.println("ADS1115 controls initialized");
    } else {
        Serial.println("No ADS1115, using touch only");
    }
    cursorVisible = adsInitialized;

    initSdCard();

    drawSideBar();
    if (cursorVisible) drawCursor(true);
}

void loop() {
    const unsigned long frameStart = millis();
    const Input input = readInput();
    const bool tapped = input.fireTapped || input.paintTapped;
    if (!input.firePressed) drawing = false;

    const Touch touch = readTouch();
    if (!touch.down) touchDrawing = false;

    // Without the joystick the cursor would stay where it is for good.
    const bool cursorLost = cursorVisible && !adsInitialized;

    const bool messageExpired =
        messageVisible && (tapped || touch.pressed || millis() - messageStart >= MESSAGE_TIME_MS);

    if (input.moving || tapped || touch.down || messageExpired || cursorLost) {
        drawCursor(false);
        if (messageExpired) hideOverlay();

        if (touch.down || cursorLost) cursorVisible = false;
        if (touch.down) handleTouch(touch);
        // Using the joystick or its buttons brings the cursor back.
        if (input.moving || tapped) cursorVisible = true;

        if (input.fireTapped) {
            if (cursorX < PALETTE_WIDTH) {
                pressSideBar(cursorY);
            } else if (fillTool) {
                paintRegion(cursorX, cursorY, penColor);
            } else {
                drawing = true;
                drawBrushAt(cursorX, cursorY);
            }
        }
        if (input.paintTapped) {
            paintRegion(cursorX, cursorY, penColor);
        }

        // Move one pixel at a time so holding fire draws an unbroken line.
        for (int i = cursorSteps(input); i > 0; i--) {
            if (cursorX == 0 && input.dx < 0) showCommands(true);
            moveCursorOneStep(input);
            if (cursorX >= PALETTE_WIDTH) {
                showCommands(false);
                if (drawing) drawBrushAt(cursorX, cursorY);
            }
        }

        if (cursorVisible) drawCursor(true);
    }

    waitForNextFrame(frameStart);
}
