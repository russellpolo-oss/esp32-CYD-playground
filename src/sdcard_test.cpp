// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_stats.cpp"

#include <SD.h>
#include <TJpg_Decoder.h>
#include <PNGdec.h>
#undef INTELSHORT
#undef INTELLONG
#include <AnimatedGIF.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>


// CYD Application Package Information
#define CYD_APP_NAME       "sdcard_test"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/unknown.jpg"
#define CYD_APP_ID         "sdcard_test"

namespace {

const int SD_CARD_CS = 5;
const int SD_CARD_SCK = 18;
const int SD_CARD_MISO = 19;
const int SD_CARD_MOSI = 23;
const int LIST_TOP = 36;
const int LIST_LINE_HEIGHT = 11;
const int LIST_MAX_ROWS = 16;
const size_t SD_PATH_CAPACITY = 192;
const uint8_t MAX_DIRECTORY_DEPTH = 8;
const uint32_t GIF_FRAME_INTERVAL_MS = 100;
const uint32_t STATS_DUMP_INTERVAL_MS = 10000;

struct VisibleEntry {
    char path[SD_PATH_CAPACITY];
    char name[48];
    bool isFile;
    bool isImage;
    int xStart;
    int xEnd;
};

struct BmpInfo {
    uint32_t pixelOffset;
    uint32_t rowStride;
    uint32_t width;
    uint32_t height;
    uint8_t bytesPerPixel;
    bool topDown;
};

PNG pngDecoder;
File pngFile;
AnimatedGIF gifDecoder;
File gifFile;
int displayedRows = 0;
uint32_t entryCount = 0;
uint32_t fileCount = 0;
uint32_t directoryCount = 0;
bool listTruncated = false;
bool showingImage = false;
bool gifFileOpen = false;
bool gifPlaybackActive = false;
bool gifNeedsReset = false;
bool gifFrameStartPending = false;
bool gifPreviousFrameValid = false;
bool touchWasDown = false;
bool touchArmed = false;
uint32_t lastTouchTime = 0;
uint32_t lastStatsDump = 0;
uint32_t nextGifFrameAt = 0;
int32_t gifFrameCount = 0;
int32_t gifFramesDisplayed = 0;
int imageOffsetX = 0;
int imageOffsetY = 0;
int gifPreviousFrameX = 0;
int gifPreviousFrameY = 0;
int gifPreviousFrameWidth = 0;
int gifPreviousFrameHeight = 0;
int gifBufferX = 0;
int gifBufferY = 0;
int gifBufferWidth = 0;
int gifBufferHeight = 0;
char gifPath[SD_PATH_CAPACITY];
uint16_t *gifCanvasBuffer = nullptr;
VisibleEntry visibleEntries[LIST_MAX_ROWS];
uint16_t pngLineBuffer[SCREEN_WIDTH];
uint8_t bmpRowBuffer[SCREEN_WIDTH * 4];
uint16_t bmpLineBuffer[SCREEN_WIDTH];

bool selectSdBus() {
    SPI.end();
    return SPI.begin(SD_CARD_SCK, SD_CARD_MISO, SD_CARD_MOSI, SD_CARD_CS);
}

bool selectTouchBus() {
    SPI.end();
    return SPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
}

bool hasExtension(const char *filename, const char *extension) {
    size_t filenameLength = strlen(filename);
    size_t extensionLength = strlen(extension);
    if (filenameLength <= extensionLength) {
        return false;
    }

    const char *suffix = filename + filenameLength - extensionLength;
    for (size_t index = 0; index < extensionLength; ++index) {
        if (tolower(static_cast<unsigned char>(suffix[index])) !=
            tolower(static_cast<unsigned char>(extension[index]))) {
            return false;
        }
    }
    return true;
}

uint16_t readLe16(const uint8_t *data) {
    return static_cast<uint16_t>(data[0]) |
        (static_cast<uint16_t>(data[1]) << 8);
}

uint32_t readLe32(const uint8_t *data) {
    return static_cast<uint32_t>(data[0]) |
        (static_cast<uint32_t>(data[1]) << 8) |
        (static_cast<uint32_t>(data[2]) << 16) |
        (static_cast<uint32_t>(data[3]) << 24);
}

bool readBmpInfo(File &file, BmpInfo &info) {
    uint8_t header[54];
    if (!file || file.size() < sizeof(header) || !file.seek(0) ||
        file.read(header, sizeof(header)) != sizeof(header)) {
        return false;
    }

    const uint32_t dibHeaderSize = readLe32(header + 14);
    const uint32_t pixelOffset = readLe32(header + 10);
    const int32_t width = static_cast<int32_t>(readLe32(header + 18));
    const int32_t signedHeight = static_cast<int32_t>(readLe32(header + 22));
    const uint16_t planes = readLe16(header + 26);
    const uint16_t bitsPerPixel = readLe16(header + 28);
    const uint32_t compression = readLe32(header + 30);
    if (header[0] != 'B' || header[1] != 'M' ||
        dibHeaderSize < 40 ||
        static_cast<uint64_t>(pixelOffset) < 14ULL + dibHeaderSize ||
        width <= 0 || signedHeight == 0 || signedHeight == INT32_MIN ||
        planes != 1 || (bitsPerPixel != 24 && bitsPerPixel != 32) ||
        compression != 0) {
        return false;
    }

    info.width = static_cast<uint32_t>(width);
    info.height = static_cast<uint32_t>(
        signedHeight < 0 ? -signedHeight : signedHeight
    );
    info.bytesPerPixel = static_cast<uint8_t>(bitsPerPixel / 8);
    info.topDown = signedHeight < 0;
    info.pixelOffset = pixelOffset;

    const uint64_t unpaddedRowBytes =
        static_cast<uint64_t>(info.width) * info.bytesPerPixel;
    const uint64_t rowStride = (unpaddedRowBytes + 3) & ~3ULL;
    const uint64_t pixelDataEnd =
        static_cast<uint64_t>(pixelOffset) + rowStride * info.height;
    if (rowStride > UINT32_MAX || pixelDataEnd > file.size()) {
        return false;
    }
    info.rowStride = static_cast<uint32_t>(rowStride);
    return true;
}

bool isViewableImageFile(const char *filename, File &file) {
    if (hasExtension(filename, ".jpg") || hasExtension(filename, ".jpeg") ||
        hasExtension(filename, ".png") || hasExtension(filename, ".gif")) {
        return true;
    }
    BmpInfo info;
    return hasExtension(filename, ".bmp") && readBmpInfo(file, info);
}

bool makeEntryPath(const char *parentPath, const char *name,
    char *path, size_t capacity) {
    int written;
    if (name[0] == '/') {
        written = snprintf(path, capacity, "%s", name);
    } else {
        size_t parentLength = strlen(parentPath);
        bool parentAlreadyIncluded = parentLength > 1 &&
            strncmp(name, parentPath, parentLength) == 0 &&
            name[parentLength] == '/';
        if (parentAlreadyIncluded) {
            written = snprintf(path, capacity, "/%s", name);
        } else if (parentLength == 1) {
            written = snprintf(path, capacity, "/%s", name);
        } else {
            written = snprintf(path, capacity, "%s/%s", parentPath, name);
        }
    }
    return written >= 0 && static_cast<size_t>(written) < capacity;
}

void drawListingScreen();
void handleTouch();
void showListingSummary();
void processGifPlayback();
void closeGifPlayback();
void releaseGifCanvas();

bool jpgOutput(int16_t x, int16_t y, uint16_t width, uint16_t height,
    uint16_t *pixels) {
    tft.drawRGBBitmap(x + imageOffsetX, y + imageOffsetY, pixels, width,
        height);
    return true;
}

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
    if (draw->iWidth > SCREEN_WIDTH) {
        return 0;
    }
    pngDecoder.getLineAsRGB565(draw, pngLineBuffer,
        PNG_RGB565_LITTLE_ENDIAN, 0x000000);
    tft.drawRGBBitmap(imageOffsetX, imageOffsetY + draw->y,
        pngLineBuffer, draw->iWidth, 1);
    return 1;
}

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
    if (gifCanvasBuffer == nullptr) {
        return;
    }

    if (gifFrameStartPending) {
        if (gifPreviousFrameValid) {
            for (int y = gifPreviousFrameY;
                y < gifPreviousFrameY + gifPreviousFrameHeight; ++y) {
                int bufferY = y - gifBufferY;
                int bufferX = gifPreviousFrameX - gifBufferX;
                memset(gifCanvasBuffer + bufferY * gifBufferWidth +
                    bufferX, 0,
                    gifPreviousFrameWidth * sizeof(uint16_t));
            }
        }

        int frameX = imageOffsetX + draw->iX;
        int frameY = imageOffsetY + draw->iY;
        gifPreviousFrameX = max(0, frameX);
        gifPreviousFrameY = max(0, frameY);
        gifPreviousFrameWidth = min(SCREEN_WIDTH, frameX + draw->iWidth) -
            gifPreviousFrameX;
        gifPreviousFrameHeight = min(SCREEN_HEIGHT, frameY + draw->iHeight) -
            gifPreviousFrameY;
        gifPreviousFrameValid = gifPreviousFrameWidth > 0 &&
            gifPreviousFrameHeight > 0;
        gifFrameStartPending = false;
    }

    int lineX = imageOffsetX + draw->iX;
    int screenY = imageOffsetY + draw->iY + draw->y;
    int sourceX = max(0, -lineX);
    int screenX = max(0, lineX);
    int width = min(draw->iWidth - sourceX, SCREEN_WIDTH - screenX);
    if (screenY < 0 || screenY >= SCREEN_HEIGHT || width <= 0) {
        return;
    }

    uint8_t *pixels = draw->pPixels;
    uint16_t *destination = gifCanvasBuffer +
        (screenY - gifBufferY) * gifBufferWidth +
        (screenX - gifBufferX);
    for (int x = sourceX; x < sourceX + width; ++x) {
        if (!draw->ucHasTransparency || pixels[x] != draw->ucTransparent) {
            destination[x - sourceX] = draw->pPalette[pixels[x]];
        }
    }
}

