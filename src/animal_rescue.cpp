// ==========================================
// Animal Rescue - a virtual puppy
//
// The GIF and PNG playback comes from sdcard_test.cpp. It is adapted to draw
// inside the puppy area, shrinking pictures that are too large for it.
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_sdcard.h"

#include <SD.h>
#include <PNGdec.h>
#undef INTELSHORT
#undef INTELLONG
#include <AnimatedGIF.h>
#include <stdlib.h>
#include <string.h>


// CYD Application Package Information
#define CYD_APP_NAME       "Animal Rescue"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/puppy.png"
#define CYD_APP_ID         "animal_rescue"
// SD card folder that cyd-package.py uploads with the app
#define CYD_APP_ASSETPATH  "/AR"

namespace {

/* ===== SETTINGS ===== */
const char ASSET_DIRECTORY[] = CYD_APP_ASSETPATH "/puppy/";
const char STATIC_IMAGE[] = "happy.png";

const uint32_t GIF_FRAME_INTERVAL_MS = 125; // the GIFs are made for 8 FPS
const uint8_t MAX_PLAYBACK_FAILURES = 3;    // then the fallback is used instead
const uint32_t STATIC_ACTION_MS = 2000;     // length of an action without animation
const uint32_t STATS_INTERVAL_MS = 60000;
const uint32_t RANDOM_BEHAVIOR_MIN_MS = 15000;
const uint32_t RANDOM_BEHAVIOR_MAX_MS = 40000;
const uint32_t TOUCH_DEBOUNCE_MS = 120;
const uint32_t POPUP_TIME_MS = 2500;
const int FULL_HUNGER = 10;         // feeding below this hunger is overfeeding
const int OVERFEEDING_DAMAGE = 10;  // health lost each time

struct Rect {
    int x;
    int y;
    int width;
    int height;

