// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"

#include <SD.h>
#include <TJpg_Decoder.h>
#include <PNGdec.h>
#include <ctype.h>
#include <string.h>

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

struct VisibleEntry {
    char path[SD_PATH_CAPACITY];
    char name[48];
    bool isFile;
    bool isImage;
    int xStart;
    int xEnd;
};

PNG pngDecoder;
File pngFile;
int displayedRows = 0;
uint32_t entryCount = 0;
uint32_t fileCount = 0;
uint32_t directoryCount = 0;
bool listTruncated = false;
bool showingImage = false;
bool touchWasDown = false;
bool touchArmed = false;
uint32_t lastTouchTime = 0;
int imageOffsetX = 0;
int imageOffsetY = 0;
VisibleEntry visibleEntries[LIST_MAX_ROWS];
uint16_t pngLineBuffer[SCREEN_WIDTH];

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
    bool isImage = !isDirectory &&
        (hasExtension(name, ".jpg") || hasExtension(name, ".jpeg") ||
            hasExtension(name, ".png"));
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

        for (uint8_t indent = 0; indent < depth; ++indent) {
            Serial.print("  ");
        }
        if (isDirectory) {
            ++directoryCount;
            Serial.print("[DIR]  ");
        } else {
            ++fileCount;
            Serial.print("[FILE] ");
        }
        Serial.print(name);
        if (!isDirectory) {
            Serial.print(" (");
            Serial.print(static_cast<unsigned long>(entry.size()));
            Serial.print(" bytes)");
        }
        Serial.println();

        if (!pathValid) {
            Serial.print("Path too long; cannot open: ");
            Serial.println(name);
        }
        printEntryToDisplay(name, pathValid ? path : "", isDirectory, depth);
        if (isDirectory && depth < MAX_DIRECTORY_DEPTH) {
            if (pathValid) {
                listDirectory(entry, path, depth + 1);
            }
        } else if (isDirectory) {
            Serial.println("  Maximum directory depth reached; skipping contents");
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
        Serial.print("Clicked file is not a PNG/JPG: ");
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
    TJpgDec.setCallback(jpgOutput);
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
    delay(10);
}