void releaseGifCanvas() {
    free(gifCanvasBuffer);
    gifCanvasBuffer = nullptr;
    gifBufferWidth = 0;
    gifBufferHeight = 0;
}

void showImageError(const char *message) {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    tft.setCursor(8, 24);
    tft.println("Image error");
    tft.setTextSize(1);
    tft.setCursor(8, 56);
    tft.println(message);
    Serial.println(message);
    showingImage = true;
}

void displayJpeg(const char *path) {
    uint16_t width = 0;
    uint16_t height = 0;
    JRESULT sizeResult = TJpgDec.getSdJpgSize(&width, &height, path);
    if (sizeResult != JDR_OK || width == 0 || height == 0) {
        showImageError("Could not read JPEG dimensions");
        return;
    }

    uint8_t scale = 1;
    while (scale < 8 &&
        ((width + scale - 1) / scale > SCREEN_WIDTH ||
            (height + scale - 1) / scale > SCREEN_HEIGHT)) {
        scale *= 2;
    }

    int scaledWidth = (width + scale - 1) / scale;
    int scaledHeight = (height + scale - 1) / scale;
    imageOffsetX = (SCREEN_WIDTH - scaledWidth) / 2;
    imageOffsetY = (SCREEN_HEIGHT - scaledHeight) / 2;
    TJpgDec.setJpgScale(scale);
    tft.fillScreen(ILI9341_BLACK);
    JRESULT result = TJpgDec.drawSdJpg(0, 0, path);
    if (result != JDR_OK) {
        showImageError("JPEG decode failed");
        return;
    }

    showingImage = true;
    Serial.print("Displaying JPEG: ");
    Serial.println(path);
}

