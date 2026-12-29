#include "defaults.h"
#include <WiFi.h>
#include "common.cpp"
#include "common_touch.cpp"

#include <ArduinoJson.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <mbedtls/sha256.h>

// CYD Application Package Information
#define CYD_APP_NAME       "menu"
#define CYD_APP_VERSION    "1.0.3"
#define CYD_APP_ICON       "art/unknown.jpg"
#define CYD_APP_ID "menu"
// App Update writes this program to the menu partition instead of the SD card
#define CYD_APP_INSTALL_TO "menu"

namespace {

const char SELECTOR_BOARD[] = "ESP32-2432S028R";
const char SELECTOR_NVS_NAMESPACE[] = "cyd-menu";
const uint8_t SELECTOR_SD_CS = 5;
const uint8_t SELECTOR_SD_SCK = 18;
const uint8_t SELECTOR_SD_MISO = 19;
const uint8_t SELECTOR_SD_MOSI = 23;
const uint8_t SELECTOR_MAX_APPS = 32;
const uint8_t SELECTOR_ROWS_PER_PAGE = 3;
const int SELECTOR_LIST_TOP = 40;
const int SELECTOR_ROW_HEIGHT = 44;
const int SELECTOR_ICON_SIZE = 40;
const int SELECTOR_ICON_FILE_SIZE = 64; // pixels, as made by cyd-package.py
const size_t SELECTOR_ICON_BYTES =
    SELECTOR_ICON_SIZE * SELECTOR_ICON_SIZE * sizeof(uint16_t);
// Icons stay in memory as long as this much remains free for everything else.
const uint32_t SELECTOR_MIN_FREE_HEAP = 60 * 1024;
const int SELECTOR_FOOTER_TOP = 176;

struct SelectorApp {
    char id[32];
    char name[64];
    char version[24];
    char iconPath[96];
    char manifestPath[96];
    char imagePath[128];
    char sha256[65];
    uint32_t imageSize;
};

// The USB upload of the menu (scripts/set_factory_boot.py) also installs App Update.
// It cannot write to NVS without erasing the saved Wi-Fi passwords, so it leaves this
// record in the last sector of the app partition. Must match the script.
const char SELECTOR_USB_MAGIC[8] = {'C', 'Y', 'D', 'U', 'S', 'B', '0', '1'};
const uint32_t SELECTOR_USB_RECORD_BYTES = 4096;

struct SelectorUsbRecord {
    char magic[8];
    uint32_t imageSize;
    char id[32];
    char name[64];
    char version[24];
    char sha256[65];
};

SelectorApp selectorApps[SELECTOR_MAX_APPS];
uint16_t* selectorIconCache[SELECTOR_MAX_APPS] = {}; // null: not in memory
bool selectorIconMissing[SELECTOR_MAX_APPS] = {};    // no valid file, do not retry
bool selectorIconShown[SELECTOR_MAX_APPS] = {};      // false: still to be loaded
char selectorInstalledAppId[32] = {};
char selectorInstalledAppName[64] = {};
char selectorInstalledAppVersion[24] = {};
char selectorInstalledAppSha256[65] = {};
uint32_t selectorInstalledAppSize = 0;
uint8_t selectorAppCount = 0;
uint16_t selectorManifestCount = 0;
int selectorPage = 0;
int selectorSelectedApp = -1;
bool selectorTouchWasDown = false;
bool selectorInstalledAppValid = false;
bool selectorInstallInProgress = false;
bool selectorShowInstallComplete = false;
char selectorStatus[80] = "Select an application to install.";
char selectorFooterDetail[80] = {};

bool selectorSelectSdBus() {
    SPI.end();
    return SPI.begin(
        SELECTOR_SD_SCK,
        SELECTOR_SD_MISO,
        SELECTOR_SD_MOSI,
        SELECTOR_SD_CS
    );
}

bool selectorSelectTouchBus() {
    SPI.end();
    return SPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
}

void selectorSetStatus(const char* message) {
    selectorShowInstallComplete = false;
    selectorFooterDetail[0] = '\0';
    snprintf(selectorStatus, sizeof(selectorStatus), "%s", message);
}

void selectorDrawFittedText(
    const char* text,
    int x,
    int y,
    int maxWidth,
    uint8_t textSize
) {
    const size_t maxCharacters =
        static_cast<size_t>(maxWidth / (6 * textSize));
    const size_t length = strlen(text);
    tft.setTextSize(textSize);
    tft.setCursor(x, y);
    if (length <= maxCharacters) {
        tft.print(text);
        return;
    }

    char fitted[96];
    if (maxCharacters <= 3) {
        const size_t copied = maxCharacters < sizeof(fitted) - 1
            ? maxCharacters
            : sizeof(fitted) - 1;
        memcpy(fitted, text, copied);
        fitted[copied] = '\0';
    } else {
        const size_t copied = maxCharacters - 3 < sizeof(fitted) - 4
            ? maxCharacters - 3
            : sizeof(fitted) - 4;
        memcpy(fitted, text, copied);
        memcpy(fitted + copied, "...", 4);
    }
    tft.print(fitted);
}

bool selectorHasJsonExtension(const char* filename) {
    const size_t length = strlen(filename);
    if (length < 5) {
        return false;
    }

    const char* extension = filename + length - 5;
    return tolower(static_cast<unsigned char>(extension[0])) == '.' &&
           tolower(static_cast<unsigned char>(extension[1])) == 'j' &&
           tolower(static_cast<unsigned char>(extension[2])) == 's' &&
           tolower(static_cast<unsigned char>(extension[3])) == 'o' &&
           tolower(static_cast<unsigned char>(extension[4])) == 'n';
}

bool selectorCopyField(char* destination, size_t capacity, const char* value) {
    if (value == nullptr || value[0] == '\0' || strlen(value) >= capacity) {
        return false;
    }
    memcpy(destination, value, strlen(value) + 1);
    return true;
}

bool selectorValidImagePath(const char* path) {
    if (path == nullptr || path[0] == '\0' || path[0] == '/' ||
        strchr(path, '\\') != nullptr || strchr(path, ':') != nullptr) {
        return false;
    }

    const char* segment = path;
    for (const char* cursor = path; ; ++cursor) {
        if (*cursor == '/' || *cursor == '\0') {
            const size_t segmentLength = static_cast<size_t>(cursor - segment);
            if (segmentLength == 0 ||
                (segmentLength == 1 && segment[0] == '.') ||
                (segmentLength == 2 && segment[0] == '.' && segment[1] == '.')) {
                return false;
            }
            if (*cursor == '\0') {
                break;
            }
            segment = cursor + 1;
        }
    }

    const size_t length = strlen(path);
    return length >= 4 &&
           tolower(static_cast<unsigned char>(path[length - 4])) == '.' &&
           tolower(static_cast<unsigned char>(path[length - 3])) == 'b' &&
           tolower(static_cast<unsigned char>(path[length - 2])) == 'i' &&
           tolower(static_cast<unsigned char>(path[length - 1])) == 'n';
}

bool selectorIsSha256(const char* value) {
    if (value == nullptr || strlen(value) != 64) {
        return false;
    }
    for (size_t i = 0; i < 64; ++i) {
        if (!isxdigit(static_cast<unsigned char>(value[i]))) {
            return false;
        }
    }
    return true;
}

int selectorHexValue(char value) {
    const char lower = static_cast<char>(tolower(static_cast<unsigned char>(value)));
    if (lower >= '0' && lower <= '9') {
        return lower - '0';
    }
    if (lower >= 'a' && lower <= 'f') {
        return lower - 'a' + 10;
    }
    return -1;
}

bool selectorDigestMatchesHex(const uint8_t digest[32], const char* expected) {
    if (!selectorIsSha256(expected)) {
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        const int high = selectorHexValue(expected[i * 2]);
        const int low = selectorHexValue(expected[i * 2 + 1]);
        if (digest[i] != static_cast<uint8_t>((high << 4) | low)) {
            return false;
        }
    }
    return true;
}

bool selectorSha256Equal(const char* left, const char* right) {
    if (!selectorIsSha256(left) || !selectorIsSha256(right)) {
        return false;
    }
    for (size_t i = 0; i < 64; ++i) {
        if (tolower(static_cast<unsigned char>(left[i])) !=
            tolower(static_cast<unsigned char>(right[i]))) {
            return false;
        }
    }
    return true;
}

const esp_partition_t* selectorOtaPartition() {
    return esp_partition_find_first(
        ESP_PARTITION_TYPE_APP,
        ESP_PARTITION_SUBTYPE_APP_OTA_0,
        nullptr
    );
}

bool selectorHashPartition(
    const esp_partition_t* partition,
    uint32_t imageSize,
    uint8_t digest[32]
) {
    if (partition == nullptr || imageSize == 0 || imageSize > partition->size) {
        return false;
    }

    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool valid = mbedtls_sha256_starts(&context, 0) == 0;
    uint8_t buffer[1024];
    uint32_t offset = 0;

    while (valid && offset < imageSize) {
        const uint32_t remaining = imageSize - offset;
        const size_t chunkSize =
            remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        if (esp_partition_read(partition, offset, buffer, chunkSize) != ESP_OK ||
            mbedtls_sha256_update(&context, buffer, chunkSize) != 0) {
            valid = false;
            break;
        }
        offset += static_cast<uint32_t>(chunkSize);
    }

    if (valid && mbedtls_sha256_finish(&context, digest) != 0) {
        valid = false;
    }
    mbedtls_sha256_free(&context);
    return valid;
}

bool selectorParseManifest(File& file, const char* manifestPath, SelectorApp& app) {
    JsonDocument document;
    const DeserializationError error = deserializeJson(document, file);
    if (error) {
        Serial.printf("Invalid manifest JSON: %s\n", error.c_str());
        return false;
    }

    if (document["format"].as<int>() != 1) {
        Serial.println("Skipping manifest with unsupported format");
        return false;
    }

    const char* id = document["id"].as<const char*>();
    const char* name = document["name"].as<const char*>();
    const char* version = document["version"].as<const char*>();
    const char* icon = document["icon"].as<const char*>();
    const char* board = document["board"].as<const char*>();
    const char* imagePath = document["imagefile"].as<const char*>();
    const char* sha256 = document["sha256"].as<const char*>();
    const JsonVariantConst imageSize = document["image_size"];
    if (!selectorCopyField(app.id, sizeof(app.id), id) ||
        !selectorCopyField(app.name, sizeof(app.name), name) ||
        !selectorCopyField(app.version, sizeof(app.version), version) ||
        !selectorCopyField(app.iconPath, sizeof(app.iconPath), icon) ||
        !selectorCopyField(app.manifestPath, sizeof(app.manifestPath), manifestPath) ||
        !selectorCopyField(app.imagePath, sizeof(app.imagePath), imagePath) ||
        !selectorCopyField(app.sha256, sizeof(app.sha256), sha256) ||
        board == nullptr || strcmp(board, SELECTOR_BOARD) != 0 ||
        !imageSize.is<uint32_t>() || !selectorValidImagePath(app.imagePath) ||
        !selectorIsSha256(app.sha256)) {
        Serial.println("Skipping manifest with invalid or incomplete package metadata");
        return false;
    }
    app.imageSize = imageSize.as<uint32_t>();
    if (app.imageSize == 0) {
        Serial.println("Skipping manifest with an empty firmware image");
        return false;
    }
    return true;
}

void selectorScanManifests() {
    File root = SD.open("/");
    if (!root || !root.isDirectory()) {
        selectorSetStatus("Could not read the SD card root.");
        Serial.println("ERROR: Could not open SD card root directory");
        return;
    }

    File entry = root.openNextFile();
    while (entry) {
        if (!entry.isDirectory() && selectorHasJsonExtension(entry.name())) {
            ++selectorManifestCount;
            if (selectorAppCount < SELECTOR_MAX_APPS) {
                SelectorApp app = {};
                const char* entryName = entry.name();
                char manifestPath[sizeof(app.manifestPath)];
                int pathLength = 0;
                if (entryName[0] == '/') {
                    pathLength = snprintf(
                        manifestPath, sizeof(manifestPath), "%s", entryName
                    );
                } else {
                    pathLength = snprintf(
                        manifestPath, sizeof(manifestPath), "/%s", entryName
                    );
                }
                if (pathLength < 0 ||
                    static_cast<size_t>(pathLength) >= sizeof(manifestPath)) {
                    Serial.println("Skipping manifest with an oversized filename");
                } else if (selectorParseManifest(entry, manifestPath, app)) {
                    selectorApps[selectorAppCount++] = app;
                    Serial.printf("Found application: %s (%s)\n", app.name, app.id);
                }
            } else {
                Serial.println("Application list is full; additional manifests skipped");
            }
        }
        entry.close();
        entry = root.openNextFile();
    }
    root.close();

    if (selectorAppCount == 0) {
        selectorSetStatus(
            selectorManifestCount == 0
                ? "No application manifests found in the SD card root."
                : "No valid application manifests found."
        );
    } else {
        snprintf(
            selectorStatus,
            sizeof(selectorStatus),
            "%u application(s) found in the SD card root.",
            static_cast<unsigned>(selectorAppCount)
        );
    }
}

bool selectorVerifyInstalledImage() {
    const esp_partition_t* partition = selectorOtaPartition();
    esp_app_desc_t appDescription = {};
    uint8_t digest[32];
    return partition != nullptr &&
           selectorInstalledAppSize > 0 &&
           selectorInstalledAppSize <= partition->size &&
           esp_ota_get_partition_description(partition, &appDescription) == ESP_OK &&
           selectorHashPartition(partition, selectorInstalledAppSize, digest) &&
           selectorDigestMatchesHex(digest, selectorInstalledAppSha256);
}

bool selectorSaveInstalledApplication(const SelectorApp& app);

// Saves an app that was installed over USB as the installed app.
void selectorImportUsbInstall() {
    const esp_partition_t* partition = selectorOtaPartition();
    if (partition == nullptr || partition->size <= SELECTOR_USB_RECORD_BYTES) {
        return;
    }
    const uint32_t offset = partition->size - SELECTOR_USB_RECORD_BYTES;
    SelectorUsbRecord record;
    if (esp_partition_read(partition, offset, &record, sizeof(record)) != ESP_OK ||
        memcmp(record.magic, SELECTOR_USB_MAGIC, sizeof(record.magic)) != 0) {
        return;
    }
    record.id[sizeof(record.id) - 1] = '\0';
    record.name[sizeof(record.name) - 1] = '\0';
    record.version[sizeof(record.version) - 1] = '\0';
    record.sha256[sizeof(record.sha256) - 1] = '\0';

    SelectorApp app = {};
    uint8_t digest[32];
    if (record.imageSize <= offset &&
        selectorCopyField(app.id, sizeof(app.id), record.id) &&
        selectorCopyField(app.name, sizeof(app.name), record.name) &&
        selectorCopyField(app.version, sizeof(app.version), record.version) &&
        selectorCopyField(app.sha256, sizeof(app.sha256), record.sha256) &&
        selectorHashPartition(partition, record.imageSize, digest) &&
        selectorDigestMatchesHex(digest, app.sha256)) {
        app.imageSize = record.imageSize;
        if (!selectorSaveInstalledApplication(app)) {
            Serial.println("Could not save the app installed over USB; will retry.");
            return;
        }
        Serial.printf("Installed over USB: %s v%s\n", app.id, app.version);
    } else {
        Serial.println("Ignoring a USB install record that does not match the app.");
    }
    // Used only once. Otherwise it would replace the record of a later install.
    if (esp_partition_erase_range(
            partition, offset, SELECTOR_USB_RECORD_BYTES) != ESP_OK) {
        Serial.println("Could not erase the USB install record.");
    }
}

bool selectorLoadInstalledApplication() {
    selectorInstalledAppValid = false;
    selectorInstalledAppId[0] = '\0';
    selectorInstalledAppName[0] = '\0';
    selectorInstalledAppVersion[0] = '\0';
    selectorInstalledAppSha256[0] = '\0';
    selectorInstalledAppSize = 0;

    Preferences preferences;
    if (!preferences.begin(SELECTOR_NVS_NAMESPACE, true)) {
        return false;
    }

    const bool installPending = preferences.getBool("pending", false);
    if (installPending || !preferences.isKey("app_id") ||
        !preferences.isKey("app_ver") || !preferences.isKey("app_sha") ||
        !preferences.isKey("app_size")) {
        preferences.end();
        Serial.println("No complete installed-app record found.");
        return false;
    }

    const bool hasAppName = preferences.isKey("app_name");
    const size_t idLength = preferences.getString(
        "app_id", selectorInstalledAppId, sizeof(selectorInstalledAppId)
    );
    const size_t nameLength = hasAppName
        ? preferences.getString(
              "app_name", selectorInstalledAppName,
              sizeof(selectorInstalledAppName)
          )
        : 0;
    const size_t versionLength = preferences.getString(
        "app_ver", selectorInstalledAppVersion, sizeof(selectorInstalledAppVersion)
    );
    const size_t hashLength = preferences.getString(
        "app_sha", selectorInstalledAppSha256, sizeof(selectorInstalledAppSha256)
    );
    selectorInstalledAppSize = preferences.getUInt("app_size", 0);
    preferences.end();

    if (idLength <= 1 || versionLength <= 1 ||
        hashLength != sizeof(selectorInstalledAppSha256) ||
        !selectorIsSha256(selectorInstalledAppSha256) ||
        selectorInstalledAppSize == 0) {
        selectorInstalledAppId[0] = '\0';
        selectorInstalledAppName[0] = '\0';
        selectorInstalledAppVersion[0] = '\0';
        selectorInstalledAppSha256[0] = '\0';
        selectorInstalledAppSize = 0;
        Serial.println("No complete installed-app record found.");
        return false;
    }
    if (!hasAppName || nameLength <= 1 ||
        nameLength >= sizeof(selectorInstalledAppName)) {
        snprintf(
            selectorInstalledAppName, sizeof(selectorInstalledAppName), "%s",
            selectorInstalledAppId
        );
    }

    if (!selectorVerifyInstalledImage()) {
        selectorInstalledAppId[0] = '\0';
        selectorInstalledAppName[0] = '\0';
        selectorInstalledAppVersion[0] = '\0';
        selectorInstalledAppSha256[0] = '\0';
        selectorInstalledAppSize = 0;
        Serial.println("Installed OTA image failed its stored SHA256 verification.");
        return false;
    }

    selectorInstalledAppValid = true;
    Serial.printf("Verified installed application: %s\n", selectorInstalledAppId);
    return true;
}

bool selectorMarkInstallPending() {
    Preferences preferences;
    if (!preferences.begin(SELECTOR_NVS_NAMESPACE, false)) {
        return false;
    }
    const bool saved = preferences.putBool("pending", true) > 0;
    preferences.end();
    return saved;
}

bool selectorSaveInstalledApplication(const SelectorApp& app) {
    Preferences preferences;
    if (!preferences.begin(SELECTOR_NVS_NAMESPACE, false)) {
        return false;
    }

    const bool saved =
        preferences.putString("app_id", app.id) > 0 &&
        preferences.putString("app_name", app.name) > 0 &&
        preferences.putString("app_ver", app.version) > 0 &&
        preferences.putString("app_sha", app.sha256) > 0 &&
        preferences.putUInt("app_size", app.imageSize) > 0 &&
        preferences.putBool("pending", false) > 0;
    preferences.end();
    return saved;
}

bool selectorAppMatchesInstalled(const SelectorApp& app) {
    return selectorInstalledAppValid &&
           strcmp(app.id, selectorInstalledAppId) == 0 &&
           app.imageSize == selectorInstalledAppSize &&
           selectorSha256Equal(app.sha256, selectorInstalledAppSha256);
}

// An app that is in the app partition but not on the SD card can only be launched.
bool selectorIsOnSdCard(const SelectorApp& app) {
    return app.manifestPath[0] != '\0';
}

// Lists the installed app first if it is not on the SD card. A new device with an
// empty SD card needs this to start App Update.
void selectorAddInstalledApplication() {
    if (!selectorInstalledAppValid) {
        return;
    }
    for (uint8_t index = 0; index < selectorAppCount; ++index) {
        if (selectorAppMatchesInstalled(selectorApps[index])) {
            return;
        }
    }
    if (selectorAppCount == 0) {
        selectorSetStatus("No apps on the SD card yet.");
    } else if (selectorAppCount == SELECTOR_MAX_APPS) {
        --selectorAppCount;
    }
    // Runs before any icon is loaded, so only the apps have to move
    for (uint8_t index = selectorAppCount; index > 0; --index) {
        selectorApps[index] = selectorApps[index - 1];
    }
    ++selectorAppCount;
    SelectorApp& app = selectorApps[0];
    memset(&app, 0, sizeof(app));
    selectorCopyField(app.id, sizeof(app.id), selectorInstalledAppId);
    selectorCopyField(app.name, sizeof(app.name), selectorInstalledAppName);
    selectorCopyField(app.version, sizeof(app.version), selectorInstalledAppVersion);
    selectorCopyField(app.sha256, sizeof(app.sha256), selectorInstalledAppSha256);
    app.imageSize = selectorInstalledAppSize;
    selectorIconMissing[0] = true;
}

// After another app was written to the app partition, that entry is gone.
bool selectorRemoveOverwrittenApplication() {
    if (selectorAppCount == 0 || selectorIsOnSdCard(selectorApps[0]) ||
        selectorAppMatchesInstalled(selectorApps[0])) {
        return false;
    }
    free(selectorIconCache[0]);
    --selectorAppCount;
    for (uint8_t index = 0; index < selectorAppCount; ++index) {
        selectorApps[index] = selectorApps[index + 1];
        selectorIconCache[index] = selectorIconCache[index + 1];
        selectorIconMissing[index] = selectorIconMissing[index + 1];
    }
    selectorIconCache[selectorAppCount] = nullptr;
    selectorIconMissing[selectorAppCount] = false;
    if (selectorSelectedApp > 0) {
        --selectorSelectedApp;
        selectorPage = selectorSelectedApp / SELECTOR_ROWS_PER_PAGE;
    }
    return true;
}

uint32_t selectorReadLe32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

void selectorDrawMissingIcon(int x, int y) {
    tft.fillRect(x, y, SELECTOR_ICON_SIZE, SELECTOR_ICON_SIZE, ILI9341_BLACK);
    tft.drawRect(x, y, SELECTOR_ICON_SIZE, SELECTOR_ICON_SIZE, ILI9341_DARKGREY);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(x + 14, y + 12);
    tft.print("?");
}

// Reads a 64x64 BMP and scales it to the size on the screen.
bool selectorReadIcon(const char* relativePath, uint16_t* pixels) {
    char path[112];
    snprintf(
        path, sizeof(path), "%s%s", relativePath[0] == '/' ? "" : "/", relativePath
    );
    File icon = SD.open(path, FILE_READ);
    if (!icon) {
        return false;
    }
    icon.setBufferSize(4096); // reads several SD card sectors at once

    uint8_t header[54];
    bool valid = icon.read(header, sizeof(header)) == sizeof(header);
    bool topDown = false;
    if (valid) {
        const int32_t width = static_cast<int32_t>(selectorReadLe32(header + 18));
        const int32_t height = static_cast<int32_t>(selectorReadLe32(header + 22));
        const uint16_t bitsPerPixel =
            static_cast<uint16_t>(header[28]) |
            (static_cast<uint16_t>(header[29]) << 8);
        topDown = height < 0;
        valid = header[0] == 'B' && header[1] == 'M' &&
                width == SELECTOR_ICON_FILE_SIZE &&
                (topDown ? -height : height) == SELECTOR_ICON_FILE_SIZE &&
                bitsPerPixel == 24 && selectorReadLe32(header + 30) == 0;
    }
    const uint32_t pixelOffset = valid ? selectorReadLe32(header + 10) : 0;
    if (valid && pixelOffset != sizeof(header)) {
        valid = icon.seek(pixelOffset);
    }

    // Read all rows in one go. BMP rows are stored from bottom to top, and seeking
    // backwards for each row is slow on an SD card.
    const size_t rowBytes = SELECTOR_ICON_FILE_SIZE * 3; // needs no padding
    const size_t imageBytes = rowBytes * SELECTOR_ICON_FILE_SIZE;
    uint8_t* image = valid ? static_cast<uint8_t*>(malloc(imageBytes)) : nullptr;
    valid = image != nullptr && icon.read(image, imageBytes) == imageBytes;
    icon.close();

    for (int y = 0; valid && y < SELECTOR_ICON_SIZE; ++y) {
        const int sourceY = (y * SELECTOR_ICON_FILE_SIZE) / SELECTOR_ICON_SIZE;
        const int storedY =
            topDown ? sourceY : SELECTOR_ICON_FILE_SIZE - 1 - sourceY;
        for (int x = 0; x < SELECTOR_ICON_SIZE; ++x) {
            const int sourceX = (x * SELECTOR_ICON_FILE_SIZE) / SELECTOR_ICON_SIZE;
            const uint8_t* bgr = image + storedY * rowBytes + sourceX * 3;
            pixels[y * SELECTOR_ICON_SIZE + x] =
                tft.color565(bgr[2], bgr[1], bgr[0]);
        }
    }
    free(image);
    return valid;
}

int selectorRowTop(int index) {
    return SELECTOR_LIST_TOP +
           (index % SELECTOR_ROWS_PER_PAGE) * SELECTOR_ROW_HEIGHT;
}

// Draws the icon if it is in memory, or an empty box that is filled in later by
// selectorLoadNextIcon().
void selectorDrawIcon(int index) {
    const int x = 8;
    const int y = selectorRowTop(index) + 1;
    selectorIconShown[index] = true;
    if (selectorIconCache[index] != nullptr) {
        tft.drawRGBBitmap(
            x, y, selectorIconCache[index], SELECTOR_ICON_SIZE, SELECTOR_ICON_SIZE
        );
    } else if (selectorIconMissing[index]) {
        selectorDrawMissingIcon(x, y);
    } else {
        tft.fillRect(x, y, SELECTOR_ICON_SIZE, SELECTOR_ICON_SIZE, ILI9341_BLACK);
        selectorIconShown[index] = false;
    }
}

// Loads one icon of the current page. Returns false if there is nothing to load.
// One at a time, because the touchscreen cannot be read while the SD card is in use.
bool selectorLoadNextIcon() {
    int index = selectorPage * SELECTOR_ROWS_PER_PAGE;
    const int end = index + SELECTOR_ROWS_PER_PAGE;
    while (index < end && index < selectorAppCount && selectorIconShown[index]) {
        ++index;
    }
    if (index >= end || index >= selectorAppCount) {
        return false;
    }

    const uint32_t startMs = millis();
    uint16_t* pixels = static_cast<uint16_t*>(malloc(SELECTOR_ICON_BYTES));
    bool loaded = false;
    if (pixels != nullptr) {
        if (selectorSelectSdBus()) {
            loaded = selectorReadIcon(selectorApps[index].iconPath, pixels);
        }
        if (!selectorSelectTouchBus()) {
            Serial.println("ERROR: Could not restore touchscreen SPI bus");
        }
    }
    if (!loaded) {
        Serial.printf(
            "Could not load 64x64 BMP icon: %s\n", selectorApps[index].iconPath
        );
        free(pixels);
        pixels = nullptr;
        selectorIconMissing[index] = true;
    }

    selectorIconCache[index] = pixels;
    selectorDrawIcon(index);
    const uint32_t freeHeap = ESP.getFreeHeap();
    const bool keep = loaded && freeHeap >= SELECTOR_MIN_FREE_HEAP;
    if (loaded && !keep) {
        free(pixels);
        selectorIconCache[index] = nullptr;
    }
    Serial.printf(
        "Icon %s: %lu ms, %s, %lu bytes free\n",
        selectorApps[index].id,
        static_cast<unsigned long>(millis() - startMs),
        keep ? "kept in memory" : "not kept",
        static_cast<unsigned long>(freeHeap)
    );
    return true;
}

void selectorDrawButton(const char* label, int x, int width, uint16_t color) {
    tft.fillRoundRect(x, SELECTOR_FOOTER_TOP, width, 30, 5, color);
    tft.drawRoundRect(x, SELECTOR_FOOTER_TOP, width, 30, 5, ILI9341_WHITE);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_WHITE);
    const int textWidth = static_cast<int>(strlen(label)) * 6;
    tft.setCursor(x + (width - textWidth) / 2, SELECTOR_FOOTER_TOP + 11);
    tft.print(label);
}

