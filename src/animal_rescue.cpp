// ==========================================
// Animal Rescue - a virtual puppy
//
// The GIF and PNG playback comes from sdcard_test.cpp. It is adapted to draw
// inside the puppy area, shrinking pictures that are too large for it.
//
// A new game starts with a pre-game: the player catches the lost puppy by
// touching the screen, or with a joystick on an ADS1115 if there is one.
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_sdcard.h"
#include "common_keyboard.h"

#include <SD.h>
#include <PNGdec.h>
#if PNG_MAX_BUFFERED_PIXELS < 2 * (320 * 4 + 1) + 30
#error "Set PNG_MAX_BUFFERED_PIXELS in platformio.ini, see env:animal_rescue"
#endif
#undef INTELSHORT
#undef INTELLONG
#include <AnimatedGIF.h>
#include <Wire.h>
#include <Adafruit_ADS1X15.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <limits.h>
#include <math.h>
#include <new>
#include <stdlib.h>
#include <string.h>
#include <utility>


// CYD Application Package Information
#define CYD_APP_NAME       "Animal Rescue"
#define CYD_APP_VERSION    "1.0.5"
#define CYD_APP_ICON       "art/puppy.png"
#define CYD_APP_ID         "animal_rescue"
// SD card folder that cyd-package.py uploads with the app
#define CYD_APP_ASSETPATH  "/AR"

namespace {

/* ===== SETTINGS ===== */
const char ASSET_DIRECTORY[] = CYD_APP_ASSETPATH "/puppy/";
const char STATIC_IMAGE[] = "happy.png";
const char BACKGROUND_IMAGE[] = CYD_APP_ASSETPATH "/background.png"; // 320x240
const char GIRL_ANIMATION[] = CYD_APP_ASSETPATH "/walkinggirl.gif";
const char PUPPY_ANIMATION[] = CYD_APP_ASSETPATH "/puppy/puppywalking.gif";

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

// Pre-game
const float GIRL_SPEED = 90;   // pixels per second
const float PUPPY_SPEED = 75;
const float CATCH_DISTANCE = 20; // between the centers, in pixels
const float AVOID_DISTANCE = 60; // the puppy's way is blocked if you are nearer
const uint32_t TURN_INTERVAL_MS = 700; // shortest time between two turns
const int CORNER_INSET_MIN = 1;  // the puppy stops this far from the edges,
const int CORNER_INSET_MAX = 10; // in percent of the screen
const uint32_t CAUGHT_PAUSE_MS = 700;
const uint32_t SPRITE_FRAME_INTERVAL_MS = 125;
const int MAX_SPRITE_SIZE = 100;
const int REPLACEMENT_SIZE = 30;
const uint16_t GRASS_COLOR = 0x9E89;       // without background.png
const uint16_t TRANSPARENT_PIXEL = 0x0020; // almost black, not used by pictures

// The rescued animal is in a bad state.
const int NEW_GAME_HEALTH = 35;
const int NEW_GAME_HAPPINESS = 15;
const int NEW_GAME_HUNGER = 80;

const int MAX_NAME_LENGTH = 12;
const uint32_t KEY_RELEASE_MS = 60; // shorter gaps are the same key press
const uint32_t SAVE_INTERVAL_MS = 60000;
const char SAVE_NAMESPACE[] = "animal_rescue";
const char SAVE_KEY[] = "game";
const uint8_t SAVE_VERSION = 1;

// Joystick, wired like in blaster_ads1115.cpp
const int ADS1115_SDA_PIN = 27;
const int ADS1115_SCL_PIN = 22;
const uint8_t ADS1115_ADDRESS = 0x48;
const int ADS1115_CENTER = 13200;          // half of 3.3 V
const int ADS1115_CENTER_TOLERANCE = 4000; // accepted when finding the center
const int ADS1115_DEADZONE = 3000;
const uint32_t JOYSTICK_TIMEOUT_MS = 100;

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
const int NAME_Y = 214;
const int LABEL_Y = 231;
const int STATS_X = 4;
const int STATS_WIDTH = 74;
const int STATS_TOP = 14;
const int STATS_SPACING = 74;
const Rect OK_BUTTON = {110, 194, 100, 42};
const Rect CONTINUE_BUTTON = {40, 84, 240, 56};
const Rect NEW_GAME_BUTTON = {40, 156, 240, 56};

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
    {"Food", ILI9341_ORANGE, 20, -1}
};

char animalName[MAX_NAME_LENGTH + 1] = "";
uint32_t lastSaveTime = 0;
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

// The value the player sees. For all statistics a high number is good, so hunger
// is shown the other way around, as "Food": 100 = not hungry at all, 0 = starving. The game
// and the saved game still count hunger up.
int displayedValue(int id, int value) {
    return id == STAT_HUNGER ? 100 - value : value;
}

// Draws the statistics that changed since they were last drawn.
void drawStatistics() {
    for (int i = 0; i < STAT_COUNT; ++i) {
        Stat &stat = stats[i];
        if (stat.shown == stat.value) {
            continue;
        }
        const int displayed = displayedValue(i, stat.value);
        const int top = STATS_TOP + i * STATS_SPACING;
        tft.setTextSize(1);
        tft.setTextColor(stat.color);
        tft.setCursor(STATS_X, top);
        tft.print(stat.name);

        tft.fillRect(STATS_X, top + 12, STATS_WIDTH, 14, ILI9341_BLACK);
        tft.setTextSize(2);
        tft.setTextColor(ILI9341_WHITE);
        tft.setCursor(STATS_X, top + 12);
        tft.print(displayed);

        const int inner = STATS_WIDTH - 4;
        const int filled = inner * displayed / 100;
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
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_CYAN);
    tft.setCursor(PUPPY_AREA.x + (PUPPY_AREA.width -
        static_cast<int>(strlen(animalName)) * 12) / 2, NAME_Y);
    tft.print(animalName);
}