void displayPng(const char *path) {
    tft.fillScreen(ILI9341_BLACK);
    int result = pngDecoder.open(path, pngOpen, pngClose, pngRead, pngSeek,
        pngDraw);
    if (result != PNG_SUCCESS) {
        showImageError("Could not open PNG image");
        return;
    }

    int width = pngDecoder.getWidth();
    int height = pngDecoder.getHeight();
    if (width <= 0 || height <= 0 || width > SCREEN_WIDTH) {
        pngDecoder.close();
        showImageError("PNG dimensions are not supported");
        return;
    }

    imageOffsetX = (SCREEN_WIDTH - width) / 2;
    imageOffsetY = (SCREEN_HEIGHT - height) / 2;
    result = pngDecoder.decode(nullptr, 0);
    pngDecoder.close();
    if (result != PNG_SUCCESS) {
        showImageError("PNG decode failed");
        return;
    }

    showingImage = true;
    Serial.print("Displaying PNG: ");
    Serial.println(path);
}

bool openGif(const char *path) {
    if (!gifDecoder.open(path, gifOpen, gifClose, gifRead, gifSeek, gifDraw)) {
        gifFileOpen = false;
        return false;
    }
    gifFileOpen = true;
    return true;
}

void displayGif(const char *path) {
    int written = snprintf(gifPath, sizeof(gifPath), "%s", path);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(gifPath)) {
        showImageError("GIF path is too long");
        return;
    }

    tft.fillScreen(ILI9341_BLACK);
    gifPreviousFrameValid = false;
    gifFrameStartPending = false;
    releaseGifCanvas();
    if (!openGif(gifPath)) {
        showImageError("Could not open GIF image");
        return;
    }

    GIFINFO info;
    if (!gifDecoder.getInfo(&info) || info.iFrameCount <= 0) {
        gifDecoder.close();
        gifFileOpen = false;
        showImageError("Could not read GIF frames");
        return;
    }
    gifDecoder.reset();

    int width = gifDecoder.getCanvasWidth();
    int height = gifDecoder.getCanvasHeight();
    if (width <= 0 || height <= 0) {
        gifDecoder.close();
        gifFileOpen = false;
        showImageError("GIF dimensions are not supported");
        return;
    }

    imageOffsetX = (SCREEN_WIDTH - width) / 2;
    imageOffsetY = (SCREEN_HEIGHT - height) / 2;
    gifBufferX = max(0, imageOffsetX);
    gifBufferY = max(0, imageOffsetY);
    gifBufferWidth = min(SCREEN_WIDTH, imageOffsetX + width) - gifBufferX;
    gifBufferHeight = min(SCREEN_HEIGHT, imageOffsetY + height) - gifBufferY;
    if (gifBufferWidth <= 0 || gifBufferHeight <= 0) {
        gifDecoder.close();
        gifFileOpen = false;
        showImageError("GIF canvas is outside the display");
        return;
    }

    size_t canvasBytes = static_cast<size_t>(gifBufferWidth) *
        gifBufferHeight * sizeof(uint16_t);
    gifCanvasBuffer = static_cast<uint16_t *>(malloc(canvasBytes));
    if (gifCanvasBuffer == nullptr) {
        gifDecoder.close();
        gifFileOpen = false;
        showImageError("Not enough memory for GIF buffer");
        return;
    }
    memset(gifCanvasBuffer, 0, canvasBytes);

    int frameDelay = 0;
    gifFrameStartPending = true;
    int frameResult = gifDecoder.playFrame(false, &frameDelay);
    if (frameResult < 0 || gifDecoder.getLastError() != GIF_SUCCESS) {
        gifDecoder.close();
        gifFileOpen = false;
        releaseGifCanvas();
        showImageError("GIF decode failed");
        return;
    }
    tft.drawRGBBitmap(gifBufferX, gifBufferY, gifCanvasBuffer,
        gifBufferWidth, gifBufferHeight);

    showingImage = true;
    gifFrameCount = info.iFrameCount;
    gifFramesDisplayed = 1;
    gifNeedsReset = gifFramesDisplayed >= gifFrameCount;
    gifPlaybackActive = gifFrameCount > 1;
    nextGifFrameAt = millis() + GIF_FRAME_INTERVAL_MS;
    if (!gifPlaybackActive) {
        gifDecoder.close();
        gifFileOpen = false;
        releaseGifCanvas();
    }
    Serial.print("Displaying GIF: ");
    Serial.println(path);
}