void selectorDrawStaticScreen() {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    tft.setTextColor(ILI9341_CYAN);
    tft.setTextSize(2);
    tft.setCursor(4, 3);
    tft.print("CYD APP SELECTOR");
    tft.drawFastHLine(4, 36, SCREEN_WIDTH - 8, ILI9341_DARKGREY);
    tft.drawFastHLine(
        4,
        SELECTOR_LIST_TOP + SELECTOR_ROWS_PER_PAGE * SELECTOR_ROW_HEIGHT,
        SCREEN_WIDTH - 8,
        ILI9341_DARKGREY
    );
}

void selectorDrawInstalledStatus() {
    tft.fillRect(4, 21, SCREEN_WIDTH - 8, 14, ILI9341_BLACK);
    tft.setTextColor(ILI9341_YELLOW);
    tft.setTextSize(1);
    if (selectorInstalledAppValid) {
        char installedText[112];
        snprintf(
            installedText, sizeof(installedText), "Installed: %s v%s",
            selectorInstalledAppName, selectorInstalledAppVersion
        );
        selectorDrawFittedText(installedText, 4, 23, SCREEN_WIDTH - 8, 1);
    } else {
        tft.setCursor(4, 23);
        tft.print("Installed: none");
    }
}

void selectorDrawAppRow(int index) {
    const int firstIndex = selectorPage * SELECTOR_ROWS_PER_PAGE;
    const int row = index - firstIndex;
    if (row < 0 || row >= SELECTOR_ROWS_PER_PAGE || index >= selectorAppCount) {
        return;
    }

    const SelectorApp& app = selectorApps[index];
    const int y = selectorRowTop(index);
    const bool selected = index == selectorSelectedApp;
    const bool installed = selectorAppMatchesInstalled(app);
    const uint16_t background = selected ? ILI9341_DARKCYAN : ILI9341_DARKGREY;
    const int textWidth = installed ? 192 : 256;
    tft.fillRoundRect(4, y, SCREEN_WIDTH - 8, 42, 4, background);
    tft.drawRoundRect(
        4, y, SCREEN_WIDTH - 8, 42, 4,
        selected ? ILI9341_YELLOW : ILI9341_DARKGREY
    );
    selectorDrawIcon(index);

    tft.setTextColor(ILI9341_WHITE);
    const uint8_t nameSize = strlen(app.name) <= static_cast<size_t>(textWidth / 12)
        ? 2
        : 1;
    selectorDrawFittedText(app.name, 56, y + 5, textWidth, nameSize);

    char details[64];
    snprintf(details, sizeof(details), "v%s  [%s]", app.version, app.id);
    tft.setTextColor(ILI9341_CYAN);
    selectorDrawFittedText(details, 56, y + 26, textWidth, 1);

    if (installed) {
        tft.fillRoundRect(252, y + 12, 60, 18, 3, ILI9341_GREEN);
        tft.drawRoundRect(252, y + 12, 60, 18, 3, ILI9341_WHITE);
        tft.setTextSize(1);
        tft.setTextColor(ILI9341_BLACK);
        tft.setCursor(255, y + 17);
        tft.print("INSTALLED");
    }
}