/* ===== STARTUP CHECK ===== */
// The pictures of the pre-game.
struct PregameAsset {
    const char *path;
    bool present;
};

PregameAsset pregameAssets[] = {
    {BACKGROUND_IMAGE}, {GIRL_ANIMATION}, {PUPPY_ANIMATION}
};
const int PREGAME_ASSET_COUNT =
    sizeof(pregameAssets) / sizeof(pregameAssets[0]);

// Looks for every picture on the SD card and returns how many are missing.
int checkAssets() {
    if (!sdCardMounted || !selectSdBus()) {
        selectTouchBus();
        return PREGAME_ASSET_COUNT + ANIM_COUNT + 1; // everything
    }
    int missing = 0;
    for (PregameAsset &asset : pregameAssets) {
        asset.present = SD.exists(asset.path);
        if (!asset.present) {
            missing++;
        }
    }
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
    tft.print(sdCardMounted ? "On the SD card" : "SD card not available");
    Serial.println("Missing images:");

    tft.setTextColor(ILI9341_WHITE);
    int row = 0;
    for (int i = 0; i < PREGAME_ASSET_COUNT + ANIM_COUNT + 1; ++i) {
        const int animation = i - PREGAME_ASSET_COUNT;
        char path[48];
        bool present = false;
        if (animation < 0) {
            snprintf(path, sizeof(path), "%s", pregameAssets[i].path);
            present = pregameAssets[i].present;
        } else if (animation < ANIM_COUNT) {
            assetPath(animations[animation].filename, path, sizeof(path));
            present = animations[animation].present;
        } else {
            assetPath(STATIC_IMAGE, path, sizeof(path));
            present = staticImagePresent;
        }
        if (present) {
            continue;
        }
        tft.setCursor(4 + (row / 11) * 162, 44 + (row % 11) * 13);
        tft.print(path);
        Serial.println(path);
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

/* ===== PRE-GAME: PICTURES ===== */
// One of the two figures that walk over the background. The center is kept in
// fractions of a pixel, so slow and diagonal movements are smooth.
struct Sprite {
    AnimatedGIF *decoder;
    File file;
    bool fileOpen;
    int width;
    int height;
    uint16_t *pixels; // the current frame, with TRANSPARENT_PIXEL for the holes
    Rect previousFrame; // to be cleared before the next frame
    bool frameStartPending;
    bool restartPending; // the last frame has been decoded
    uint32_t nextFrameAt;
    float x;
    float y;
    bool facesLeft; // the pictures face right
    Rect shown;     // where it is on the screen
};

Sprite girl = {};
Sprite puppy = {};
File *spriteFile = nullptr; // for spriteOpen(), which is not told the sprite

// In full color the background needs 150 KB, which does not fit. It is kept
// with the 256 colors that suit it best, one byte for each pixel. The canvas of
// the game is free during the pre-game and holds all but the last rows.
const int PALETTE_SIZE = 256;
const int CANVAS_ROWS = PUPPY_AREA.width * PUPPY_AREA.height *
    static_cast<int>(sizeof(uint16_t)) / SCREEN_WIDTH;
uint8_t *backgroundRest = nullptr; // the rows below those in the canvas
uint16_t *backgroundPalette = nullptr;
int backgroundColors = 0;
bool backgroundLoaded = false;
const char *backgroundError = nullptr; // shown to the player

uint8_t *backgroundRow(int y) {
    return y < CANVAS_ROWS
        ? reinterpret_cast<uint8_t *>(gifCanvasBuffer) + y * SCREEN_WIDTH
        : backgroundRest + (y - CANVAS_ROWS) * SCREEN_WIDTH;
}

void readBackgroundRow(int x, int y, int width, uint16_t *pixels) {
    const uint8_t *row = backgroundLoaded ? backgroundRow(y) + x : nullptr;
    for (int i = 0; i < width; ++i) {
        pixels[i] = row != nullptr ? backgroundPalette[row[i]] : GRASS_COLOR;
    }
}

// Similar colors are counted together: 5 bits red, 5 bits green, 4 bits blue.
const int COLOR_GROUPS = 1 << 14;

int colorGroup(uint16_t color) {
    return (color >> 11) << 9 | (color >> 6 & 31) << 4 | (color >> 1 & 15);
}

// Red, green or blue of a group, from 0 to 255.
int groupChannel(int group, int channel) {
    if (channel == 0) return (group >> 9) * 255 / 31;
    if (channel == 1) return (group >> 4 & 31) * 255 / 31;
    return (group & 15) * 255 / 15;
}

// Counts the colors in the canvas.
int backgroundCountDraw(PNGDRAW *draw) {
    pngDecoder.getLineAsRGB565(draw, pngLineBuffer,
        PNG_RGB565_LITTLE_ENDIAN, 0x000000);
    for (int x = 0; x < SCREEN_WIDTH; ++x) {
        uint16_t &count = gifCanvasBuffer[colorGroup(pngLineBuffer[x])];
        if (count < UINT16_MAX) {
            count++;
        }
    }
    return 1;
}

// A part of the list of used color groups that shares one palette color.
struct ColorBox {
    uint16_t first;
    uint16_t size;
    uint8_t channel; // to split it by
    uint8_t splitAt; // values up to this one stay in the box
    uint8_t mean[3];
    double error;    // by using the mean of that channel
};

void measureColorBox(ColorBox &box, const uint16_t *counts,
    const uint16_t *groups) {
    double total = 0;
    double sum[3] = {};
    double squares[3] = {};
    for (int i = box.first; i < box.first + box.size; ++i) {
        const double count = counts[groups[i]];
        total += count;
        for (int channel = 0; channel < 3; ++channel) {
            const double value = groupChannel(groups[i], channel);
            sum[channel] += count * value;
            squares[channel] += count * value * value;
        }
    }
    box.error = 0;
    box.channel = 0;
    box.splitAt = 0;
    for (int channel = 0; channel < 3; ++channel) {
        const double mean = sum[channel] / total;
        box.mean[channel] = static_cast<uint8_t>(mean + 0.5);
        const double error = squares[channel] - mean * sum[channel];
        if (error > box.error && error > 1) { // less is a rounding error
            box.error = error;
            box.channel = channel;
            box.splitAt = static_cast<uint8_t>(mean);
        }
    }
}

// Splits the colors again and again where one palette color fits them worst.
bool createBackgroundPalette() {
    const uint16_t *counts = gifCanvasBuffer;
    uint16_t *groups = gifCanvasBuffer + COLOR_GROUPS;
    const int capacity = PUPPY_AREA.width * PUPPY_AREA.height - COLOR_GROUPS;
    int used = 0;
    for (int group = 0; group < COLOR_GROUPS && used < capacity; ++group) {
        if (counts[group] > 0) {
            groups[used++] = group;
        }
    }
    ColorBox *boxes = static_cast<ColorBox *>(
        malloc(PALETTE_SIZE * sizeof(ColorBox)));
    if (boxes == nullptr || used == 0) {
        free(boxes);
        return false;
    }
    boxes[0].first = 0;
    boxes[0].size = used;
    measureColorBox(boxes[0], counts, groups);
    backgroundColors = 1;
    while (backgroundColors < PALETTE_SIZE) {
        ColorBox *worst = boxes;
        for (int i = 1; i < backgroundColors; ++i) {
            if (boxes[i].error > worst->error) {
                worst = &boxes[i];
            }
        }
        // Colors up to the mean stay in this box, the others get a new one
        int middle = worst->first;
        const int end = worst->first + worst->size;
        for (int i = worst->first; i < end; ++i) {
            if (groupChannel(groups[i], worst->channel) <= worst->splitAt) {
                std::swap(groups[i], groups[middle++]);
            }
        }
        if (worst->error <= 0 || middle == worst->first || middle == end) {
            break; // every color has its own place
        }
        ColorBox &added = boxes[backgroundColors++];
        added.first = middle;
        added.size = end - middle;
        worst->size = middle - worst->first;
        measureColorBox(*worst, counts, groups);
        measureColorBox(added, counts, groups);
    }
    for (int i = 0; i < backgroundColors; ++i) {
        const uint8_t *mean = boxes[i].mean;
        backgroundPalette[i] = (mean[0] * 31 + 127) / 255 << 11 |
            (mean[1] * 63 + 127) / 255 << 5 | (mean[2] * 31 + 127) / 255;
    }
    free(boxes);
    return true;
}

uint8_t nearestBackgroundColor(uint16_t color) {
    int best = 0;
    int bestDistance = INT_MAX;
    for (int i = 0; i < backgroundColors; ++i) {
        const uint16_t other = backgroundPalette[i];
        const int red = ((color >> 11) - (other >> 11)) * 2;
        const int green = (color >> 5 & 63) - (other >> 5 & 63);
        const int blue = ((color & 31) - (other & 31)) * 2;
        const int distance = red * red + green * green + blue * blue;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best;
}

// Colors found before, because searching the palette for each pixel is slow.
struct FoundColor {
    uint16_t color;
    uint8_t index;
};
const int FOUND_COLORS = 512;

int backgroundStoreDraw(PNGDRAW *draw) {
    FoundColor *found = static_cast<FoundColor *>(draw->pUser);
    pngDecoder.getLineAsRGB565(draw, pngLineBuffer,
        PNG_RGB565_LITTLE_ENDIAN, 0x000000);
    uint8_t *row = backgroundRow(draw->y);
    for (int x = 0; x < SCREEN_WIDTH; ++x) {
        const uint16_t color = pngLineBuffer[x];
        FoundColor &entry = found[(color ^ color >> 7) % FOUND_COLORS];
        if (entry.color != color) {
            entry = {color, nearestBackgroundColor(color)};
        }
        row[x] = entry.index;
    }
    return 1;
}

bool decodeBackground(PNG_DRAW_CALLBACK *draw, void *user) {
    if (pngDecoder.open(BACKGROUND_IMAGE, pngOpen, pngClose, pngRead, pngSeek,
        draw) != PNG_SUCCESS) {
        pngClose(&pngFile);
        return false;
    }
    const bool decoded = pngDecoder.getWidth() == SCREEN_WIDTH &&
        pngDecoder.getHeight() == SCREEN_HEIGHT &&
        pngDecoder.decode(user, 0) == PNG_SUCCESS;
    pngDecoder.close();
    return decoded;
}

void freeBackground() {
    backgroundLoaded = false;
    free(backgroundRest);
    free(backgroundPalette);
    backgroundRest = nullptr;
    backgroundPalette = nullptr;
}

// Without the picture the pre-game is played on plain grass. Expects the SPI
// bus to be on the SD card.
void loadBackground() {
    const uint32_t startedAt = millis();
    backgroundError = nullptr;
    backgroundRest = static_cast<uint8_t *>(
        malloc((SCREEN_HEIGHT - CANVAS_ROWS) * SCREEN_WIDTH));
    backgroundPalette = static_cast<uint16_t *>(
        malloc(PALETTE_SIZE * sizeof(uint16_t)));
    FoundColor *found = static_cast<FoundColor *>(
        malloc(FOUND_COLORS * sizeof(FoundColor)));
    if (gifCanvasBuffer == nullptr || backgroundRest == nullptr ||
        backgroundPalette == nullptr || found == nullptr) {
        backgroundError = "No memory for background.png";
    } else {
        // The picture is read twice: to choose the colors, and to store it
        memset(gifCanvasBuffer, 0, COLOR_GROUPS * sizeof(uint16_t));
        if (!decodeBackground(backgroundCountDraw, nullptr)) {
            backgroundError = "Cannot read background.png (320x240)";
        } else if (!createBackgroundPalette()) {
            backgroundError = "No memory for background.png";
        } else {
            for (int i = 0; i < FOUND_COLORS; ++i) {
                found[i] = {0, nearestBackgroundColor(0)};
            }
            backgroundLoaded = decodeBackground(backgroundStoreDraw, found);
            if (!backgroundLoaded) {
                backgroundError = "Cannot read background.png";
            }
        }
    }
    free(found);
    Serial.printf("Pre-game: background %s after %lu ms, %lu bytes free, "
        "largest block %lu\n",
        backgroundLoaded ? "loaded" : backgroundError,
        static_cast<unsigned long>(millis() - startedAt),
        static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
        static_cast<unsigned long>(
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    if (!backgroundLoaded) {
        freeBackground();
    }
}

void *spriteOpen(const char *filename, int32_t *size) {
    *spriteFile = SD.open(filename, FILE_READ);
    if (!*spriteFile) {
        *size = 0;
        return nullptr;
    }
    *size = static_cast<int32_t>(spriteFile->size());
    return spriteFile;
}

void spriteDraw(GIFDRAW *draw) {
    Sprite &sprite = *static_cast<Sprite *>(draw->pUser);
    const int right = min(sprite.width, draw->iX + draw->iWidth);
    if (sprite.frameStartPending) {
        sprite.frameStartPending = false;
        const Rect &old = sprite.previousFrame;
        for (int y = old.y; y < old.y + old.height; ++y) {
            for (int x = old.x; x < old.x + old.width; ++x) {
                sprite.pixels[y * sprite.width + x] = TRANSPARENT_PIXEL;
            }
        }
        sprite.previousFrame = {0, 0, 0, 0};
        if (draw->ucDisposalMethod >= 2) {
            sprite.previousFrame = {draw->iX, draw->iY,
                max(0, right - draw->iX),
                max(0, min(sprite.height, draw->iY + draw->iHeight) - draw->iY)};
        }
    }
    const int row = draw->iY + draw->y;
    if (row >= sprite.height) {
        return;
    }
    uint16_t *destination = sprite.pixels + row * sprite.width;
    for (int x = draw->iX; x < right; ++x) {
        const uint8_t pixel = draw->pPixels[x - draw->iX];
        if (!draw->ucHasTransparency || pixel != draw->ucTransparent) {
            const uint16_t color = draw->pPalette[pixel];
            destination[x] = color == TRANSPARENT_PIXEL ? 0 : color;
        }
    }
}

void clearSprite(Sprite &sprite) {
    for (int i = 0; i < sprite.width * sprite.height; ++i) {
        sprite.pixels[i] = TRANSPARENT_PIXEL;
    }
    sprite.previousFrame = {0, 0, 0, 0};
}

// The next two expect the SPI bus to be on the SD card.
void closeSprite(Sprite &sprite) {
    if (sprite.fileOpen) {
        sprite.decoder->close();
        sprite.fileOpen = false;
    }
}

// Decodes the next frame. After a failure the sprite keeps the frame it has.
bool decodeSpriteFrame(Sprite &sprite) {
    if (sprite.restartPending) {
        sprite.decoder->reset();
        clearSprite(sprite);
    }
    sprite.frameStartPending = true;
    const int result = sprite.decoder->playFrame(false, nullptr, &sprite);
    const int error = sprite.decoder->getLastError();
    if (result < 0 || (error != GIF_SUCCESS && error != GIF_EMPTY_FRAME)) {
        closeSprite(sprite);
        return false;
    }
    sprite.restartPending = result == 0;
    return true;
}

// A simple figure for when the GIF cannot be used.
bool createReplacement(Sprite &sprite, uint16_t color) {
    free(sprite.pixels);
    sprite.width = REPLACEMENT_SIZE;
    sprite.height = REPLACEMENT_SIZE;
    sprite.pixels = static_cast<uint16_t *>(malloc(
        REPLACEMENT_SIZE * REPLACEMENT_SIZE * sizeof(uint16_t)));
    if (sprite.pixels == nullptr) {
        return false;
    }
    const int middle = REPLACEMENT_SIZE / 2;
    for (int y = 0; y < REPLACEMENT_SIZE; ++y) {
        for (int x = 0; x < REPLACEMENT_SIZE; ++x) {
            const int distance = (x - middle) * (x - middle) +
                (y - middle) * (y - middle);
            sprite.pixels[y * REPLACEMENT_SIZE + x] =
                distance >= middle * middle ? TRANSPARENT_PIXEL :
                distance >= (middle - 2) * (middle - 2) ? ILI9341_WHITE : color;
        }
    }
    return true;
}

// Expects the SPI bus to be on the SD card.
bool loadSprite(Sprite &sprite, AnimatedGIF *decoder, const char *path,
    uint16_t replacementColor) {
    sprite = {};
    sprite.decoder = decoder;
    if (decoder != nullptr) {
        spriteFile = &sprite.file;
        if (decoder->open(path, spriteOpen, gifClose, gifRead, gifSeek,
            spriteDraw)) {
            sprite.fileOpen = true;
            sprite.width = decoder->getCanvasWidth();
            sprite.height = decoder->getCanvasHeight();
            if (sprite.width > 0 && sprite.width <= MAX_SPRITE_SIZE &&
                sprite.height > 0 && sprite.height <= MAX_SPRITE_SIZE) {
                sprite.pixels = static_cast<uint16_t *>(malloc(
                    sprite.width * sprite.height * sizeof(uint16_t)));
            }
            if (sprite.pixels != nullptr) {
                clearSprite(sprite);
                if (decodeSpriteFrame(sprite)) {
                    return true;
                }
            }
            closeSprite(sprite);
        } else {
            gifClose(&sprite.file);
        }
    }
    Serial.printf("Could not play %s\n", path);
    return createReplacement(sprite, replacementColor);
}

Rect spriteRect(const Sprite &sprite) {
    return {static_cast<int>(lroundf(sprite.x)) - sprite.width / 2,
        static_cast<int>(lroundf(sprite.y)) - sprite.height / 2,
        sprite.width, sprite.height};
}

// Copies the part of a sprite that is in one row of the area to be drawn.
void addSpriteRow(const Sprite &sprite, const Rect &area, int y,
    uint16_t *pixels) {
    const int row = y - sprite.shown.y;
    if (row < 0 || row >= sprite.height) {
        return;
    }
    const uint16_t *source = sprite.pixels + row * sprite.width;
    const int first = max(area.x, sprite.shown.x);
    const int last =
        min(area.x + area.width, sprite.shown.x + sprite.shown.width);
    for (int x = first; x < last; ++x) {
        const int column = x - sprite.shown.x;
        const uint16_t color =
            source[sprite.facesLeft ? sprite.width - 1 - column : column];
        if (color != TRANSPARENT_PIXEL) {
            pixels[x - area.x] = color;
        }
    }
}

// Draws the background with both sprites. The area must be on the screen.
void drawPregameArea(const Rect &area) {
    tft.startWrite();
    tft.setAddrWindow(area.x, area.y, area.width, area.height);
    for (int y = area.y; y < area.y + area.height; ++y) {
        readBackgroundRow(area.x, y, area.width, pngLineBuffer);
        addSpriteRow(puppy, area, y, pngLineBuffer);
        addSpriteRow(girl, area, y, pngLineBuffer);
        tft.writePixels(pngLineBuffer, area.width);
    }
    tft.endWrite();
}

// Moves a sprite on the screen, drawing its old and new place in one go.
void showSprite(Sprite &sprite) {
    const Rect old = sprite.shown;
    sprite.shown = spriteRect(sprite);
    const int left = min(old.x, sprite.shown.x);
    const int top = min(old.y, sprite.shown.y);
    drawPregameArea({left, top,
        max(old.x, sprite.shown.x) + sprite.width - left,
        max(old.y, sprite.shown.y) + sprite.height - top});
}

/* ===== PRE-GAME: JOYSTICK ===== */
// The joystick is optional. It is read without waiting, because the library
// waits forever for a reading if the ADS1115 is disconnected.
struct JoystickAxis {
    int direction;    // of the reading, compared with the screen
    bool centerKnown; // ignored until it was seen near the center once
    int center;
    int position;     // -1, 0 or 1
};

Adafruit_ADS1115 ads;
bool joystickPresent = false;
JoystickAxis joystickAxes[2] = {{-1}, {-1}}; // x on A0, y on A1
int joystickAxis = 0; // the one being measured
uint32_t joystickReadingSince = 0;

void startJoystickReading() {
    ads.startADCReading(MUX_BY_CHANNEL[joystickAxis], false);
    joystickReadingSince = millis();
}

void initializeJoystick() {
    Wire.begin(ADS1115_SDA_PIN, ADS1115_SCL_PIN);
    joystickPresent = ads.begin(ADS1115_ADDRESS, &Wire);
    Serial.println(joystickPresent ? "Joystick: ADS1115 found"
                                   : "Joystick: no ADS1115, using touch only");
    if (joystickPresent) {
        ads.setGain(GAIN_ONE);
        ads.setDataRate(RATE_ADS1115_250SPS);
        startJoystickReading();
    }
}

void updateJoystick() {
    if (!joystickPresent) {
        return;
    }
    if (!ads.conversionComplete()) {
        if (millis() - joystickReadingSince > JOYSTICK_TIMEOUT_MS) {
            Serial.println("Joystick: disconnected");
            joystickPresent = false;
            joystickAxes[0].position = 0;
            joystickAxes[1].position = 0;
        }
        return;
    }
    JoystickAxis &axis = joystickAxes[joystickAxis];
    const int reading = ads.getLastConversionResults();
    if (!axis.centerKnown &&
        abs(reading - ADS1115_CENTER) <= ADS1115_CENTER_TOLERANCE) {
        axis.centerKnown = true;
        axis.center = reading;
    }
    const int offset = reading - axis.center;
    axis.position = 0;
    if (axis.centerKnown && abs(offset) > ADS1115_DEADZONE) {
        axis.position = offset > 0 ? axis.direction : -axis.direction;
    }
    joystickAxis = 1 - joystickAxis;
    startJoystickReading();
}

/* ===== PRE-GAME: THE CHASE ===== */
struct Point {
    float x;
    float y;
};

float distanceBetween(const Point &a, const Point &b) {
    return hypotf(a.x - b.x, a.y - b.y);
}

// The nearest place where the whole sprite is on the screen.
Point keepOnScreen(const Sprite &sprite, float x, float y) {
    const float left = sprite.width / 2;
    const float top = sprite.height / 2;
    return {constrain(x, left, left + SCREEN_WIDTH - sprite.width),
        constrain(y, top, top + SCREEN_HEIGHT - sprite.height)};
}

// Where the puppy walks to.
struct Destination {
    int corner; // 0 to 3, or -1 for none
    Point place;
};

// A random place near a corner, a few percent away from both edges.
Point placeNearCorner(int corner) {
    const int insetX = SCREEN_WIDTH *
        random(CORNER_INSET_MIN, CORNER_INSET_MAX + 1) / 100;
    const int insetY = SCREEN_HEIGHT *
        random(CORNER_INSET_MIN, CORNER_INSET_MAX + 1) / 100;
    Point place = corner % 2 == 0 ? keepOnScreen(puppy, 0, 0)
                                  : keepOnScreen(puppy, SCREEN_WIDTH, 0);
    place.y = keepOnScreen(puppy, 0, corner / 2 * SCREEN_HEIGHT).y;
    place.x += corner % 2 == 0 ? insetX : -insetX;
    place.y += corner / 2 == 0 ? insetY : -insetY;
    return place;
}

// How near the puppy would come to the player on its way to a place.
float distanceOnTheWay(const Point &place) {
    const float wayX = place.x - puppy.x;
    const float wayY = place.y - puppy.y;
    const float squared = wayX * wayX + wayY * wayY;
    float part = 0; // of the way, where the player is nearest
    if (squared > 0) {
        part = ((girl.x - puppy.x) * wayX + (girl.y - puppy.y) * wayY) / squared;
        part = constrain(part, 0.0f, 1.0f);
    }
    return distanceBetween({puppy.x + part * wayX, puppy.y + part * wayY},
        {girl.x, girl.y});
}

// If the player is near already, only a way that leads even nearer is blocked.
bool isWayBlocked(const Point &place) {
    const float now = distanceBetween({puppy.x, puppy.y}, {girl.x, girl.y});
    return distanceOnTheWay(place) < min(AVOID_DISTANCE, now * 0.9f);
}

// Chooses the corner furthest from the player that the puppy can reach without
// meeting the player. If there is none, it takes the way with the most room.
Destination chooseDestination(int excludedCorner) {
    Destination best = {-1, {0, 0}};
    bool bestBlocked = true;
    float bestDistance = 0;
    for (int corner = 0; corner < 4; ++corner) {
        if (corner == excludedCorner) {
            continue;
        }
        const Point place = placeNearCorner(corner);
        const bool blocked = isWayBlocked(place);
        const float distance = blocked ? distanceOnTheWay(place)
            : distanceBetween(place, {girl.x, girl.y});
        if (best.corner < 0 || (bestBlocked && !blocked) ||
            (blocked == bestBlocked && distance > bestDistance)) {
            best = {corner, place};
            bestBlocked = blocked;
            bestDistance = distance;
        }
    }
    return best;
}

// Returns true if the sprite has arrived.
bool moveSprite(Sprite &sprite, const Point &target, float distance) {
    const float dx = target.x - sprite.x;
    const float dy = target.y - sprite.y;
    const float remaining = hypotf(dx, dy);
    if (fabsf(dx) > 0.01f) {
        sprite.facesLeft = dx < 0;
    }
    if (remaining <= distance) {
        sprite.x = target.x;
        sprite.y = target.y;
        return true;
    }
    sprite.x += dx / remaining * distance;
    sprite.y += dy / remaining * distance;
    return false;
}

// Shows the sprite if it moved. The legs only move while it walks.
void updateSprite(Sprite &sprite, bool walking) {
    bool changed = false;
    if (walking && sprite.fileOpen &&
        static_cast<int32_t>(millis() - sprite.nextFrameAt) >= 0) {
        selectSdBus();
        changed = decodeSpriteFrame(sprite);
        selectTouchBus();
        sprite.nextFrameAt = millis() + SPRITE_FRAME_INTERVAL_MS;
    }
    const Rect place = spriteRect(sprite);
    if (changed || place.x != sprite.shown.x || place.y != sprite.shown.y) {
        showSprite(sprite);
    }
}

// Runs until the player has caught the puppy.
void playChase() {
    const Point girlStart = keepOnScreen(girl, 0, SCREEN_HEIGHT / 2);
    const Point puppyStart =
        keepOnScreen(puppy, SCREEN_WIDTH, SCREEN_HEIGHT / 2);
    girl.x = girlStart.x;
    girl.y = girlStart.y;
    puppy.x = puppyStart.x;
    puppy.y = puppyStart.y;
    puppy.facesLeft = true;
    girl.shown = spriteRect(girl);
    puppy.shown = spriteRect(puppy);
    drawPregameArea({0, 0, SCREEN_WIDTH, SCREEN_HEIGHT});
    if (backgroundError != nullptr) {
        tft.setTextSize(1);
        tft.setTextColor(ILI9341_BLACK);
        tft.setCursor(52, 4);
        tft.print(backgroundError);
    }

    Point girlTarget = girlStart;
    Destination destination = chooseDestination(-1);
    uint32_t lastTurn = millis();
    bool touchReleased = false; // the finger may still be on a button
    uint32_t lastStep = millis();
    while (distanceBetween({girl.x, girl.y}, {puppy.x, puppy.y}) >
        CATCH_DISTANCE) {
        const uint32_t now = millis();
        const float seconds = min<uint32_t>(now - lastStep, 100) / 1000.0f;
        lastStep = now;

        int x = 0;
        int y = 0;
        if (!readStartupTouch(&x, &y)) {
            touchReleased = true;
        } else if (touchReleased) {
            girlTarget = keepOnScreen(girl, x, y);
        }
        updateJoystick();
        const int stickX = joystickAxes[0].position;
        const int stickY = joystickAxes[1].position;
        const float step = GIRL_SPEED * seconds;
        if (stickX != 0 || stickY != 0) {
            // Replaces a touch: the player stops when the stick is released
            const float part = stickX != 0 && stickY != 0 ? 0.7071f : 1;
            girlTarget = keepOnScreen(girl, girl.x + stickX * step * part,
                girl.y + stickY * step * part);
        }
        const bool girlWalks =
            distanceBetween({girl.x, girl.y}, girlTarget) > 0;
        moveSprite(girl, girlTarget, step);

        // The puppy never rests: from a corner it goes on to another one. It
        // turns around if the player steps in its way.
        if (moveSprite(puppy, destination.place, PUPPY_SPEED * seconds)) {
            destination = chooseDestination(destination.corner);
            lastTurn = now;
        } else if (now - lastTurn >= TURN_INTERVAL_MS &&
            isWayBlocked(destination.place)) {
            destination = chooseDestination(-1);
            lastTurn = now;
        }
        updateSprite(puppy, true);
        updateSprite(girl, girlWalks);
        delay(10);
    }
}

void runPregame() {
    // The girl uses the decoder of the game. It is free until the game starts.
    AnimatedGIF *puppyDecoder = new (std::nothrow) AnimatedGIF();
    if (puppyDecoder != nullptr) {
        puppyDecoder->begin(LITTLE_ENDIAN_PIXELS);
    }
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor((SCREEN_WIDTH - 10 * 12) / 2, 112);
    tft.print("Loading...");
    selectSdBus();
    const bool loaded =
        loadSprite(girl, &gifDecoder, GIRL_ANIMATION, ILI9341_RED) &
        loadSprite(puppy, puppyDecoder, PUPPY_ANIMATION, ILI9341_ORANGE);
    if (loaded) {
        loadBackground();
    }
    selectTouchBus();

    if (loaded) {
        playChase();
        Serial.println("Puppy captured");
        delay(CAUGHT_PAUSE_MS);
    }

    selectSdBus();
    closeSprite(girl);
    closeSprite(puppy);
    selectTouchBus();
    free(girl.pixels);
    free(puppy.pixels);
    girl.pixels = nullptr;
    puppy.pixels = nullptr;
    delete puppyDecoder;
    freeBackground();
}

/* ===== SAVED GAME ===== */
struct SavedGame {
    uint8_t version;
    char name[MAX_NAME_LENGTH + 1];
    uint8_t stats[STAT_COUNT];
};

SavedGame lastSave = {}; // what is in the memory now

bool loadGame() {
    Preferences preferences;
    if (!preferences.begin(SAVE_NAMESPACE, true)) {
        return false; // none saved yet
    }
    SavedGame save = {};
    const bool found =
        preferences.getBytesLength(SAVE_KEY) == sizeof(save) &&
        preferences.getBytes(SAVE_KEY, &save, sizeof(save)) == sizeof(save);
    preferences.end();
    if (!found || save.version != SAVE_VERSION || save.name[0] == '\0') {
        return false;
    }
    save.name[MAX_NAME_LENGTH] = '\0';
    lastSave = save;
    return true;
}

void saveGame() {
    SavedGame save = {};
    save.version = SAVE_VERSION;
    strlcpy(save.name, animalName, sizeof(save.name));
    for (int i = 0; i < STAT_COUNT; ++i) {
        save.stats[i] = stats[i].value;
    }
    lastSaveTime = millis();
    if (memcmp(&save, &lastSave, sizeof(save)) == 0) {
        return;
    }
    Preferences preferences;
    bool saved = false;
    if (preferences.begin(SAVE_NAMESPACE, false)) {
        saved = preferences.putBytes(SAVE_KEY, &save, sizeof(save)) ==
            sizeof(save);
        preferences.end();
    }
    if (saved) {
        lastSave = save;
    }
    Serial.println(saved ? "Game saved" : "ERROR: the game could not be saved");
}

void startNewGame() {
    stats[STAT_HEALTH].value = NEW_GAME_HEALTH;
    stats[STAT_HAPPINESS].value = NEW_GAME_HAPPINESS;
    stats[STAT_HUNGER].value = NEW_GAME_HUNGER;
}

void restoreGame() {
    strlcpy(animalName, lastSave.name, sizeof(animalName));
    for (int i = 0; i < STAT_COUNT; ++i) {
        stats[i].value = min<int>(lastSave.stats[i], 100);
    }
}

/* ===== START SCREENS ===== */
void drawTextCentered(const char *text, int y, int size, uint16_t color) {
    tft.setTextSize(size);
    tft.setTextColor(color);
    tft.setCursor(
        (SCREEN_WIDTH - static_cast<int>(strlen(text)) * 6 * size) / 2, y);
    tft.print(text);
}

void drawWideButton(const Rect &button, const char *label, uint16_t color) {
    tft.fillRoundRect(button.x, button.y, button.width, button.height, 8,
        color);
    tft.drawRoundRect(button.x, button.y, button.width, button.height, 8,
        ILI9341_WHITE);
    drawTextCentered(label, button.y + (button.height - 16) / 2, 2,
        ILI9341_WHITE);
}

// Asks whether to go on with the saved game. Returns false for a new one.
bool askContinue() {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    char text[48];
    snprintf(text, sizeof(text), "%s is waiting!", lastSave.name);
    drawTextCentered(text, 24, 2, ILI9341_YELLOW);
    snprintf(text, sizeof(text), "Health %d   Happiness %d   Food %d",
        lastSave.stats[STAT_HEALTH], lastSave.stats[STAT_HAPPINESS],
        displayedValue(STAT_HUNGER,
            min<int>(lastSave.stats[STAT_HUNGER], 100)));
    drawTextCentered(text, 50, 1, ILI9341_WHITE);
    drawWideButton(CONTINUE_BUTTON, "CONTINUE", ILI9341_DARKGREEN);
    drawWideButton(NEW_GAME_BUTTON, "NEW GAME", ILI9341_NAVY);

    touchArmed = false; // a finger that is still down must not press a button
    while (true) {
        int x = 0;
        int y = 0;
        if (readTap(&x, &y)) {
            if (CONTINUE_BUTTON.contains(x, y)) {
                return true;
            }
            if (NEW_GAME_BUTTON.contains(x, y)) {
                return false;
            }
        }
        delay(10);
    }
}

// Shows the message, if there is one, in place of the name.
void drawNameBox(const char *message) {
    tft.fillRect(8, 36, 304, 26, ILI9341_BLACK);
    tft.drawRect(8, 36, 304, 26, ILI9341_WHITE);
    drawTextCentered(message != nullptr ? message : cydKeyboardBuffer, 41, 2,
        message != nullptr ? ILI9341_RED : ILI9341_WHITE);
}

void askName() {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    drawTextCentered("You found the puppy!", 2, 2, ILI9341_YELLOW);
    drawTextCentered("What is its name?", 22, 1, ILI9341_WHITE);
    CydKbState keyboard;
    cydKeyboardBegin(tft, ts, keyboard, 0, 66, 320, 174);
    drawNameBox(nullptr);
    keyboard.wasTouched = true; // the finger may still be down
    uint32_t lastTouch = millis();

    while (true) {
        delay(10);
        if (ts.touched()) {
            lastTouch = millis();
        }
        const size_t oldLength = strlen(cydKeyboardBuffer);
        const bool okPressed = cydKeyboardUpdate(tft, ts, keyboard) == 1;
        // Contact bounce: only a longer gap is a new key press
        if (!keyboard.wasTouched && millis() - lastTouch < KEY_RELEASE_MS) {
            keyboard.wasTouched = true;
        }
        if (okPressed) {
            const char *name = cydKeyboardBuffer;
            while (*name == ' ') {
                name++;
            }
            if (*name != '\0') {
                strlcpy(animalName, name, sizeof(animalName));
                break;
            }
            cydKeyboardBuffer[0] = '\0';
            drawNameBox("Type a name first");
            keyboard.wasTouched = true;
        } else if (strlen(cydKeyboardBuffer) != oldLength) {
            cydKeyboardBuffer[MAX_NAME_LENGTH] = '\0';
            drawNameBox(nullptr);
        }
    }
    touchArmed = false; // OK must not press a button of the game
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

    if (loadGame() && askContinue()) {
        restoreGame();
    } else {
        initializeJoystick();
        runPregame();
        askName();
        startNewGame();
        saveGame();
    }

    drawGameScreen();
    selectSdBus();
    showStaticImage();
    selectTouchBus();
    lastStatsUpdate = millis();
    lastSaveTime = millis();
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
    if (millis() - lastSaveTime >= SAVE_INTERVAL_MS) {
        saveGame();
    }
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