void displayBmp(const char *path) {
    File bmp = SD.open(path, FILE_READ);
    if (!bmp) {
        showImageError("Could not open BMP image");
        return;
    }

    BmpInfo info;
    if (!readBmpInfo(bmp, info)) {
        bmp.close();
        showImageError("BMP must be uncompressed 24-bit or 32-bit");
        return;
    }

    imageOffsetX = (SCREEN_WIDTH - static_cast<int>(info.width)) / 2;
    imageOffsetY = (SCREEN_HEIGHT - static_cast<int>(info.height)) / 2;
    const int sourceX = max(0, -imageOffsetX);
    const int sourceY = max(0, -imageOffsetY);
    const int destinationX = max(0, imageOffsetX);
    const int destinationY = max(0, imageOffsetY);
    const int visibleWidth = min(
        static_cast<int>(info.width) - sourceX,
        SCREEN_WIDTH - destinationX
    );
    const int visibleHeight = min(
        static_cast<int>(info.height) - sourceY,
        SCREEN_HEIGHT - destinationY
    );
    if (visibleWidth <= 0 || visibleHeight <= 0) {
        bmp.close();
        showImageError("BMP dimensions are not supported");
        return;
    }

    tft.fillScreen(ILI9341_BLACK);
    const size_t visibleRowBytes =
        static_cast<size_t>(visibleWidth) * info.bytesPerPixel;
    for (int row = 0; row < visibleHeight; ++row) {
        const uint32_t sourceRow = static_cast<uint32_t>(sourceY + row);
        const uint32_t storedRow = info.topDown
            ? sourceRow
            : info.height - 1 - sourceRow;
        const uint64_t rowOffset =
            static_cast<uint64_t>(info.pixelOffset) +
            static_cast<uint64_t>(storedRow) * info.rowStride +
            static_cast<uint64_t>(sourceX) * info.bytesPerPixel;
        if (rowOffset > UINT32_MAX ||
            !bmp.seek(static_cast<uint32_t>(rowOffset)) ||
            bmp.read(bmpRowBuffer, visibleRowBytes) != visibleRowBytes) {
            bmp.close();
            showImageError("BMP pixel data could not be read");
            return;
        }

        for (int column = 0; column < visibleWidth; ++column) {
            const uint8_t *pixel =
                bmpRowBuffer + column * info.bytesPerPixel;
            bmpLineBuffer[column] = tft.color565(pixel[2], pixel[1], pixel[0]);
        }
        tft.drawRGBBitmap(
            destinationX, destinationY + row, bmpLineBuffer, visibleWidth, 1
        );
    }
    bmp.close();

    showingImage = true;
    Serial.print("Displaying BMP: ");
    Serial.println(path);
}