void selectorDrawAppList() {
    const int listHeight = SELECTOR_ROWS_PER_PAGE * SELECTOR_ROW_HEIGHT;
    tft.fillRect(4, SELECTOR_LIST_TOP, SCREEN_WIDTH - 8, listHeight, ILI9341_BLACK);
    for (uint8_t row = 0; row < SELECTOR_ROWS_PER_PAGE; ++row) {
        const int index = selectorPage * SELECTOR_ROWS_PER_PAGE + row;
        if (index >= selectorAppCount) {
            break;
        }
        selectorDrawAppRow(index);
    }
}

void selectorDrawButtons() {
    selectorDrawButton("PREV", 4, 52, ILI9341_BLUE);
    selectorDrawButton("NEXT", 62, 52, ILI9341_BLUE);
    selectorDrawButton("INSTALL", 120, 92, ILI9341_BLUE);
    selectorDrawButton("LAUNCH", 218, 98, ILI9341_GREEN);
}

void selectorDrawFooter() {
    tft.fillRect(0, 211, SCREEN_WIDTH, SCREEN_HEIGHT - 211, ILI9341_BLACK);
    tft.setTextSize(1);
    if (selectorShowInstallComplete) {
        tft.setTextColor(ILI9341_GREEN);
        selectorDrawFittedText("INSTALLATION COMPLETE", 4, 212, SCREEN_WIDTH - 8, 1);
        tft.setTextColor(ILI9341_WHITE);
        selectorDrawFittedText(
            selectorFooterDetail, 4, 224, SCREEN_WIDTH - 8, 1
        );
        return;
    }

    tft.setTextColor(ILI9341_WHITE);
    if (selectorAppCount == 0) {
        selectorDrawFittedText(selectorStatus, 4, 218, SCREEN_WIDTH - 8, 1);
        return;
    }

    const int pageCount =
        (selectorAppCount + SELECTOR_ROWS_PER_PAGE - 1) / SELECTOR_ROWS_PER_PAGE;
    selectorDrawFittedText(selectorStatus, 4, 218, 250, 1);
    tft.setCursor(258, 218);
    tft.printf("Page %d/%d", selectorPage + 1, pageCount);
}