    bool contains(int px, int py) const {
        return px >= x && px < x + width && py >= y && py < y + height;
    }
};

// Statistics on the left, the puppy in the middle, buttons on the right.
const Rect PUPPY_AREA = {82, 2, 156, 210};
const Rect POPUP = {82, 2, 156, 48}; // as wide as the puppy area
const int LABEL_Y = 218;
const int STATS_X = 4;
const int STATS_WIDTH = 74;
const int STATS_TOP = 14;
const int STATS_SPACING = 74;
const Rect OK_BUTTON = {110, 190, 100, 42};

/* ===== ANIMATIONS ===== */
enum AnimationId {
    ANIM_IDLE,
    ANIM_HAPPY,
    ANIM_HUNGRY,
    ANIM_SAD,
    ANIM_SICK,
    ANIM_EATING,
    ANIM_DRINKING,
    ANIM_PLAYING,
    ANIM_PETTED,
    ANIM_SLEEPING,
    ANIM_SCRATCHING,
    ANIM_YAWNING,
    ANIM_EXCITED,
    ANIM_CURIOUS,
    ANIM_ATTENTION,
    ANIM_MEDICINE,
    ANIM_WALKING,
    ANIM_COUNT
};

struct Animation {
    const char *filename;
    bool present;     // found on the SD card at startup
    uint8_t failures; // times it could not be opened or decoded
};

Animation animations[ANIM_COUNT] = {
    {"idle.gif"}, {"happy.gif"}, {"hungry.gif"}, {"sad.gif"},
    {"sick.gif"}, {"eating.gif"}, {"drinking.gif"}, {"playing.gif"},
    {"petted.gif"}, {"sleeping.gif"}, {"scratching.gif"},
    {"yawning.gif"}, {"excited.gif"}, {"curious.gif"}, {"attention.gif"},
    {"medicine.gif"}, {"walking.gif"}
};
bool staticImagePresent = false;

const AnimationId RANDOM_BEHAVIORS[] = {
    ANIM_SCRATCHING, ANIM_YAWNING, ANIM_CURIOUS, ANIM_ATTENTION, ANIM_SLEEPING
};
const int RANDOM_BEHAVIOR_COUNT =
    sizeof(RANDOM_BEHAVIORS) / sizeof(RANDOM_BEHAVIORS[0]);

/* ===== GAME STATE ===== */
enum PuppyState {
    PUPPY_SICK,
    PUPPY_HUNGRY,
    PUPPY_SAD,
    PUPPY_HAPPY,
    PUPPY_IDLE
};

// Something that plays once and then returns to the normal animation.
enum Activity {
    ACTIVITY_NONE,
    ACTIVITY_ACTION, // started by the player
    ACTIVITY_RANDOM  // personality animation, the player can interrupt it
};

enum StatId {
    STAT_HEALTH,
    STAT_HAPPINESS,
    STAT_HUNGER,
    STAT_COUNT
};

struct Stat {
    const char *name;
    uint16_t color;
    int value;
    int shown; // value on the screen, -1 = not drawn yet
};

Stat stats[STAT_COUNT] = {
    {"Health", ILI9341_GREEN, 100, -1},
    {"Happiness", ILI9341_YELLOW, 80, -1},
    {"Hunger", ILI9341_ORANGE, 20, -1}
};

PuppyState puppyState = PUPPY_IDLE;
Activity activity = ACTIVITY_NONE;
AnimationId activityAnimation = ANIM_IDLE;
uint32_t lastStatsUpdate = 0;
uint32_t nextRandomBehavior = 0;
bool walkNext = false;  // PLAY alternates between playing and walking
bool drinkNext = false; // FEED alternates between eating and drinking

struct ActionButton {
    const char *label;
    uint16_t color;
    void (*handler)();
};

void handleFeed();
void handlePlay();
void handlePet();
void handleMedicine();

const ActionButton actionButtons[] = {
    {"FEED", ILI9341_MAROON, handleFeed},
    {"PLAY", ILI9341_NAVY, handlePlay},
    {"PET", ILI9341_PURPLE, handlePet},
    {"MEDICINE", ILI9341_DARKGREEN, handleMedicine}
};
const int ACTION_BUTTON_COUNT = sizeof(actionButtons) / sizeof(actionButtons[0]);
bool buttonsShownEnabled = false;

bool touchWasDown = false;
bool touchArmed = false;
uint32_t lastTouchTime = 0;

/* ===== PLAYBACK STATE ===== */
PNG pngDecoder;
File pngFile;
AnimatedGIF gifDecoder;
File gifFile;
uint16_t pngLineBuffer[SCREEN_WIDTH];
// One buffer for the largest picture, allocated once at startup.
uint16_t *gifCanvasBuffer = nullptr;

bool gifFileOpen = false;
bool gifPlaybackActive = false;
bool gifNeedsReset = false;
bool gifFrameStartPending = false;
Rect gifPreviousFrame = {0, 0, 0, 0}; // to be cleared before the next frame
uint32_t nextGifFrameAt = 0;

// The animation the game asked for. It can differ from the file being shown.
AnimationId requestedAnimation = ANIM_COUNT;
AnimationId playingAnimation = ANIM_COUNT;
bool animationFinished = false; // played through once
bool staticShown = false;       // happy.png or the placeholder is on the screen
uint32_t staticSince = 0;

bool popupVisible = false; // the overfeeding message
uint32_t popupSince = 0;

int sourceWidth = 0; // size of the picture before shrinking
int sourceHeight = 0;
Rect picture = {0, 0, 0, 0}; // where it is drawn on the screen

/* ===== PICTURE PLACEMENT ===== */
// First screen pixel that shows a source position (rounds up).
int scaledPosition(int position, int sourceSize, int targetSize) {
    return (position * targetSize + sourceSize - 1) / sourceSize;
}

// Centers a picture above the label, shrinking it if necessary.
void placePicture(int width, int height) {
    sourceWidth = width;
    sourceHeight = height;
    picture.width = width;
    picture.height = height;
    if (picture.width > PUPPY_AREA.width) {
        picture.height = max(1, height * PUPPY_AREA.width / width);
        picture.width = PUPPY_AREA.width;
    }
    if (picture.height > PUPPY_AREA.height) {
        picture.width = max(1, width * PUPPY_AREA.height / height);
        picture.height = PUPPY_AREA.height;
    }
    picture.x = PUPPY_AREA.x + (PUPPY_AREA.width - picture.width) / 2;
    picture.y = PUPPY_AREA.y + PUPPY_AREA.height - picture.height;
}

// Clears the part of the puppy area that the current picture does not cover.
void clearAroundPicture() {
    const int right = picture.x + picture.width;
    const int areaRight = PUPPY_AREA.x + PUPPY_AREA.width;
    tft.fillRect(PUPPY_AREA.x, PUPPY_AREA.y, PUPPY_AREA.width,
        picture.y - PUPPY_AREA.y, ILI9341_BLACK);
    tft.fillRect(PUPPY_AREA.x, picture.y, picture.x - PUPPY_AREA.x,
        picture.height, ILI9341_BLACK);
    tft.fillRect(right, picture.y, areaRight - right, picture.height,
        ILI9341_BLACK);
}

/* ===== PNG PLAYBACK (from sdcard_test) ===== */
void *pngOpen(const char *filename, int32_t *size) {
    pngFile = SD.open(filename, FILE_READ);
    if (!pngFile) {
        *size = 0;
        return nullptr;
    }
    *size = static_cast<int32_t>(pngFile.size());
    return &pngFile;
}

void pngClose(void *handle) {
    File *file = static_cast<File *>(handle);
    if (file != nullptr && *file) {
        file->close();
    }
}

int32_t pngRead(PNGFILE *file, uint8_t *buffer, int32_t length) {
    File *source = static_cast<File *>(file->fHandle);
    return source != nullptr && *source ? source->read(buffer, length) : 0;
}

int32_t pngSeek(PNGFILE *file, int32_t position) {
    File *source = static_cast<File *>(file->fHandle);
    if (source == nullptr || !*source || position < 0) {
        return 0;
    }
    return source->seek(static_cast<uint32_t>(position)) ? 1 : 0;
}

int pngDraw(PNGDRAW *draw) {
    const int row = scaledPosition(draw->y, sourceHeight, picture.height);
    if (row == scaledPosition(draw->y + 1, sourceHeight, picture.height)) {
        return 1; // this line is dropped by shrinking
    }
    pngDecoder.getLineAsRGB565(draw, pngLineBuffer,
        PNG_RGB565_LITTLE_ENDIAN, 0x000000);
    for (int x = 0; x < picture.width; ++x) {
        pngLineBuffer[x] = pngLineBuffer[x * sourceWidth / picture.width];
    }
    tft.drawRGBBitmap(picture.x, picture.y + row, pngLineBuffer,
        picture.width, 1);
    return 1;
}

// Expects the SPI bus to be on the SD card.
bool displayPng(const char *path) {
    if (pngDecoder.open(path, pngOpen, pngClose, pngRead, pngSeek, pngDraw) !=
        PNG_SUCCESS) {
        pngClose(&pngFile);
        return false;
    }
    const int width = pngDecoder.getWidth();
    const int height = pngDecoder.getHeight();
    bool displayed = false;
    if (width > 0 && height > 0 && width <= SCREEN_WIDTH) {
        placePicture(width, height);
        clearAroundPicture();
        displayed = pngDecoder.decode(nullptr, 0) == PNG_SUCCESS;
    }
    pngDecoder.close();
    return displayed;
}

/* ===== GIF PLAYBACK (from sdcard_test) ===== */
void *gifOpen(const char *filename, int32_t *size) {
    gifFile = SD.open(filename, FILE_READ);
    if (!gifFile) {
        *size = 0;
        return nullptr;
    }
    *size = static_cast<int32_t>(gifFile.size());
    return &gifFile;
}

void gifClose(void *handle) {
    File *file = static_cast<File *>(handle);
    if (file != nullptr && *file) {
        file->close();
    }
}

int32_t gifRead(GIFFILE *file, uint8_t *buffer, int32_t length) {
    File *source = static_cast<File *>(file->fHandle);
    if (source == nullptr || !*source || length <= 0) {
        return 0;
    }

    int32_t remaining = file->iSize - file->iPos;
    if (remaining <= 0) {
        return 0;
    }
    int32_t bytesToRead = length;
    if (remaining < bytesToRead) {
        bytesToRead = remaining - 1;
    }
    if (bytesToRead <= 0) {
        return 0;
    }
    int32_t bytesRead = static_cast<int32_t>(source->read(
        buffer, static_cast<size_t>(bytesToRead)));
    file->iPos = static_cast<int32_t>(source->position());
    return bytesRead;
}

int32_t gifSeek(GIFFILE *file, int32_t position) {
    File *source = static_cast<File *>(file->fHandle);
    if (source == nullptr || !*source || position < 0 ||
        !source->seek(static_cast<uint32_t>(position))) {
        return -1;
    }
    file->iPos = static_cast<int32_t>(source->position());
    return file->iPos;
}

void gifDraw(GIFDRAW *draw) {
    const int left = scaledPosition(draw->iX, sourceWidth, picture.width);
    const int right = min(picture.width,
        scaledPosition(draw->iX + draw->iWidth, sourceWidth, picture.width));

    if (gifFrameStartPending) {
        // Remove the previous frame if it asked for that. Unlike sdcard_test,
        // keep it otherwise: the GIF may only store what changes.
        for (int y = 0; y < gifPreviousFrame.height; ++y) {
            memset(gifCanvasBuffer +
                (gifPreviousFrame.y + y) * picture.width + gifPreviousFrame.x,
                0, gifPreviousFrame.width * sizeof(uint16_t));
        }
        const int top = scaledPosition(draw->iY, sourceHeight, picture.height);
        const int bottom = min(picture.height, scaledPosition(
            draw->iY + draw->iHeight, sourceHeight, picture.height));
        gifPreviousFrame = {0, 0, 0, 0};
        if (draw->ucDisposalMethod >= 2) {
            gifPreviousFrame = {left, top, max(0, right - left),
                max(0, bottom - top)};
        }
        gifFrameStartPending = false;
    }

    const int sourceY = draw->iY + draw->y;
    const int row = scaledPosition(sourceY, sourceHeight, picture.height);
    if (row >= picture.height ||
        row == scaledPosition(sourceY + 1, sourceHeight, picture.height)) {
        return; // outside the picture, or dropped by shrinking
    }

    const uint8_t *pixels = draw->pPixels;
    uint16_t *destination = gifCanvasBuffer + row * picture.width;
    for (int x = left; x < right; ++x) {
        const uint8_t pixel = pixels[x * sourceWidth / picture.width - draw->iX];
        if (!draw->ucHasTransparency || pixel != draw->ucTransparent) {
            destination[x] = draw->pPalette[pixel];
        }
    }
}

void pushCanvasRows(int first, int last) {
    if (last > first) {
        tft.drawRGBBitmap(picture.x, picture.y + first,
            gifCanvasBuffer + first * picture.width, picture.width,
            last - first);
    }
}

// Shows the canvas, leaving out the rows covered by the pop-up.
void pushCanvas() {
    if (!popupVisible) {
        pushCanvasRows(0, picture.height);
        return;
    }
    const int top = constrain(POPUP.y - picture.y, 0, picture.height);
    const int bottom =
        constrain(POPUP.y + POPUP.height - picture.y, 0, picture.height);
    pushCanvasRows(0, top);
    pushCanvasRows(bottom, picture.height);
}

// Decodes and shows the next frame. Expects the bus to be on the SD card.
bool showNextGifFrame() {
    gifFrameStartPending = true;
    const int frameResult = gifDecoder.playFrame(false, nullptr);
    const int error = gifDecoder.getLastError();
    // Data after the last frame is reported as an empty frame, not a failure.
    if (frameResult < 0 || (error != GIF_SUCCESS && error != GIF_EMPTY_FRAME)) {
        return false;
    }
    if (error == GIF_SUCCESS) {
        pushCanvas();
    }
    gifNeedsReset = frameResult == 0;
    return true;
}

void clearGifCanvas() {
    memset(gifCanvasBuffer, 0,
        static_cast<size_t>(picture.width) * picture.height * sizeof(uint16_t));
    gifPreviousFrame = {0, 0, 0, 0};
}

// Expects the SPI bus to be on the SD card.
void closeGifPlayback() {
    gifPlaybackActive = false;
    gifNeedsReset = false;
    if (gifFileOpen) {
        gifDecoder.close();
        gifFileOpen = false;
    }
}

// Opens a GIF and shows its first frame. Expects the bus to be on the SD card.
bool displayGif(const char *path) {
    if (gifCanvasBuffer == nullptr) {
        return false;
    }
    if (!gifDecoder.open(path, gifOpen, gifClose, gifRead, gifSeek, gifDraw)) {
        gifClose(&gifFile);
        return false;
    }
    gifFileOpen = true;

    const int width = gifDecoder.getCanvasWidth();
    const int height = gifDecoder.getCanvasHeight();
    if (width <= 0 || height <= 0) {
        closeGifPlayback();
        return false;
    }
    placePicture(width, height);
    clearGifCanvas();
    if (!showNextGifFrame()) {
        closeGifPlayback();
        return false;
    }
    clearAroundPicture();
    gifPlaybackActive = true;
    nextGifFrameAt = millis() + GIF_FRAME_INTERVAL_MS;
    return true;
}

/* ===== ANIMATION CONTROL ===== */
void assetPath(const char *filename, char *path, size_t size) {
    snprintf(path, size, "%s%s", ASSET_DIRECTORY, filename);
}

void recordPlaybackFailure(AnimationId id) {
    animations[id].failures++;
    Serial.printf("Could not play %s (attempt %d of %d)\n",
        animations[id].filename, animations[id].failures,
        MAX_PLAYBACK_FAILURES);
}

bool tryAnimation(AnimationId id) {
    if (!animations[id].present ||
        animations[id].failures >= MAX_PLAYBACK_FAILURES) {
        return false;
    }
    char path[48];
    assetPath(animations[id].filename, path, sizeof(path));
    if (!displayGif(path)) {
        recordPlaybackFailure(id);
        return false;
    }
    playingAnimation = id;
    staticShown = false;
    return true;
}

// Shows happy.png, or a text placeholder if that is not possible either.
void showStaticImage() {
    staticSince = millis();
    playingAnimation = ANIM_COUNT;
    if (staticShown) {
        return;
    }
    staticShown = true;

    if (staticImagePresent) {
        char path[48];
        assetPath(STATIC_IMAGE, path, sizeof(path));
        if (displayPng(path)) {
            return;
        }
        Serial.println("Could not display happy.png");
        staticImagePresent = false;
    }
    tft.fillRect(PUPPY_AREA.x, PUPPY_AREA.y, PUPPY_AREA.width,
        PUPPY_AREA.height, ILI9341_BLACK);
    tft.drawRect(PUPPY_AREA.x + 8, PUPPY_AREA.y + 50, PUPPY_AREA.width - 16,
        110, ILI9341_DARKGREY);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(PUPPY_AREA.x + (PUPPY_AREA.width - 5 * 12) / 2,
        PUPPY_AREA.y + 98);
    tft.print("PUPPY");
}

void drawPopup() {
    tft.fillRoundRect(POPUP.x, POPUP.y, POPUP.width, POPUP.height, 8,
        ILI9341_RED);
    tft.drawRoundRect(POPUP.x, POPUP.y, POPUP.width, POPUP.height, 8,
        ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(POPUP.x + (POPUP.width - 8 * 12) / 2, POPUP.y + 7);
    tft.print("Too much");
    tft.setCursor(POPUP.x + (POPUP.width - 5 * 12) / 2, POPUP.y + 26);
    tft.print("food!");
}

void showPopup() {
    popupVisible = true;
    popupSince = millis();
    drawPopup();
}

// Removes the pop-up when its time is up and restores what was behind it.
void updatePopup() {
    if (!popupVisible || millis() - popupSince < POPUP_TIME_MS) {
        return;
    }
    popupVisible = false;
    tft.fillRect(POPUP.x, POPUP.y, POPUP.width, POPUP.height, ILI9341_BLACK);
    if (gifPlaybackActive) {
        pushCanvas();
        return;
    }
    const uint32_t since = staticSince; // an action may be timed by this
    staticShown = false;
    selectSdBus();
    showStaticImage();
    selectTouchBus();
    staticSince = since;
}

void drawAnimationName() {
    char label[40];
    snprintf(label, sizeof(label), "Animation: %s",
        animations[requestedAnimation].filename);
    tft.fillRect(PUPPY_AREA.x, LABEL_Y, PUPPY_AREA.width, 8, ILI9341_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(PUPPY_AREA.x +
        (PUPPY_AREA.width - static_cast<int>(strlen(label)) * 6) / 2, LABEL_Y);
    tft.print(label);
}

// Starts an animation, or the best available replacement for it.
void startAnimation(AnimationId id) {
    requestedAnimation = id;
    animationFinished = false;
    drawAnimationName();

    if (!selectSdBus()) {
        Serial.println("ERROR: Could not configure SD card SPI bus");
    }
    closeGifPlayback();
    if (!tryAnimation(id) && (id == ANIM_IDLE || !tryAnimation(ANIM_IDLE))) {
        showStaticImage();
    }
    if (popupVisible) {
        drawPopup(); // the new picture may have covered it
    }
    if (!selectTouchBus()) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
}

// Shows the next frame when it is due.
void updateAnimation() {
    if (!gifPlaybackActive) {
        if (millis() - staticSince >= STATIC_ACTION_MS) {
            animationFinished = true;
        }
        return;
    }
    if (static_cast<int32_t>(millis() - nextGifFrameAt) < 0) {
        return;
    }
    if (gifNeedsReset) {
        // The last frame has been shown for its full time.
        animationFinished = true;
        if (activity != ACTIVITY_NONE) {
            return; // plays only once
        }
    }

    if (!selectSdBus()) {
        Serial.println("ERROR: Could not configure SD card SPI bus for GIF");
    }
    if (gifNeedsReset) {
        gifDecoder.reset();
        clearGifCanvas();
    }
    const bool shown = showNextGifFrame();
    if (!shown) {
        closeGifPlayback();
    }
    if (!selectTouchBus()) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
    if (!shown) {
        recordPlaybackFailure(playingAnimation);
        startAnimation(requestedAnimation);
        return;
    }

    // Keep a steady rate, unless decoding cannot keep up.
    nextGifFrameAt += GIF_FRAME_INTERVAL_MS;
    if (static_cast<int32_t>(millis() - nextGifFrameAt) > 0) {
        nextGifFrameAt = millis();
    }
}

/* ===== SCREEN ===== */
Rect actionButtonRect(int index) {
    return {242, 4 + index * 59, 74, 54};
}

void drawActionIcon(int index, int x, int y) {
    switch (index) {
        case 0: // bowl of food
            tft.fillCircle(x, y, 7, ILI9341_ORANGE);
            tft.fillRoundRect(x - 13, y, 26, 11, 4, ILI9341_WHITE);
            break;
        case 1: // ball
            tft.fillCircle(x, y, 11, ILI9341_YELLOW);
            tft.fillCircle(x - 4, y - 4, 3, ILI9341_WHITE);
            break;
        case 2: // heart
            tft.fillCircle(x - 5, y - 4, 6, ILI9341_PINK);
            tft.fillCircle(x + 5, y - 4, 6, ILI9341_PINK);
            tft.fillTriangle(x - 11, y - 1, x + 11, y - 1, x, y + 11,
                ILI9341_PINK);
            break;
        case 3: // medical cross
            tft.fillRoundRect(x - 12, y - 12, 25, 25, 4, ILI9341_WHITE);
            tft.fillRect(x - 3, y - 9, 7, 19, ILI9341_RED);
            tft.fillRect(x - 9, y - 3, 19, 7, ILI9341_RED);
            break;
    }
}

// The buttons turn grey while an action is playing.
void drawActionButtons() {
    const bool enabled = activity != ACTIVITY_ACTION;
    for (int i = 0; i < ACTION_BUTTON_COUNT; ++i) {
        const Rect button = actionButtonRect(i);
        const char *label = actionButtons[i].label;
        tft.fillRoundRect(button.x, button.y, button.width, button.height, 8,
            enabled ? actionButtons[i].color : ILI9341_DARKGREY);
        tft.drawRoundRect(button.x, button.y, button.width, button.height, 8,
            ILI9341_WHITE);
        drawActionIcon(i, button.x + button.width / 2, button.y + 20);
        tft.setTextSize(1);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(button.x +
            (button.width - static_cast<int>(strlen(label)) * 6) / 2,
            button.y + 41);
        tft.print(label);
    }
    buttonsShownEnabled = enabled;
}

// Draws the statistics that changed since they were last drawn.
void drawStatistics() {
    for (int i = 0; i < STAT_COUNT; ++i) {
        Stat &stat = stats[i];
        if (stat.shown == stat.value) {
            continue;
        }
        const int top = STATS_TOP + i * STATS_SPACING;
        tft.setTextSize(1);
        tft.setTextColor(stat.color);
        tft.setCursor(STATS_X, top);
        tft.print(stat.name);

        tft.fillRect(STATS_X, top + 12, STATS_WIDTH, 14, ILI9341_BLACK);
        tft.setTextSize(2);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(STATS_X, top + 12);
        tft.print(stat.value);

        const int inner = STATS_WIDTH - 4;
        const int filled = inner * stat.value / 100;
        tft.drawRect(STATS_X, top + 32, STATS_WIDTH, 16, ILI9341_WHITE);
        tft.fillRect(STATS_X + 2, top + 34, filled, 12, stat.color);
        tft.fillRect(STATS_X + 2 + filled, top + 34, inner - filled, 12,
            ILI9341_BLACK);
        stat.shown = stat.value;
    }
}

void drawGameScreen() {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    for (int i = 0; i < STAT_COUNT; ++i) {
        stats[i].shown = -1;
    }
    drawStatistics();
    drawActionButtons();
}

/* ===== STARTUP CHECK ===== */
// Looks for every picture on the SD card and returns how many are missing.
int checkAssets() {
    if (!sdCardMounted || !selectSdBus()) {
        selectTouchBus();
        return ANIM_COUNT + 1; // everything
    }
    int missing = 0;
    char path[48];
    for (int i = 0; i < ANIM_COUNT; ++i) {
        assetPath(animations[i].filename, path, sizeof(path));
        animations[i].present = SD.exists(path);
        if (!animations[i].present) {
            missing++;
        }
    }
    assetPath(STATIC_IMAGE, path, sizeof(path));
    staticImagePresent = SD.exists(path);
    if (!staticImagePresent) {
        missing++;
    }
    selectTouchBus();
    return missing;
}

// Returns true once for each new press.
bool readTap(int *x, int *y) {
    if (!readStartupTouch(x, y)) {
        touchWasDown = false;
        touchArmed = true;
        return false;
    }
    const uint32_t now = millis();
    if (!touchArmed || touchWasDown || now - lastTouchTime < TOUCH_DEBOUNCE_MS) {
        return false;
    }
    touchWasDown = true;
    lastTouchTime = now;
    return true;
}

// Lists the missing files in two columns and waits for OK.
void showMissingAssetsScreen() {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 8);
    tft.print("Missing images:");
    tft.setTextSize(1);
    tft.setTextColor(sdCardMounted ? ILI9341_LIGHTGREY : ILI9341_RED);
    tft.setCursor(8, 30);
    tft.print(sdCardMounted ? ASSET_DIRECTORY : "SD card not available");
    Serial.println("Missing images:");

    tft.setTextColor(ILI9341_WHITE);
    int row = 0;
    for (int i = 0; i <= ANIM_COUNT; ++i) {
        const bool isStaticImage = i == ANIM_COUNT;
        if (isStaticImage ? staticImagePresent : animations[i].present) {
            continue;
        }
        const char *name =
            isStaticImage ? STATIC_IMAGE : animations[i].filename;
        tft.setCursor(8 + (row / 10) * 156, 46 + (row % 10) * 14);
        tft.print(name);
        Serial.println(name);
        row++;
    }

    tft.fillRoundRect(OK_BUTTON.x, OK_BUTTON.y, OK_BUTTON.width,
        OK_BUTTON.height, 8, ILI9341_DARKGREEN);
    tft.drawRoundRect(OK_BUTTON.x, OK_BUTTON.y, OK_BUTTON.width,
        OK_BUTTON.height, 8, ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(OK_BUTTON.x + (OK_BUTTON.width - 24) / 2, OK_BUTTON.y + 14);
    tft.print("OK");

    int x = 0;
    int y = 0;
    while (!readTap(&x, &y) || !OK_BUTTON.contains(x, y)) {
        delay(10);
    }
}

/* ===== GAME RULES ===== */
void changeStat(StatId id, int amount) {
    stats[id].value = constrain(stats[id].value + amount, 0, 100);
}

void updateStatistics() {
    while (millis() - lastStatsUpdate >= STATS_INTERVAL_MS) {
        lastStatsUpdate += STATS_INTERVAL_MS;
        changeStat(STAT_HUNGER, 2);
        changeStat(STAT_HAPPINESS, -1);
        if (stats[STAT_HUNGER].value > 70) {
            changeStat(STAT_HEALTH, -1);
        } else if (stats[STAT_HUNGER].value < 30) {
            changeStat(STAT_HEALTH, 1);
        }
    }
}

PuppyState evaluatePuppyState() {
    if (stats[STAT_HEALTH].value < 30) return PUPPY_SICK;
    if (stats[STAT_HUNGER].value > 70) return PUPPY_HUNGRY;
    if (stats[STAT_HAPPINESS].value < 20) return PUPPY_SAD;
    if (stats[STAT_HAPPINESS].value > 75) return PUPPY_HAPPY;
    return PUPPY_IDLE;
}

void scheduleRandomBehavior() {
    nextRandomBehavior = millis() +
        random(RANDOM_BEHAVIOR_MIN_MS, RANDOM_BEHAVIOR_MAX_MS);
}

void startActivity(Activity newActivity, AnimationId animation) {
    activity = newActivity;
    activityAnimation = animation;
}

void handleFeed() {
    if (stats[STAT_HUNGER].value < FULL_HUNGER) {
        Serial.println("Overfed");
        showPopup();
        changeStat(STAT_HEALTH, -OVERFEEDING_DAMAGE);
    }
    changeStat(STAT_HUNGER, -35);
    startActivity(ACTIVITY_ACTION, drinkNext ? ANIM_DRINKING : ANIM_EATING);
    drinkNext = !drinkNext;
}

void handlePlay() {
    changeStat(STAT_HAPPINESS, 20);
    changeStat(STAT_HUNGER, 5);
    startActivity(ACTIVITY_ACTION, walkNext ? ANIM_WALKING : ANIM_PLAYING);
    walkNext = !walkNext;
}

void handlePet() {
    changeStat(STAT_HAPPINESS, 10);
    startActivity(ACTIVITY_ACTION, ANIM_PETTED);
}

void handleMedicine() {
    changeStat(STAT_HEALTH, 25);
    startActivity(ACTIVITY_ACTION, ANIM_MEDICINE);
}

// Returns to the normal animation. The PLAY action, whether playing or walking,
// leaves a healthy, happy puppy excited.
void finishActivity() {
    const bool played = activity == ACTIVITY_ACTION &&
        (activityAnimation == ANIM_PLAYING || activityAnimation == ANIM_WALKING);
    activity = ACTIVITY_NONE;
    if (played && evaluatePuppyState() == PUPPY_HAPPY) {
        startActivity(ACTIVITY_RANDOM, ANIM_EXCITED);
    }
}

void processTouch() {
    int x = 0;
    int y = 0;
    if (!readTap(&x, &y) || activity == ACTIVITY_ACTION) {
        return;
    }
    for (int i = 0; i < ACTION_BUTTON_COUNT; ++i) {
        if (actionButtonRect(i).contains(x, y)) {
            Serial.printf("Action: %s\n", actionButtons[i].label);
            actionButtons[i].handler();
            return;
        }
    }
}

// Now and then the puppy does something by itself, if nothing is wrong.
void playRandomBehavior() {
    const bool content = puppyState == PUPPY_IDLE || puppyState == PUPPY_HAPPY;
    if (activity == ACTIVITY_RANDOM && !content) {
        activity = ACTIVITY_NONE; // critical conditions come first
    }
    if (activity != ACTIVITY_NONE || !content) {
        scheduleRandomBehavior();
        return;
    }
    if (static_cast<int32_t>(millis() - nextRandomBehavior) >= 0) {
        startActivity(ACTIVITY_RANDOM,
            RANDOM_BEHAVIORS[random(RANDOM_BEHAVIOR_COUNT)]);
    }
}

AnimationId selectAnimation() {
    if (activity != ACTIVITY_NONE) {
        return activityAnimation;
    }
    switch (puppyState) {
        case PUPPY_SICK:   return ANIM_SICK;
        case PUPPY_HUNGRY: return ANIM_HUNGRY;
        case PUPPY_SAD:    return ANIM_SAD;
        case PUPPY_HAPPY:  return ANIM_HAPPY;
        default:           return ANIM_IDLE;
    }
}

void initializeGame() {
    gifDecoder.begin(LITTLE_ENDIAN_PIXELS);
    gifCanvasBuffer = static_cast<uint16_t *>(malloc(
        static_cast<size_t>(PUPPY_AREA.width) * PUPPY_AREA.height *
        sizeof(uint16_t)));
    if (gifCanvasBuffer == nullptr) {
        Serial.println("Not enough memory for animations");
    }
    randomSeed(micros());

    initSdCard();
    if (checkAssets() > 0) {
        showMissingAssetsScreen();
    }

    drawGameScreen();
    selectSdBus();
    showStaticImage();
    selectTouchBus();
    lastStatsUpdate = millis();
    scheduleRandomBehavior();
}

} // namespace

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }
    initializeGame();
}

void loop() {
    updateStatistics();
    processTouch();
    if (activity != ACTIVITY_NONE && requestedAnimation == activityAnimation &&
        animationFinished) {
        finishActivity();
    }
    puppyState = evaluatePuppyState();
    playRandomBehavior();

    drawStatistics();
    if (buttonsShownEnabled != (activity != ACTIVITY_ACTION)) {
        drawActionButtons();
    }

    const AnimationId wanted = selectAnimation();
    if (wanted != requestedAnimation) {
        startAnimation(wanted);
    }
    updatePopup();
    updateAnimation();
    delay(5);
}