void processGifPlayback() {
    if (!gifPlaybackActive ||
        static_cast<int32_t>(millis() - nextGifFrameAt) < 0) {
        return;
    }
    if (!selectSdBus()) {
        Serial.println("ERROR: Could not configure SD card SPI bus for GIF");
        gifPlaybackActive = false;
        if (!selectTouchBus()) {
            Serial.println("ERROR: Could not restore touchscreen SPI bus");
        }
        return;
    }

    if (gifNeedsReset) {
        gifDecoder.reset();
        gifFramesDisplayed = 0;
        size_t canvasBytes = static_cast<size_t>(gifBufferWidth) *
            gifBufferHeight * sizeof(uint16_t);
        memset(gifCanvasBuffer, 0, canvasBytes);
        gifPreviousFrameValid = false;
        gifNeedsReset = false;
    }

    int frameDelay = 0;
    gifFrameStartPending = true;
    int frameResult = gifDecoder.playFrame(false, &frameDelay);
    if (frameResult < 0 || gifDecoder.getLastError() != GIF_SUCCESS) {
        gifDecoder.close();
        gifFileOpen = false;
        gifPlaybackActive = false;
        releaseGifCanvas();
        showImageError("GIF playback failed");
    } else {
        tft.drawRGBBitmap(gifBufferX, gifBufferY, gifCanvasBuffer,
            gifBufferWidth, gifBufferHeight);
        ++gifFramesDisplayed;
        gifNeedsReset = gifFramesDisplayed >= gifFrameCount;
    }
    nextGifFrameAt = millis() + GIF_FRAME_INTERVAL_MS;
    if (!selectTouchBus()) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
}