void selectorDrawMenu() {
    selectorDrawStaticScreen();
    selectorDrawInstalledStatus();
    selectorDrawAppList();
    selectorDrawButtons();
    selectorDrawFooter();
}

void selectorDrawInstallProgress(uint32_t completed, uint32_t total) {
    const int barX = 8;
    const int barY = 195;
    const int barWidth = SCREEN_WIDTH - 16;
    const int barHeight = 14;
    const uint32_t percent = total == 0
        ? 0
        : static_cast<uint32_t>(
              (static_cast<uint64_t>(completed) * 100) / total
          );
    const uint32_t boundedPercent = percent > 100 ? 100 : percent;
    const int fillWidth =
        (barWidth - 2) * static_cast<int>(boundedPercent) / 100;

    tft.fillRect(barX + 1, barY + 1, barWidth - 2, barHeight - 2, ILI9341_DARKGREY);
    if (fillWidth > 0) {
        tft.fillRect(
            barX + 1, barY + 1, fillWidth, barHeight - 2, ILI9341_GREEN
        );
    }
    tft.drawRect(barX, barY, barWidth, barHeight, ILI9341_WHITE);

    tft.fillRect(8, 214, SCREEN_WIDTH - 16, 16, ILI9341_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(8, 218);
    tft.printf(
        "%lu%%  %lu / %lu bytes",
        static_cast<unsigned long>(boundedPercent),
        static_cast<unsigned long>(completed),
        static_cast<unsigned long>(total)
    );
}

void selectorStartInstallFeedback(const SelectorApp& app) {
    selectorInstallInProgress = true;
    selectorShowInstallComplete = false;
    tft.fillRect(
        0,
        SELECTOR_FOOTER_TOP,
        SCREEN_WIDTH,
        SCREEN_HEIGHT - SELECTOR_FOOTER_TOP,
        ILI9341_BLACK
    );
    tft.drawRoundRect(4, 176, SCREEN_WIDTH - 8, 60, 5, ILI9341_DARKGREY);
    char title[64];
    snprintf(title, sizeof(title), "INSTALLING: %.40s", app.name);
    tft.setTextColor(ILI9341_YELLOW);
    selectorDrawFittedText(title, 8, 180, SCREEN_WIDTH - 16, 1);
    selectorDrawInstallProgress(0, app.imageSize);
}

void selectorFinishInstallFeedback(
    bool success,
    const SelectorApp& app,
    int appIndex,
    int previousInstalledIndex,
    const char* message = nullptr
) {
    selectorInstallInProgress = false;
    if (success && message == nullptr) {
        selectorSetStatus("INSTALLATION COMPLETE");
        selectorShowInstallComplete = true;
        snprintf(
            selectorFooterDetail, sizeof(selectorFooterDetail),
            "%.58s is ready to launch.", app.name
        );
    } else {
        selectorSetStatus(message != nullptr ? message : "Installation failed.");
    }

    tft.fillRect(
        0,
        SELECTOR_FOOTER_TOP,
        SCREEN_WIDTH,
        211 - SELECTOR_FOOTER_TOP,
        ILI9341_BLACK
    );
    selectorDrawButtons();
    selectorDrawInstalledStatus();
    if (previousInstalledIndex != appIndex) {
        selectorDrawAppRow(previousInstalledIndex);
    }
    selectorDrawAppRow(appIndex);
    selectorDrawFooter();
}

void selectorInstallSelectedApplication() {
    if (selectorSelectedApp < 0) {
        selectorSetStatus("Select an application first.");
        selectorDrawFooter();
        return;
    }

    if (!selectorIsOnSdCard(selectorApps[selectorSelectedApp])) {
        selectorSetStatus("Already installed. Tap LAUNCH.");
        selectorDrawFooter();
        return;
    }

    const int selectedIndex = selectorSelectedApp;
    const SelectorApp selectedApp = selectorApps[selectorSelectedApp];
    int previousInstalledIndex = -1;
    for (uint8_t index = 0; index < selectorAppCount; ++index) {
        if (selectorAppMatchesInstalled(selectorApps[index])) {
            previousInstalledIndex = index;
            break;
        }
    }
    selectorStartInstallFeedback(selectedApp);

    const esp_partition_t* target = selectorOtaPartition();
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (target == nullptr) {
        selectorFinishInstallFeedback(
            false, selectedApp, selectedIndex, previousInstalledIndex,
            "Install failed: OTA0 partition is missing."
        );
        return;
    }
    if (running != nullptr && running->address == target->address) {
        selectorFinishInstallFeedback(
            false, selectedApp, selectedIndex, previousInstalledIndex,
            "Reboot to the selector before installing."
        );
        return;
    }
    if (!selectorSelectSdBus()) {
        const bool touchRestored = selectorSelectTouchBus();
        selectorFinishInstallFeedback(
            false, selectedApp, selectedIndex, previousInstalledIndex,
            touchRestored
                ? "Install failed: could not select SD card SPI."
                : "Install failed: SD and touch SPI unavailable."
        );
        return;
    }

    File manifestFile;
    File imageFile;
    SelectorApp manifestApp = {};
    esp_ota_handle_t otaHandle = 0;
    bool otaHandleOpen = false;
    bool success = false;
    const char* failureMessage = "Installation failed.";
    mbedtls_sha256_context hashContext;
    mbedtls_sha256_init(&hashContext);
    uint8_t sourceDigest[32] = {};
    uint8_t buffer[1024];
    uint32_t copiedBytes = 0;

    do {
        manifestFile = SD.open(selectedApp.manifestPath, FILE_READ);
        if (!manifestFile ||
            !selectorParseManifest(
                manifestFile, selectedApp.manifestPath, manifestApp
            )) {
            failureMessage = "Install failed: manifest could not be read.";
            break;
        }
        manifestFile.close();

        if (strcmp(manifestApp.id, selectedApp.id) != 0 ||
            strcmp(manifestApp.imagePath, selectedApp.imagePath) != 0 ||
            manifestApp.imageSize != selectedApp.imageSize ||
            !selectorSha256Equal(manifestApp.sha256, selectedApp.sha256)) {
            failureMessage = "Install failed: manifest changed; rescan the card.";
            break;
        }
        if (manifestApp.imageSize > target->size) {
            failureMessage = "Install failed: firmware exceeds the OTA0 partition.";
            break;
        }

        char imagePath[sizeof(manifestApp.imagePath) + 1];
        const int imagePathLength = snprintf(
            imagePath, sizeof(imagePath), "/%s", manifestApp.imagePath
        );
        if (imagePathLength < 0 ||
            static_cast<size_t>(imagePathLength) >= sizeof(imagePath)) {
            failureMessage = "Install failed: firmware path is too long.";
            break;
        }

        imageFile = SD.open(imagePath, FILE_READ);
        if (!imageFile) {
            failureMessage = "Install failed: firmware BIN is missing.";
            break;
        }
        if (imageFile.size() != manifestApp.imageSize) {
            failureMessage = "Install failed: BIN size does not match manifest.";
            break;
        }
        if (mbedtls_sha256_starts(&hashContext, 0) != 0) {
            failureMessage = "Install failed: SHA256 could not start.";
            break;
        }
        if (!selectorMarkInstallPending()) {
            failureMessage = "Install failed: could not record update state.";
            break;
        }
        selectorInstalledAppValid = false;

        const esp_err_t beginResult =
            esp_ota_begin(target, manifestApp.imageSize, &otaHandle);
        if (beginResult != ESP_OK) {
            Serial.printf("esp_ota_begin failed: %s\n", esp_err_to_name(beginResult));
            failureMessage = "Install failed: could not prepare OTA0.";
            break;
        }
        otaHandleOpen = true;

        uint32_t nextProgressReport = 256 * 1024;
        uint32_t lastDisplayedPercent = 0;
        while (copiedBytes < manifestApp.imageSize) {
            const uint32_t remaining = manifestApp.imageSize - copiedBytes;
            const size_t chunkSize =
                remaining < sizeof(buffer) ? remaining : sizeof(buffer);
            const int bytesRead = imageFile.read(buffer, chunkSize);
            if (bytesRead != static_cast<int>(chunkSize)) {
                failureMessage = "Install failed: firmware BIN ended unexpectedly.";
                break;
            }
            if (mbedtls_sha256_update(
                    &hashContext,
                    buffer,
                    static_cast<size_t>(bytesRead)
                ) != 0) {
                failureMessage = "Install failed: SHA256 update error.";
                break;
            }
            const esp_err_t writeResult =
                esp_ota_write(otaHandle, buffer, static_cast<size_t>(bytesRead));
            if (writeResult != ESP_OK) {
                Serial.printf("esp_ota_write failed: %s\n", esp_err_to_name(writeResult));
                failureMessage = "Install failed: writing OTA0 failed.";
                break;
            }
            copiedBytes += static_cast<uint32_t>(bytesRead);
            const uint32_t progressPercent = static_cast<uint32_t>(
                (static_cast<uint64_t>(copiedBytes) * 100) /
                manifestApp.imageSize
            );
            if (progressPercent >= lastDisplayedPercent + 2 ||
                copiedBytes == manifestApp.imageSize) {
                selectorDrawInstallProgress(copiedBytes, manifestApp.imageSize);
                lastDisplayedPercent = progressPercent;
            }
            if (copiedBytes >= nextProgressReport ||
                copiedBytes == manifestApp.imageSize) {
                Serial.printf(
                    "Installed %u / %u firmware bytes\n",
                    static_cast<unsigned>(copiedBytes),
                    static_cast<unsigned>(manifestApp.imageSize)
                );
                nextProgressReport = copiedBytes + 256 * 1024;
            }
        }
        if (copiedBytes != manifestApp.imageSize) {
            break;
        }

        uint8_t extraByte = 0;
        if (imageFile.read(&extraByte, 1) > 0) {
            failureMessage = "Install failed: BIN is larger than its manifest size.";
            break;
        }
        if (mbedtls_sha256_finish(&hashContext, sourceDigest) != 0) {
            failureMessage = "Install failed: SHA256 finalization error.";
            break;
        }
        if (!selectorDigestMatchesHex(sourceDigest, manifestApp.sha256)) {
            failureMessage = "Install failed: BIN SHA256 does not match manifest.";
            break;
        }

        const esp_err_t endResult = esp_ota_end(otaHandle);
        otaHandleOpen = false;
        if (endResult != ESP_OK) {
            Serial.printf("esp_ota_end failed: %s\n", esp_err_to_name(endResult));
            failureMessage = "Install failed: OTA image validation failed.";
            break;
        }

        uint8_t flashDigest[32];
        if (!selectorHashPartition(
                target, manifestApp.imageSize, flashDigest
            ) ||
            !selectorDigestMatchesHex(flashDigest, manifestApp.sha256)) {
            failureMessage = "Install failed: OTA0 read-back verification failed.";
            break;
        }
        if (!selectorSaveInstalledApplication(manifestApp)) {
            failureMessage = "Image verified, but installed-app record could not be saved.";
            break;
        }

        snprintf(
            selectorInstalledAppId, sizeof(selectorInstalledAppId), "%s",
            manifestApp.id
        );
        snprintf(
            selectorInstalledAppName, sizeof(selectorInstalledAppName), "%s",
            manifestApp.name
        );
        snprintf(
            selectorInstalledAppVersion, sizeof(selectorInstalledAppVersion), "%s",
            manifestApp.version
        );
        snprintf(
            selectorInstalledAppSha256, sizeof(selectorInstalledAppSha256), "%s",
            manifestApp.sha256
        );
        selectorInstalledAppSize = manifestApp.imageSize;
        selectorInstalledAppValid = true;
        success = true;
    } while (false);

    mbedtls_sha256_free(&hashContext);
    if (otaHandleOpen) {
        const esp_err_t abortResult = esp_ota_abort(otaHandle);
        if (abortResult != ESP_OK) {
            Serial.printf("esp_ota_abort failed: %s\n", esp_err_to_name(abortResult));
        }
    }
    if (manifestFile) {
        manifestFile.close();
    }
    if (imageFile) {
        imageFile.close();
    }

    if (!success) {
        Serial.println(failureMessage);
    }
    const bool touchRestored = selectorSelectTouchBus();
    if (!touchRestored) {
        Serial.println("ERROR: Could not restore touchscreen SPI bus after install");
    }
    const char* finalMessage = success ? nullptr : failureMessage;
    if (!touchRestored) {
        finalMessage = success
            ? "Install complete; touch SPI restore failed."
            : "Install failed; touch SPI restore failed.";
    }
    selectorFinishInstallFeedback(
        success, selectedApp, selectedIndex, previousInstalledIndex,
        finalMessage
    );
    if (selectorRemoveOverwrittenApplication()) {
        selectorDrawMenu();
    }
}

void selectorLaunchSelectedApplication() {
    if (selectorSelectedApp < 0) {
        selectorSetStatus("Select an application first.");
        selectorDrawFooter();
        return;
    }

    const SelectorApp& app = selectorApps[selectorSelectedApp];
    if (!selectorAppMatchesInstalled(app)) {
        selectorSetStatus("Install the selected application before launching.");
        selectorDrawFooter();
        return;
    }

    const esp_partition_t* target = selectorOtaPartition();
    if (target == nullptr || !selectorVerifyInstalledImage()) {
        selectorInstalledAppValid = false;
        selectorSetStatus("Launch blocked: installed OTA0 image failed verification.");
        selectorDrawInstalledStatus();
        selectorDrawAppRow(selectorSelectedApp);
        selectorDrawFooter();
        return;
    }

    const esp_err_t bootResult = esp_ota_set_boot_partition(target);
    if (bootResult != ESP_OK) {
        Serial.printf(
            "esp_ota_set_boot_partition failed: %s\n",
            esp_err_to_name(bootResult)
        );
        selectorSetStatus("Launch failed: could not select OTA0 for boot.");
        selectorDrawFooter();
        return;
    }

    Serial.printf("Launching installed application: %s\n", app.id);
    selectorSetStatus("Launching application...");
    selectorDrawFooter();
    delay(150);
    // The display keeps its picture during a restart, so the list would show again
    tft.fillScreen(ILI9341_BLACK);
    esp_restart();
}

void selectorHandleTouch(int x, int y) {
    if (selectorInstallInProgress) {
        return;
    }

    if (y >= SELECTOR_LIST_TOP &&
        y < SELECTOR_LIST_TOP + SELECTOR_ROWS_PER_PAGE * SELECTOR_ROW_HEIGHT) {
        const int row = (y - SELECTOR_LIST_TOP) / SELECTOR_ROW_HEIGHT;
        const int index = selectorPage * SELECTOR_ROWS_PER_PAGE + row;
        if (index < selectorAppCount) {
            const int previousSelection = selectorSelectedApp;
            if (previousSelection == index) {
                return;
            }
            selectorSelectedApp = index;
            if (previousSelection >= selectorPage * SELECTOR_ROWS_PER_PAGE &&
                previousSelection <
                    (selectorPage + 1) * SELECTOR_ROWS_PER_PAGE) {
                selectorDrawAppRow(previousSelection);
            }
            selectorDrawAppRow(selectorSelectedApp);
            selectorSetStatus("Application selected.");
            selectorDrawFooter();
        }
        return;
    }

    if (y < SELECTOR_FOOTER_TOP || y >= SELECTOR_FOOTER_TOP + 30) {
        return;
    }

    if (x >= 4 && x < 56 && selectorPage > 0) {
        --selectorPage;
        selectorSelectedApp = -1;
        selectorSetStatus("Choose an application.");
        selectorDrawAppList();
        selectorDrawFooter();
    } else if (x >= 62 && x < 114 &&
               (selectorPage + 1) * SELECTOR_ROWS_PER_PAGE < selectorAppCount) {
        ++selectorPage;
        selectorSelectedApp = -1;
        selectorSetStatus("Choose an application.");
        selectorDrawAppList();
        selectorDrawFooter();
    } else if (x >= 120 && x < 212) {
        selectorInstallSelectedApplication();
    } else if (x >= 218 && x < 316) {
        selectorLaunchSelectedApplication();
    }
}

void selectorSetup() {
    setup_display();
    setup_touch();

    selectorSetStatus("Initializing SD card...");
    selectorDrawMenu();
    selectorSetStatus("Checking installed app...");
    selectorDrawFooter();

    Serial.println("Initializing selector SD card");
    selectorImportUsbInstall();
    selectorLoadInstalledApplication();
    selectorDrawInstalledStatus();
    selectorSetStatus("Initializing SD card...");
    selectorDrawFooter();
    if (!selectorSelectSdBus() || !SD.begin(SELECTOR_SD_CS, SPI) ||
        SD.cardType() == CARD_NONE) {
        selectorAddInstalledApplication();
        selectorSetStatus("SD card unavailable. Check card and contacts.");
        Serial.println("ERROR: SD card initialization failed or no card detected");
        selectorSelectTouchBus();
        selectorDrawAppList();
        selectorDrawFooter();
        return;
    }

    selectorScanManifests();
    selectorAddInstalledApplication();
    if (!selectorSelectTouchBus()) {
        selectorSetStatus("Could not restore touchscreen SPI bus.");
        Serial.println("ERROR: Could not restore touchscreen SPI bus");
    }
    selectorDrawInstalledStatus();
    selectorDrawAppList();
    selectorDrawFooter();
}

void selectorLoop() {
    if (selectorInstallInProgress) {
        delay(10);
        return;
    }

    const bool touched = ts.touched();
    if (!touched || selectorTouchWasDown) {
        selectorTouchWasDown = touched;
        // Touches are checked between icons, so a button works before all are loaded
        if (!selectorLoadNextIcon()) {
            delay(10);
        }
        return;
    }
    selectorTouchWasDown = true;

    const TS_Point point = ts.getPoint();
    const int x = constrain(
        map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1),
        0, SCREEN_WIDTH - 1
    );
    const int y = constrain(
        map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1),
        0, SCREEN_HEIGHT - 1
    );
    selectorHandleTouch(x, y);
}

} // namespace

void setup() {
    selectorSetup();
}

void loop() {
    selectorLoop();
}