void closeGifPlayback() {
    gifPlaybackActive = false;
    gifNeedsReset = false;
    gifFrameStartPending = false;
    gifPreviousFrameValid = false;
    gifFrameCount = 0;
    gifFramesDisplayed = 0;
    if (gifFileOpen) {
        if (selectSdBus()) {
            gifDecoder.close();
            gifFileOpen = false;
        } else {
            Serial.println("ERROR: Could not configure SD card SPI bus to close GIF");
        }
    }
    releaseGifCanvas();
    if (!selectTouchBus()) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
}

void displayImage(const char *path) {
    if (!selectSdBus()) {
        Serial.println("ERROR: Could not configure SD card SPI bus");
        showImageError("SD card SPI bus failed");
        selectTouchBus();
        return;
    }

    if (hasExtension(path, ".jpg") || hasExtension(path, ".jpeg")) {
        displayJpeg(path);
    } else if (hasExtension(path, ".png")) {
        displayPng(path);
    } else if (hasExtension(path, ".gif")) {
        displayGif(path);
    } else if (hasExtension(path, ".bmp")) {
        displayBmp(path);
    } else {
        showImageError("Unsupported image format");
    }
    if (!selectTouchBus()) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
}

void drawMessage(const char *message, uint16_t color) {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(8, 8);
    tft.println("SD card files");
    tft.drawFastHLine(8, 32, SCREEN_WIDTH - 16, ILI9341_DARKGREY);
    tft.setTextSize(1);
    tft.setTextColor(color);
    tft.setCursor(8, 46);
    tft.println(message);
}

void printEntryToDisplay(const char *name, const char *path,
    bool isDirectory, uint8_t depth) {
    if (displayedRows >= LIST_MAX_ROWS) {
        listTruncated = true;
        return;
    }

    int y = LIST_TOP + displayedRows * LIST_LINE_HEIGHT;
    tft.setTextSize(1);
    bool isImage = !isDirectory;
    tft.setTextColor(isDirectory ? ILI9341_CYAN :
        (isImage ? ILI9341_YELLOW : ILI9341_WHITE));
    int textX = 8 + min(static_cast<int>(depth) * 8, 48);
    tft.setCursor(textX, y);

    char line[48];
    snprintf(line, sizeof(line), "%s%s%s", isDirectory ? "[D] " : "",
        name, isDirectory ? "/" : "");
    line[sizeof(line) - 1] = '\0';
    tft.print(line);

    VisibleEntry &visible = visibleEntries[displayedRows];
    visible.path[0] = '\0';
    snprintf(visible.name, sizeof(visible.name), "%s", name);
    visible.isFile = !isDirectory;
    visible.isImage = isImage;
    visible.xStart = textX;
    visible.xEnd = min(SCREEN_WIDTH,
        textX + static_cast<int>(strlen(line)) * 6);
    if (path[0] != '\0') {
        int written = snprintf(visible.path, sizeof(visible.path), "%s",
            path);
        if (written < 0 ||
            static_cast<size_t>(written) >= sizeof(visible.path)) {
            visible.path[0] = '\0';
            if (isImage) {
                Serial.print("Image path is too long to open: ");
                Serial.println(path);
            }
        }
    }
    ++displayedRows;
}

void listDirectory(File &directory, const char *parentPath, uint8_t depth) {
    File entry = directory.openNextFile();
    while (entry) {
        const char *name = entry.name();
        bool isDirectory = entry.isDirectory();
        char path[SD_PATH_CAPACITY];
        bool pathValid = makeEntryPath(parentPath, name, path,
            sizeof(path));
        ++entryCount;

        if (isDirectory) {
            ++directoryCount;
            for (uint8_t indent = 0; indent < depth; ++indent) {
                Serial.print("  ");
            }
            Serial.print("[DIR]  ");
            Serial.println(name);
            if (!pathValid) {
                Serial.print("Path too long; cannot open directory: ");
                Serial.println(name);
            }
            printEntryToDisplay(name, pathValid ? path : "", true, depth);
            if (depth < MAX_DIRECTORY_DEPTH && pathValid) {
                listDirectory(entry, path, depth + 1);
            } else if (depth >= MAX_DIRECTORY_DEPTH) {
                Serial.println(
                    "  Maximum directory depth reached; skipping contents"
                );
            }
        } else if (pathValid && isViewableImageFile(name, entry)) {
            ++fileCount;
            for (uint8_t indent = 0; indent < depth; ++indent) {
                Serial.print("  ");
            }
            Serial.print("[FILE] ");
            Serial.print(name);
            Serial.print(" (");
            Serial.print(static_cast<unsigned long>(entry.size()));
            Serial.println(" bytes)");
            printEntryToDisplay(name, path, false, depth);
        }
        entry.close();
        entry = directory.openNextFile();
    }
}

void drawListingScreen() {
    showingImage = false;
    displayedRows = 0;
    entryCount = 0;
    fileCount = 0;
    directoryCount = 0;
    listTruncated = false;
    memset(visibleEntries, 0, sizeof(visibleEntries));

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(8, 8);
    tft.println("SD card files");
    tft.drawFastHLine(8, 32, SCREEN_WIDTH - 16, ILI9341_DARKGREY);

    if (!selectSdBus()) {
        Serial.println("ERROR: Could not configure SD card SPI bus");
        drawMessage("SD card SPI bus failed", ILI9341_RED);
        selectTouchBus();
        return;
    }

    File root = SD.open("/");
    if (!root || !root.isDirectory()) {
        Serial.println("ERROR: Could not reopen SD card root directory");
        drawMessage("Cannot open root folder", ILI9341_RED);
        selectTouchBus();
        return;
    }
    listDirectory(root, "/", 0);
    root.close();
    showListingSummary();
    showingImage = false;

    Serial.println();
    Serial.print("Total entries: ");
    Serial.println(static_cast<unsigned long>(entryCount));
    Serial.print("Files: ");
    Serial.println(static_cast<unsigned long>(fileCount));
    Serial.print("Folders: ");
    Serial.println(static_cast<unsigned long>(directoryCount));
    if (listTruncated) {
        Serial.println("Display limited to the first entries; full listing is above.");
    }
    if (!selectTouchBus()) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
}

void showListingSummary() {
    tft.fillRect(0, SCREEN_HEIGHT - 20, SCREEN_WIDTH, 20, ILI9341_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_GREEN);
    tft.setCursor(8, SCREEN_HEIGHT - 14);
    tft.print(fileCount);
    tft.print(" files, ");
    tft.print(directoryCount);
    tft.print(" folders");
    if (listTruncated) {
        tft.setTextColor(ILI9341_YELLOW);
        tft.setCursor(206, SCREEN_HEIGHT - 14);
        tft.print("see Serial");
    }
}

void readTouchPosition(int &x, int &y) {
    TS_Point point = ts.getPoint();
    x = constrain(map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1),
        0, SCREEN_WIDTH - 1);
    y = constrain(map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1),
        0, SCREEN_HEIGHT - 1);
}

void handleTouch() {
    if (!ts.touched()) {
        touchWasDown = false;
        touchArmed = true;
        return;
    }

    uint32_t now = millis();
    if (!touchArmed || touchWasDown || now - lastTouchTime < 120) {
        return;
    }
    touchWasDown = true;
    lastTouchTime = now;

    int x = 0;
    int y = 0;
    readTouchPosition(x, y);
    Serial.printf("Touch at x=%d, y=%d\n", x, y);

    if (showingImage) {
        Serial.println("Clicked image view; not a file-list item.");
        closeGifPlayback();
        drawListingScreen();
        return;
    }

    if (y < LIST_TOP) {
        Serial.println("Clicked location is not a file.");
        return;
    }

    int row = (y - LIST_TOP) / LIST_LINE_HEIGHT;
    if (row >= displayedRows || row >= LIST_MAX_ROWS) {
        Serial.println("Clicked location is not a file.");
        return;
    }

    VisibleEntry &entry = visibleEntries[row];
    if (x < entry.xStart || x >= entry.xEnd || !entry.isFile) {
        Serial.println("Clicked location is not a file.");
        return;
    }

    if (!entry.isImage) {
        Serial.print("Clicked file is not a supported image: ");
        Serial.println(entry.name);
        return;
    }

    Serial.print("Clicked image file: ");
    Serial.println(entry.path[0] == '\0' ? entry.name : entry.path);
    if (entry.path[0] == '\0') {
        Serial.println("Image path is unavailable; cannot display it.");
        return;
    }
    displayImage(entry.path);
}

} // namespace

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }
    lastStatsDump = millis();
    TJpgDec.setCallback(jpgOutput);
    gifDecoder.begin(LITTLE_ENDIAN_PIXELS);
    touchArmed = false;

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(8, 8);
    tft.println("SD card files");
    tft.setTextSize(1);
    tft.setCursor(8, 42);
    tft.println("Initializing card...");

    Serial.println();
    Serial.println("Initializing SD card");
    if (!selectSdBus() || !SD.begin(SD_CARD_CS, SPI)) {
        Serial.println("ERROR: SD card initialization failed");
        drawMessage("Card mount failed", ILI9341_RED);
        selectTouchBus();
        return;
    }

    uint8_t cardType = SD.cardType();
    if (cardType == CARD_NONE) {
        Serial.println("ERROR: No SD card detected");
        drawMessage("No card detected", ILI9341_RED);
        selectTouchBus();
        return;
    }

    Serial.print("Card type: ");
    if (cardType == CARD_MMC) {
        Serial.println("MMC");
    } else if (cardType == CARD_SD) {
        Serial.println("SDSC");
    } else if (cardType == CARD_SDHC) {
        Serial.println("SDHC/SDXC");
    } else {
        Serial.println("unknown");
    }

    Serial.println("Files and folders on SD card:");
    drawListingScreen();
}

void loop() {
    handleTouch();
    processGifPlayback();

    if (millis() - lastStatsDump >= STATS_DUMP_INTERVAL_MS) {
        dump_stats_serial();
        lastStatsDump = millis();
    }

    delay(10);
}
