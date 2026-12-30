#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_sdcard.h"
#include "common_touch.h"
#include "common_keyboard.h"
#include "common_wifi.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include <sodium.h>

#include <algorithm>
#include <ctype.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_system.h>
#include <map>
#include <nvs.h>
#include <nvs_flash.h>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <utility>
#include <vector>

#define CYD_APP_NAME "App Update"
#define CYD_APP_VERSION "1.0.10"
#define CYD_APP_ICON "art/app_update.png"
#define CYD_APP_ID "app_update"

namespace {

const char CATALOG_URL[] =
    "https://kangry.com/cyd-apps/index.php?action=catalog";
const uint8_t RELEASE_SIGNATURE_DOMAIN[] = {
    'C', 'Y', 'D', '-', 'R', 'E', 'L', 'E', 'A', 'S', 'E', '-', 'V', '1', 0
};
const uint8_t RELEASE_PUBLIC_KEY[crypto_sign_ed25519_PUBLICKEYBYTES] = {
    0x8a, 0x84, 0x8f, 0xbc, 0x10, 0x98, 0x00, 0x42,
    0x85, 0xd4, 0xbd, 0x49, 0x10, 0x85, 0x90, 0xcf,
    0xb0, 0x89, 0x77, 0x91, 0xe3, 0xb0, 0x63, 0xbb,
    0xbd, 0x47, 0x61, 0x2f, 0x68, 0xf4, 0x9e, 0xd9
};

const uint32_t HTTP_TIMEOUT_MS = 30000;
const uint32_t SYNC_TIMEOUT_MS = 10000;
const uint32_t CLOCK_SYNC_TIMEOUT_MS = 15000;
const size_t MAX_JSON_BYTES = 48 * 1024;
const uint32_t MAX_ARTIFACT_BYTES = 32UL * 1024UL * 1024UL;
const size_t MAX_APPS = 64;
// Tells the website what this version can handle. Raise it when a change here or on
// the website is not compatible, see src/cyd-web-app/README.md, section 6.
const int UPDATER_API = 2;
const size_t MAX_ARTIFACTS = 100; // same as the website
const size_t ROW_COUNT = 3;
const int FILTER_TOP = 31;
const int FILTER_HEIGHT = 24;
const int LIST_TOP = 60;
const int ROW_HEIGHT = 46;
const int DOWNLOAD_X = 252;
const int DOWNLOAD_WIDTH = 62;
const int FOOTER_TOP = 205;
const int NAV_TOP = 214;
const int NAV_HEIGHT = 22;
const int NEXT_X = 124;
const int NEXT_WIDTH = 58;
const int RESTART_X = 258; // far from the other buttons, against accidental taps
const int RESTART_WIDTH = 58;

enum AppFilter {
    FILTER_UPDATED,
    FILTER_NEW,
    FILTER_ALL
};

struct ArtifactDownload {
    String key;
    String relativePath;
    String sha256;
    String signature;
    uint32_t size;
    uint32_t artifactId;
};

// The list of apps has only the ID, name and version from the catalog, which are not
// verified. installRelease() loads the rest and verifies the release signature.
struct AppRelease {
    String id;
    String name;
    String version;
    String manifestJson;
    String installedVersion;
    std::vector<ArtifactDownload> artifacts;
    bool installed;
    bool installToMenu; // the firmware goes to the menu partition, not the SD card
};

struct InstalledApp {
    String id;
    String version;
};

class SdBusScope {
public:
    SdBusScope() : ready_(selectSdBus()) {
        if (!ready_) {
            Serial.println("SD: Could not select the SD card SPI bus");
            selectTouchBus();
        }
    }

    ~SdBusScope() {
        if (ready_ && !selectTouchBus()) {
            Serial.println("SD: Could not restore the touchscreen SPI bus");
        }
    }

    bool ready() const {
        return ready_;
    }

private:
    bool ready_;
};

class VectorSink : public Stream {
public:
    VectorSink(std::vector<uint8_t>& output, size_t maximum)
        : output_(output), maximum_(maximum), overflowed_(false) {}

    size_t write(uint8_t value) override {
        return write(&value, 1);
    }

    size_t write(const uint8_t* data, size_t length) override {
        if (output_.size() > maximum_ || length > maximum_ - output_.size()) {
            overflowed_ = true;
            return 0;
        }
        // Grow in small steps. By default the vector doubles its size, which needs
        // far more memory than the response itself.
        if (output_.size() + length > output_.capacity()) {
            output_.reserve(output_.size() + length + 4096);
        }
        output_.insert(output_.end(), data, data + length);
        return length;
    }

    int available() override {
        return 0;
    }

    int read() override {
        return -1;
    }

    int peek() override {
        return -1;
    }

    void flush() override {}

    bool overflowed() const {
        return overflowed_;
    }

private:
    std::vector<uint8_t>& output_;
    size_t maximum_;
    bool overflowed_;
};

class HashingFileSink : public Stream {
public:
    explicit HashingFileSink(File& file)
        : file_(file), bytesWritten_(0), failed_(false), started_(false) {
        mbedtls_sha256_init(&hash_);
        started_ = mbedtls_sha256_starts(&hash_, 0) == 0;
        failed_ = !started_;
    }

    ~HashingFileSink() override {
        mbedtls_sha256_free(&hash_);
    }

    size_t write(uint8_t value) override {
        return write(&value, 1);
    }

    size_t write(const uint8_t* data, size_t length) override {
        if (failed_ || length == 0) {
            return 0;
        }
        const size_t written = file_.write(data, length);
        if (written != length ||
            mbedtls_sha256_update(&hash_, data, written) != 0) {
            failed_ = true;
            return written;
        }
        bytesWritten_ += written;
        return written;
    }

    int available() override {
        return 0;
    }

    int read() override {
        return -1;
    }

    int peek() override {
        return -1;
    }

    void flush() override {
        file_.flush();
    }

    uint64_t bytesWritten() const {
        return bytesWritten_;
    }

    bool finish(uint8_t digest[32]) {
        return started_ && !failed_ &&
               mbedtls_sha256_finish(&hash_, digest) == 0;
    }

private:
    File& file_;
    mbedtls_sha256_context hash_;
    uint64_t bytesWritten_;
    bool failed_;
    bool started_;
};

std::vector<AppRelease> availableApps;
std::vector<InstalledApp> installedApps;
std::vector<size_t> visibleApps;
AppFilter currentFilter = FILTER_UPDATED;
int currentPage = 0;
bool touchWasDown = false;
bool appUpdateReady = false;
String statusMessage = "Connecting to Wi-Fi...";

void showMessage(const char* title, const String& detail = String()) {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(true);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(8, 12);
    tft.println(title);
    if (!detail.isEmpty()) {
        tft.println();
        tft.setTextSize(1);
        tft.println(detail);
    }
}

void showError(const char* title, const String& detail) {
    Serial.printf("%s: %s\n", title, detail.c_str());
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(true);
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    tft.setCursor(8, 12);
    tft.println(title);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(1);
    tft.println();
    tft.println(detail);
}

bool ensureClockSynchronized() {
    if (time(nullptr) >= 1700000000) {
        return true;
    }

    configTime(0, 0, "pool.ntp.org", "time.nist.gov");
    const uint32_t started = millis();
    while (millis() - started < CLOCK_SYNC_TIMEOUT_MS) {
        if (time(nullptr) >= 1700000000) {
            return true;
        }
        delay(250);
    }
    Serial.println("Clock sync failed; HTTPS requires valid system time");
    return false;
}

bool fetchResponse(
    const String& url,
    size_t maximumBytes,
    std::vector<uint8_t>& body,
    const String* postJson = nullptr
) {
    WiFiClient plainClient;
    NetworkClientSecure secureClient;
    HTTPClient http;
    http.setTimeout(postJson != nullptr ? SYNC_TIMEOUT_MS : HTTP_TIMEOUT_MS);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    if (url.startsWith("https://")) {
        if (!ensureClockSynchronized()) {
            return false;
        }
        secureClient.useBuiltinCACertBundle();
        if (!http.begin(secureClient, url)) {
            Serial.println("HTTP: Could not start secure request");
            return false;
        }
    } else {
        Serial.println("HTTP: Refusing non-HTTPS request");
        return false;
    }

    int status = 0;
    if (postJson != nullptr) {
        http.addHeader("Content-Type", "application/json");
        status = http.POST(
            reinterpret_cast<uint8_t*>(const_cast<char*>(postJson->c_str())),
            postJson->length());
    } else {
        status = http.GET();
    }
    if (status != HTTP_CODE_OK) {
        Serial.printf(
            "[APP UPDATE] HTTP request failed (status %d): %s\n",
            status, url.c_str()
        );
        http.end();
        return false;
    }

    const int contentLength = http.getSize();
    if (contentLength > 0 &&
        static_cast<size_t>(contentLength) > maximumBytes) {
        Serial.println("HTTP response exceeds the configured size limit");
        http.end();
        return false;
    }
    if (contentLength > 0) {
        body.reserve(static_cast<size_t>(contentLength));
    }

    VectorSink sink(body, maximumBytes);
    const int written = http.writeToStream(&sink);
    const bool success =
        written >= 0 &&
        !sink.overflowed() &&
        !body.empty() &&
        (contentLength < 0 ||
            body.size() == static_cast<size_t>(contentLength));
    if (!success) {
        Serial.printf(
            "[APP UPDATE] HTTP response read failed for %s "
            "(write status %d, received %u bytes, expected %d)\n",
            url.c_str(),
            written,
            static_cast<unsigned>(body.size()),
            contentLength
        );
    } else {
        Serial.printf(
            "[APP UPDATE] HTTP request OK: %s (%u bytes)\n",
            url.c_str(),
            static_cast<unsigned>(body.size())
        );
    }
    http.end();
    return success;
}

// Sends a POST request if there is something to post.
bool fetchJson(
    const String& url,
    JsonDocument& document,
    const String* postJson = nullptr
) try {
    std::vector<uint8_t> body;
    if (!fetchResponse(url, MAX_JSON_BYTES, body, postJson)) {
        return false;
    }

    const DeserializationError error =
        deserializeJson(document, body.data(), body.size());
    if (error) {
        Serial.printf(
            "[APP UPDATE] Invalid JSON from %s: %s\n",
            url.c_str(), error.c_str()
        );
        return false;
    }
    return true;
} catch (const std::bad_alloc&) {
    Serial.printf("[APP UPDATE] Not enough memory for %s\n", url.c_str());
    return false;
}

bool getString(JsonVariantConst value, String& output) {
    if (!value.is<const char*>()) {
        return false;
    }
    const char* text = value.as<const char*>();
    if (text == nullptr) {
        return false;
    }
    output = text;
    return !output.isEmpty();
}

bool getPositiveUint32(JsonVariantConst value, uint32_t& output) {
    if (value.is<uint32_t>()) {
        output = value.as<uint32_t>();
        return output != 0;
    }
    if (!value.is<const char*>()) {
        return false;
    }
    const char* text = value.as<const char*>();
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    uint64_t parsed = 0;
    for (size_t i = 0; text[i] != '\0'; ++i) {
        if (!isdigit(static_cast<unsigned char>(text[i]))) {
            return false;
        }
        parsed = parsed * 10 + static_cast<unsigned>(text[i] - '0');
        if (parsed > UINT32_MAX) {
            return false;
        }
    }
    output = static_cast<uint32_t>(parsed);
    return output != 0;
}

bool isValidApplicationId(const String& id) {
    if (id.isEmpty() || id.length() > 64 ||
        !isalnum(static_cast<unsigned char>(id[0]))) {
        return false;
    }
    for (size_t i = 0; i < id.length(); ++i) {
        const char value = id[i];
        if (!isalnum(static_cast<unsigned char>(value)) &&
            value != '_' && value != '-') {
            return false;
        }
    }
    return true;
}

bool parseVersion(const String& version, uint32_t parts[3]) {
    size_t start = 0;
    for (size_t part = 0; part < 3; ++part) {
        const size_t dot = version.indexOf('.', start);
        const size_t end = part == 2 ? version.length() : dot;
        if (end == static_cast<size_t>(-1) || end <= start ||
            (end - start > 1 && version[start] == '0')) {
            return false;
        }
        if (part == 2 && dot != static_cast<size_t>(-1)) {
            return false;
        }

        uint64_t value = 0;
        for (size_t i = start; i < end; ++i) {
            if (!isdigit(static_cast<unsigned char>(version[i]))) {
                return false;
            }
            value = value * 10 + static_cast<unsigned>(version[i] - '0');
            if (value > UINT32_MAX) {
                return false;
            }
        }
        parts[part] = static_cast<uint32_t>(value);
        start = end + 1;
    }
    return start == version.length() + 1;
}

int compareVersions(const String& left, const String& right) {
    uint32_t leftParts[3];
    uint32_t rightParts[3];
    if (!parseVersion(left, leftParts) || !parseVersion(right, rightParts)) {
        return 0;
    }
    for (size_t i = 0; i < 3; ++i) {
        if (leftParts[i] < rightParts[i]) {
            return -1;
        }
        if (leftParts[i] > rightParts[i]) {
            return 1;
        }
    }
    return 0;
}

int hexValue(char value) {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    value = static_cast<char>(tolower(static_cast<unsigned char>(value)));
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    return -1;
}

bool parseSha256(const String& text, uint8_t digest[32]) {
    if (text.length() != 64) {
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        const int high = hexValue(text[i * 2]);
        const int low = hexValue(text[i * 2 + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        digest[i] = static_cast<uint8_t>((high << 4) | low);
    }
    return true;
}

bool decodeSignature(const String& encoded, uint8_t signature[64]) {
    size_t decodedLength = 0;
    return mbedtls_base64_decode(
        signature,
        crypto_sign_ed25519_BYTES,
        &decodedLength,
        reinterpret_cast<const unsigned char*>(encoded.c_str()),
        encoded.length()
    ) == 0 && decodedLength == crypto_sign_ed25519_BYTES;
}

bool verifyDigestSignature(
    const String& encodedSignature,
    const uint8_t digest[32]
) {
    uint8_t signature[crypto_sign_ed25519_BYTES];
    return decodeSignature(encodedSignature, signature) &&
           crypto_sign_ed25519_verify_detached(
               signature,
               digest,
               32,
               RELEASE_PUBLIC_KEY
           ) == 0;
}

void appendJsonString(JsonString value, String& output) {
    static const char HEX_CHARS[] = "0123456789abcdef";
    output += '"';
    for (size_t i = 0; i < value.size(); ++i) {
        const uint8_t character =
            static_cast<uint8_t>(value.c_str()[i]);
        switch (character) {
            case '"':
                output += "\\\"";
                break;
            case '\\':
                output += "\\\\";
                break;
            case '\b':
                output += "\\b";
                break;
            case '\f':
                output += "\\f";
                break;
            case '\n':
                output += "\\n";
                break;
            case '\r':
                output += "\\r";
                break;
            case '\t':
                output += "\\t";
                break;
            default:
                if (character < 0x20) {
                    output += "\\u00";
                    output += HEX_CHARS[character >> 4];
                    output += HEX_CHARS[character & 0x0f];
                } else {
                    output += static_cast<char>(character);
                }
                break;
        }
    }
    output += '"';
}

bool appendCanonicalJson(
    JsonVariantConst value,
    String& output,
    bool rootObject = false
) {
    if (value.is<JsonObjectConst>()) {
        JsonObjectConst object = value.as<JsonObjectConst>();
        std::vector<JsonString> keys;
        keys.reserve(object.size());
        for (JsonPairConst pair : object) {
            const JsonString key = pair.key();
            if (rootObject &&
                key.size() == strlen("release_signature") &&
                memcmp(
                    key.c_str(),
                    "release_signature",
                    key.size()
                ) == 0) {
                continue;
            }
            keys.push_back(key);
        }
        std::sort(
            keys.begin(),
            keys.end(),
            [](JsonString left, JsonString right) {
                return strcmp(left.c_str(), right.c_str()) < 0;
            }
        );

        output += '{';
        bool first = true;
        for (JsonString key : keys) {
            if (!first) {
                output += ',';
            }
            first = false;
            appendJsonString(key, output);
            output += ':';
            if (!appendCanonicalJson(object[key.c_str()], output)) {
                return false;
            }
        }
        output += '}';
        return true;
    }

    if (value.is<JsonArrayConst>()) {
        JsonArrayConst array = value.as<JsonArrayConst>();
        output += '[';
        bool first = true;
        for (JsonVariantConst child : array) {
            if (!first) {
                output += ',';
            }
            first = false;
            if (!appendCanonicalJson(child, output)) {
                return false;
            }
        }
        output += ']';
        return true;
    }

    if (value.is<JsonString>()) {
        appendJsonString(value.as<JsonString>(), output);
        return true;
    }

    String serialized;
    if (serializeJson(value, serialized) == 0) {
        return false;
    }
    output += serialized;
    return true;
}

bool hashReleaseManifest(
    JsonVariantConst manifest,
    uint8_t digest[32]
) {
    if (!manifest.is<JsonObjectConst>()) {
        return false;
    }
    String canonical;
    if (!canonical.reserve(measureJson(manifest) + 1) ||
        !appendCanonicalJson(manifest, canonical, true)) {
        return false;
    }
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool valid = mbedtls_sha256_starts(&context, 0) == 0;
    if (valid) {
        valid = mbedtls_sha256_update(
            &context,
            RELEASE_SIGNATURE_DOMAIN,
            sizeof(RELEASE_SIGNATURE_DOMAIN)
        ) == 0;
    }
    if (valid) {
        valid = mbedtls_sha256_update(
            &context,
            reinterpret_cast<const unsigned char*>(canonical.c_str()),
            canonical.length()
        ) == 0;
    }
    if (valid) {
        valid = mbedtls_sha256_finish(&context, digest) == 0;
    }
    mbedtls_sha256_free(&context);
    return valid;
}

bool verifyReleaseManifest(JsonVariantConst manifest) {
    JsonVariantConst signatureValue = manifest["release_signature"];
    if (!signatureValue.is<const char*>()) {
        Serial.println("[APP UPDATE] Release signature is missing or not a string");
        return false;
    }
    const String encodedSignature = signatureValue.as<String>();
    uint8_t digest[32];
    if (!hashReleaseManifest(manifest, digest)) {
        Serial.println("Could not canonicalize release manifest");
        return false;
    }
    uint8_t signature[crypto_sign_ed25519_BYTES];
    if (!decodeSignature(encodedSignature, signature)) {
        Serial.println("[APP UPDATE] Release signature Base64 decoding failed");
        return false;
    }
    if (crypto_sign_ed25519_verify_detached(
            signature,
            digest,
            sizeof(digest),
            RELEASE_PUBLIC_KEY
        ) != 0) {
        Serial.print("[APP UPDATE] Release signature verification failed; digest=");
        for (uint8_t byte : digest) {
            Serial.printf("%02x", static_cast<unsigned int>(byte));
        }
        Serial.println();
        return false;
    }
    return true;
}

bool validateRelativePath(String& path) {
    if (path.isEmpty() || path.length() > 128 ||
        path.indexOf('\\') >= 0 || path.indexOf(':') >= 0) {
        return false;
    }
    if (path[0] == '/') {
        path.remove(0, 1);
    }
    if (path.isEmpty() || path[0] == '/') {
        return false;
    }

    size_t segmentStart = 0;
    for (size_t i = 0; i <= path.length(); ++i) {
        if (i < path.length() &&
            static_cast<uint8_t>(path[i]) < 0x20) {
            return false;
        }
        if (i == path.length() || path[i] == '/') {
            const size_t length = i - segmentStart;
            if (length == 0 ||
                (length == 1 && path[segmentStart] == '.') ||
                (length == 2 && path[segmentStart] == '.' &&
                    path[segmentStart + 1] == '.')) {
                return false;
            }
            segmentStart = i + 1;
        }
    }
    return true;
}

String artifactDestination(
    JsonVariantConst manifest,
    JsonObjectConst definition,
    const String& key
) {
    String path;
    if (key == "firmware") {
        getString(manifest["imagefile"], path);
    } else if (key == "icon") {
        getString(manifest["icon"], path);
    }

    JsonObjectConst paths = manifest["paths"].as<JsonObjectConst>();
    if (path.isEmpty() && !paths.isNull()) {
        getString(paths[key.c_str()], path);
    }
    if (path.isEmpty()) {
        getString(definition["path"], path);
    }
    if (path.isEmpty()) {
        getString(definition["destination"], path);
    }
    if (path.isEmpty()) {
        getString(definition["file"], path);
    }
    return path;
}

bool remoteArtifactId(
    JsonArrayConst remoteArtifacts,
    const String& key,
    uint32_t& artifactId
) {
    for (JsonVariantConst remoteArtifact : remoteArtifacts) {
        String remoteKey;
        uint32_t candidateId = 0;
        if (!getString(remoteArtifact["artifact_key"], remoteKey) ||
            remoteKey != key ||
            !getPositiveUint32(remoteArtifact["id"], candidateId)) {
            continue;
        }
        artifactId = candidateId;
        return true;
    }
    return false;
}

bool prepareRelease(
    JsonVariantConst manifest,
    JsonArrayConst remoteArtifacts,
    const String& expectedId,
    const String& releaseVersion,
    const String& fallbackName,
    AppRelease& app
) {
    Serial.printf(
        "[APP UPDATE] Validating catalog release %s v%s\n",
        expectedId.c_str(), releaseVersion.c_str()
    );
    if (!verifyReleaseManifest(manifest)) {
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: release signature invalid\n",
            expectedId.c_str(), releaseVersion.c_str()
        );
        return false;
    }

    String id;
    String name;
    String version;
    if (!getString(manifest["id"], id) ||
        !getString(manifest["version"], version) ||
        !isValidApplicationId(id) ||
        id != expectedId ||
        version != releaseVersion) {
        Serial.println("Release manifest ID/version does not match the catalog");
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: invalid or mismatched manifest "
            "identity/version\n",
            expectedId.c_str(), releaseVersion.c_str()
        );
        return false;
    }
    uint32_t versionParts[3];
    if (!parseVersion(version, versionParts)) {
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: expected MAJOR.MINOR.PATCH\n",
            id.c_str(), version.c_str()
        );
        return false;
    }
    if (!getString(manifest["name"], name)) {
        name = fallbackName;
    }
    if (name.isEmpty()) {
        name = id;
    }

    JsonObjectConst definitions = manifest["artifacts"].as<JsonObjectConst>();
    if (definitions.isNull() ||
        definitions.size() == 0 ||
        definitions.size() > MAX_ARTIFACTS ||
        remoteArtifacts.size() != definitions.size()) {
        Serial.println("Release has an invalid artifact list");
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: artifact count/list mismatch "
            "(manifest=%u, API=%u)\n",
            id.c_str(),
            version.c_str(),
            static_cast<unsigned>(definitions.size()),
            static_cast<unsigned>(remoteArtifacts.size())
        );
        return false;
    }

    // Menu releases have no image_size, sha256 and imagefile fields, so that older
    // App Update versions and the menu itself do not treat them as an application.
    const bool installToMenu = !manifest["install_to"].isNull();
    if (installToMenu &&
        (manifest["install_to"] != "menu" || definitions.size() != 1)) {
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: unsupported install_to release\n",
            id.c_str(), version.c_str()
        );
        return false;
    }

    std::vector<ArtifactDownload> artifacts;
    artifacts.reserve(definitions.size());
    bool hasFirmware = false;
    std::vector<String> uniquePaths;
    uniquePaths.reserve(definitions.size());

    for (JsonPairConst pair : definitions) {
        const String key = pair.key().c_str();
        JsonObjectConst definition = pair.value().as<JsonObjectConst>();
        String filename;
        String sha256;
        if (key.isEmpty() || definition.isNull() ||
            !getString(definition["file"], filename) ||
            !getString(definition["sha256"], sha256)) {
            Serial.println("Release artifact metadata is incomplete");
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: incomplete artifact metadata "
                "for key '%s'\n",
                id.c_str(), version.c_str(), key.c_str()
            );
            return false;
        }

        const JsonVariantConst sizeValue = definition["size"];
        if (!sizeValue.is<uint32_t>()) {
            Serial.println("Release artifact size is invalid");
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: invalid size for artifact '%s'\n",
                id.c_str(), version.c_str(), key.c_str()
            );
            return false;
        }
        const uint32_t size = sizeValue.as<uint32_t>();
        if (size == 0 || size > MAX_ARTIFACT_BYTES) {
            Serial.println("Release artifact size is outside the allowed range");
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: artifact '%s' size %lu "
                "outside allowed range\n",
                id.c_str(), version.c_str(), key.c_str(),
                static_cast<unsigned long>(size)
            );
            return false;
        }

        uint8_t expectedDigest[32];
        if (!parseSha256(sha256, expectedDigest)) {
            Serial.printf("Release artifact has an invalid SHA256: %s\n",
                key.c_str());
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: invalid 64-digit SHA256 for "
                "artifact '%s'\n",
                id.c_str(), version.c_str(), key.c_str()
            );
            return false;
        }

        uint32_t artifactId = 0;
        if (!remoteArtifactId(remoteArtifacts, key, artifactId)) {
            Serial.printf("No download endpoint found for artifact %s\n",
                key.c_str());
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: API has no artifact ID for '%s'\n",
                id.c_str(), version.c_str(), key.c_str()
            );
            return false;
        }

        String relativePath = artifactDestination(manifest, definition, key);
        if (!validateRelativePath(relativePath)) {
            Serial.printf("Release artifact has an unsafe path: %s\n",
                key.c_str());
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: unsafe destination '%s'\n",
                id.c_str(), version.c_str(), relativePath.c_str()
            );
            return false;
        }
        String lowerPath = relativePath;
        lowerPath.toLowerCase();
        for (const String& existingPath : uniquePaths) {
            if (existingPath == lowerPath) {
                Serial.println("Release contains duplicate artifact paths");
                Serial.printf(
                    "[APP UPDATE] EXCLUDED %s v%s: duplicate destination '%s'\n",
                    id.c_str(), version.c_str(), relativePath.c_str()
                );
                return false;
            }
        }
        uniquePaths.push_back(lowerPath);

        ArtifactDownload artifact = {};
        artifact.key = key;
        artifact.relativePath = relativePath;
        artifact.sha256 = sha256;
        artifact.size = size;
        artifact.artifactId = artifactId;

        if (key == "firmware") {
            String signature;
            if (!getString(definition["signature"], signature) ||
                !verifyDigestSignature(signature, expectedDigest)) {
                Serial.println("Firmware digest signature verification failed");
                Serial.printf(
                    "[APP UPDATE] EXCLUDED %s v%s: firmware SHA/signature "
                    "verification failed\n",
                    id.c_str(), version.c_str()
                );
                return false;
            }
            artifact.signature = signature;
            hasFirmware = true;

            uint8_t legacySha[32];
            String manifestSha;
            const JsonVariantConst manifestSize = manifest["image_size"];
            if (!installToMenu &&
                (!getString(manifest["sha256"], manifestSha) ||
                !parseSha256(manifestSha, legacySha) ||
                memcmp(expectedDigest, legacySha, sizeof(legacySha)) != 0 ||
                !manifestSize.is<uint32_t>() ||
                manifestSize.as<uint32_t>() != size)) {
                Serial.println("Legacy firmware metadata does not match the signed artifact");
                Serial.printf(
                    "[APP UPDATE] EXCLUDED %s v%s: legacy image_size/SHA256 "
                    "does not match the firmware artifact\n",
                    id.c_str(), version.c_str()
                );
                return false;
            }
        }
        artifacts.push_back(artifact);
    }

    if (!hasFirmware) {
        Serial.println("Release does not contain a signed firmware artifact");
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: no firmware artifact\n",
            id.c_str(), version.c_str()
        );
        return false;
    }

    const String manifestPath = "/" + id + ".json";
    for (const ArtifactDownload& artifact : artifacts) {
        if (("/" + artifact.relativePath) == manifestPath) {
            Serial.println("Artifact path conflicts with its root manifest");
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: artifact conflicts with root "
                "manifest path\n",
                id.c_str(), version.c_str()
            );
            return false;
        }
    }
    std::vector<String> reservedPaths;
    reservedPaths.reserve(artifacts.size() * 2 + 2);
    auto reservePath = [&reservedPaths](String path) {
        path.toLowerCase();
        for (const String& reserved : reservedPaths) {
            if (reserved == path) {
                return false;
            }
        }
        reservedPaths.push_back(path);
        return true;
    };
    for (const ArtifactDownload& artifact : artifacts) {
        if (!reservePath(artifact.relativePath) ||
            !reservePath(artifact.relativePath + ".part")) {
            Serial.println("Release artifact paths collide on the SD card");
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: final/temporary paths collide\n",
                id.c_str(), version.c_str()
            );
            return false;
        }
    }
    if (!reservePath(id + ".json") ||
        !reservePath(id + ".json.part")) {
        Serial.println("Release paths collide with the root manifest");
        Serial.printf(
            "[APP UPDATE] EXCLUDED %s v%s: path collides with root manifest\n",
            id.c_str(), version.c_str()
        );
        return false;
    }
    app.id = id;
    app.name = name;
    app.version = version;
    app.installToMenu = installToMenu;
    app.artifacts.swap(artifacts);
    Serial.printf(
        "[APP UPDATE] ACCEPTED %s v%s (%u artifact(s))\n",
        id.c_str(), version.c_str(),
        static_cast<unsigned>(app.artifacts.size())
    );
    return true;
}

bool readInstalledApps() {
    installedApps.clear();
    SdBusScope sdBus;
    if (!sdBus.ready()) {
        return false;
    }

    File root = SD.open("/");
    if (!root || !root.isDirectory()) {
        Serial.println("SD: Could not open root directory");
        if (root) {
            root.close();
        }
        return false;
    }

    File entry = root.openNextFile();
    while (entry) {
        if (!entry.isDirectory()) {
            String filename = entry.name();
            filename.toLowerCase();
            if (filename.endsWith(".json")) {
                JsonDocument manifest;
                const DeserializationError error = deserializeJson(manifest, entry);
                if (!error) {
                    String id;
                    String version;
                    uint32_t parts[3];
                    if (getString(manifest["id"], id) &&
                        getString(manifest["version"], version) &&
                        isValidApplicationId(id) &&
                        parseVersion(version, parts)) {
                        bool found = false;
                        for (InstalledApp& installed : installedApps) {
                            if (installed.id == id) {
                                found = true;
                                if (compareVersions(version, installed.version) > 0) {
                                    installed.version = version;
                                }
                                break;
                            }
                        }
                        if (!found) {
                            InstalledApp installed = {id, version};
                            installedApps.push_back(installed);
                        }
                        Serial.printf(
                            "[APP UPDATE] SD manifest: installed %s v%s\n",
                            id.c_str(), version.c_str()
                        );
                    } else {
                        Serial.printf(
                            "[APP UPDATE] SD manifest EXCLUDED: %s has missing "
                            "or invalid id/version\n",
                            entry.name()
                        );
                    }
                } else {
                    Serial.printf(
                        "[APP UPDATE] SD manifest EXCLUDED: %s (%s)\n",
                        entry.name(), error.c_str()
                    );
                }
            }
        }
        entry.close();
        entry = root.openNextFile();
    }
    root.close();
    Serial.printf("Found %u installed app manifest(s)\n",
        static_cast<unsigned>(installedApps.size()));
    return true;
}

bool loadReleaseDetails(
    const String& appId,
    const String& fallbackName,
    AppRelease& latest
) try {
    JsonDocument response;
    if (!fetchJson(
            String("https://kangry.com/cyd-apps/index.php?action=app&id=") +
                appId + "&limit=1&compact=1&api=" + UPDATER_API,
            response)) {
        return false;
    }

    JsonArray releases = response["releases"].as<JsonArray>();
    if (releases.isNull()) {
        Serial.printf(
            "[APP UPDATE] EXCLUDED app %s: app response has no releases array\n",
            appId.c_str()
        );
        return false;
    }
    Serial.printf(
        "[APP UPDATE] App %s returned %u release(s)\n",
        appId.c_str(), static_cast<unsigned>(releases.size())
    );

    bool foundValidRelease = false;
    for (JsonVariant release : releases) {
        String releaseVersion;
        String manifestJson;
        if (!getString(release["version"], releaseVersion) ||
            !getString(release["manifest_json"], manifestJson)) {
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s: release record missing version or "
                "manifest_json\n",
                appId.c_str()
            );
            continue;
        }

        release.remove("manifest_json"); // frees the memory of the first copy

        JsonDocument manifest;
        const DeserializationError error = deserializeJson(manifest, manifestJson);
        if (error) {
            Serial.printf(
                "[APP UPDATE] EXCLUDED %s v%s: manifest JSON parse failed: %s\n",
                appId.c_str(), releaseVersion.c_str(), error.c_str()
            );
            continue;
        }

        AppRelease candidate = {};
        if (!prepareRelease(
                manifest.as<JsonVariantConst>(),
                release["artifacts"].as<JsonArrayConst>(),
                appId,
                releaseVersion,
                fallbackName,
                candidate)) {
            Serial.printf(
                "[APP UPDATE] Release %s v%s rejected; see preceding reason\n",
                appId.c_str(), releaseVersion.c_str()
            );
            continue;
        }
        candidate.manifestJson = std::move(manifestJson);

        if (!foundValidRelease ||
            compareVersions(candidate.version, latest.version) > 0) {
            latest = std::move(candidate);
            foundValidRelease = true;
            Serial.printf(
                "[APP UPDATE] Selected latest valid release %s v%s\n",
                latest.id.c_str(), latest.version.c_str()
            );
        }
    }
    if (!foundValidRelease) {
        Serial.printf(
            "[APP UPDATE] EXCLUDED app %s: no valid signed releases\n",
            appId.c_str()
        );
    }
    return foundValidRelease;
} catch (const std::bad_alloc&) {
    // Without this, one app that is too large would crash App Update at startup
    // and make it impossible to install a newer App Update.
    Serial.printf(
        "[APP UPDATE] EXCLUDED app %s: not enough memory\n", appId.c_str()
    );
    return false;
}

// After a crash the ESP32 restarts App Update. Then only App Update itself is
// listed, so that a newer version can always be installed.
bool isSafeMode() {
    switch (esp_reset_reason()) {
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
            return true;
        default:
            return false;
    }
}

// One request for all apps. Their files and signatures are not loaded here, because
// a secure connection for every app takes a long time.
bool loadAvailableApps() {
    availableApps.clear();
    JsonDocument catalog;
    if (!fetchJson(String(CATALOG_URL) + "&api=" + UPDATER_API, catalog)) {
        return false;
    }
    JsonArrayConst applications =
        catalog["applications"].as<JsonArrayConst>();
    if (applications.isNull()) {
        Serial.println(
            "[APP UPDATE] Catalog response is missing applications array"
        );
        return false;
    }
    Serial.printf(
        "[APP UPDATE] Catalog returned %u application(s)\n",
        static_cast<unsigned>(applications.size())
    );
    if (applications.size() > MAX_APPS) {
        Serial.printf("Catalog contains more than %u apps; extras ignored\n",
            static_cast<unsigned>(MAX_APPS));
    }

    for (JsonVariantConst application : applications) {
        if (availableApps.size() >= MAX_APPS) {
            break;
        }
        String appId;
        String appName;
        if (!getString(application["app_key"], appId) ||
            !isValidApplicationId(appId)) {
            Serial.println(
                "[APP UPDATE] EXCLUDED catalog entry: missing/invalid app_key"
            );
            continue;
        }
        if (isSafeMode() && appId != CYD_APP_ID) {
            continue;
        }
        getString(application["name"], appName);

        AppRelease release = {};
        uint32_t versionParts[3];
        if (!getString(application["version"], release.version) ||
            !parseVersion(release.version, versionParts)) {
            Serial.printf("[APP UPDATE] EXCLUDED app %s: missing/invalid version\n",
                appId.c_str());
            continue;
        }
        release.id = appId;
        release.name = appName.isEmpty() ? appId : appName;

        for (const InstalledApp& installed : installedApps) {
            if (installed.id == release.id) {
                release.installed = true;
                release.installedVersion = installed.version;
                break;
            }
        }
        availableApps.push_back(release);
        Serial.printf("[APP UPDATE] Listed release: %s v%s\n",
            release.id.c_str(), release.version.c_str());
    }

    std::sort(
        availableApps.begin(),
        availableApps.end(),
        [](const AppRelease& left, const AppRelease& right) {
            return left.name.compareTo(right.name) < 0;
        }
    );
    return true;
}

// True until App Update itself is on the SD card. A new device starts with only the
// copy in the app partition, which is lost as soon as the menu installs another app.
bool isUpdaterMissingOnSd() {
    for (const AppRelease& app : availableApps) {
        if (app.id == CYD_APP_ID) {
            return !app.installed;
        }
    }
    return false;
}

void rebuildVisibleApps() {
    visibleApps.clear();
    const bool onlyUpdater = isUpdaterMissingOnSd();
    size_t installedCount = 0;
    size_t updatedCount = 0;
    size_t newCount = 0;
    for (size_t i = 0; i < availableApps.size(); ++i) {
        const AppRelease& app = availableApps[i];
        if (onlyUpdater && app.id != CYD_APP_ID) {
            continue;
        }
        if (app.installed) {
            ++installedCount;
            if (compareVersions(app.version, app.installedVersion) > 0) {
                ++updatedCount;
            }
        } else {
            ++newCount;
        }
        if (currentFilter == FILTER_UPDATED) {
            if (!app.installed ||
                compareVersions(app.version, app.installedVersion) <= 0) {
                Serial.printf(
                    "[APP UPDATE] Filter UPDATED excluded %s v%s: %s\n",
                    app.id.c_str(), app.version.c_str(),
                    app.installed
                        ? "available version is not newer than SD version"
                        : "no matching root manifest on SD"
                );
                continue;
            }
        } else if (currentFilter == FILTER_NEW && app.installed) {
            Serial.printf(
                "[APP UPDATE] Filter NEW excluded %s: installed v%s\n",
                app.id.c_str(), app.installedVersion.c_str()
            );
            continue;
        }
        visibleApps.push_back(i);
    }
    const int pageCount = visibleApps.empty()
        ? 1
        : static_cast<int>((visibleApps.size() + ROW_COUNT - 1) / ROW_COUNT);
    if (currentPage >= pageCount) {
        currentPage = pageCount - 1;
    }
    Serial.printf(
        "[APP UPDATE] Filter %s: %u visible; catalog=%u, installed=%u, "
        "updated=%u, new=%u\n",
        currentFilter == FILTER_UPDATED
            ? "UPDATED"
            : currentFilter == FILTER_NEW ? "NEW" : "ALL",
        static_cast<unsigned>(visibleApps.size()),
        static_cast<unsigned>(availableApps.size()),
        static_cast<unsigned>(installedCount),
        static_cast<unsigned>(updatedCount),
        static_cast<unsigned>(newCount)
    );
}

void drawFittedText(
    const String& text,
    int x,
    int y,
    int width,
    uint8_t textSize,
    uint16_t color
) {
    const size_t maxCharacters = static_cast<size_t>(width / (6 * textSize));
    tft.setTextSize(textSize);
    tft.setTextColor(color);
    tft.setCursor(x, y);
    if (text.length() <= maxCharacters) {
        tft.print(text);
        return;
    }
    if (maxCharacters <= 3) {
        tft.print(text.substring(0, maxCharacters));
        return;
    }
    tft.print(text.substring(0, maxCharacters - 3));
    tft.print("...");
}

void drawButton(
    const char* label,
    int x,
    int y,
    int width,
    int height,
    uint16_t color,
    uint8_t textSize = 1
) {
    tft.fillRoundRect(x, y, width, height, 4, color);
    tft.drawRoundRect(x, y, width, height, 4, ILI9341_WHITE);
    const int textWidth = static_cast<int>(strlen(label)) * 6 * textSize;
    tft.setTextSize(textSize);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(x + (width - textWidth) / 2, y + (height - 8 * textSize) / 2);
    tft.print(label);
}

void drawAppRow(size_t row, size_t visibleIndex) {
    const size_t appIndex = visibleApps[visibleIndex];
    const AppRelease& app = availableApps[appIndex];
    const int y = LIST_TOP + static_cast<int>(row) * ROW_HEIGHT;

    tft.fillRoundRect(4, y, 312, ROW_HEIGHT - 3, 4, ILI9341_DARKGREY);
    tft.drawRoundRect(4, y, 312, ROW_HEIGHT - 3, 4, ILI9341_DARKCYAN);

    drawFittedText(app.name, 9, y + 5, 235, 1, ILI9341_WHITE);

    String details;
    if (app.installed) {
        details = "Current v" + app.installedVersion + "  New v" + app.version;
    } else {
        details = "Not installed  Available v" + app.version;
    }
    drawFittedText(details, 9, y + 23, 235, 1, ILI9341_CYAN);
    drawButton("GET", DOWNLOAD_X, y + 10, DOWNLOAD_WIDTH, 23, ILI9341_BLUE);
}

// Shows the status in up to two lines, left of the RESTART button.
void drawStatusMessage() {
    const int width = RESTART_X - 14;
    const int maxCharacters = width / 6;
    String first = statusMessage;
    String second;
    if (static_cast<int>(first.length()) > maxCharacters) {
        int split = maxCharacters;
        while (split > 0 && first[split] != ' ') {
            --split;
        }
        if (split > 0) {
            second = first.substring(split + 1);
            first = first.substring(0, split);
        }
    }
    drawFittedText(first, 8, NAV_TOP + (second.isEmpty() ? 7 : 2), width, 1,
        ILI9341_YELLOW);
    drawFittedText(second, 8, NAV_TOP + 13, width, 1, ILI9341_YELLOW);
}

void drawScreen() {
    rebuildVisibleApps();
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_CYAN);
    tft.setCursor(4, 4);
    tft.print("APP UPDATE");

    drawButton(
        "UPDATED", 4, FILTER_TOP, 100, FILTER_HEIGHT,
        currentFilter == FILTER_UPDATED ? ILI9341_DARKGREEN : ILI9341_DARKGREY
    );
    drawButton(
        "NEW", 110, FILTER_TOP, 100, FILTER_HEIGHT,
        currentFilter == FILTER_NEW ? ILI9341_DARKGREEN : ILI9341_DARKGREY
    );
    drawButton(
        "ALL", 216, FILTER_TOP, 100, FILTER_HEIGHT,
        currentFilter == FILTER_ALL ? ILI9341_DARKGREEN : ILI9341_DARKGREY
    );

    tft.drawFastHLine(4, 57, 312, ILI9341_DARKGREY);
    tft.fillRect(4, LIST_TOP, 312, ROW_COUNT * ROW_HEIGHT, ILI9341_BLACK);
    const size_t firstIndex = static_cast<size_t>(currentPage) * ROW_COUNT;
    for (size_t row = 0; row < ROW_COUNT; ++row) {
        const size_t index = firstIndex + row;
        if (index >= visibleApps.size()) {
            break;
        }
        drawAppRow(row, index);
    }

    tft.fillRect(4, FOOTER_TOP, 312, 8, ILI9341_BLACK);
    String summary;
    if (visibleApps.empty()) {
        summary = currentFilter == FILTER_UPDATED
            ? "No updates available"
            : currentFilter == FILTER_NEW
                ? "No new applications"
                : "No applications";
    } else {
        summary = String(visibleApps.size()) + " application(s)";
    }
    drawFittedText(summary, 8, FOOTER_TOP, 190, 1, ILI9341_WHITE);

    const int pageCount = visibleApps.empty()
        ? 1
        : static_cast<int>((visibleApps.size() + ROW_COUNT - 1) / ROW_COUNT);
    if (pageCount > 1) {
        drawButton("PREV", 4, NAV_TOP, 58, 22, ILI9341_BLUE);
        char pageText[32];
        snprintf(pageText, sizeof(pageText), "%d / %d", currentPage + 1, pageCount);
        drawFittedText(pageText, 72, NAV_TOP + 7, 46, 1, ILI9341_WHITE);
        drawButton("NEXT", NEXT_X, NAV_TOP, NEXT_WIDTH, NAV_HEIGHT, ILI9341_BLUE);
    } else {
        drawStatusMessage();
    }
    drawButton("RESTART", RESTART_X, NAV_TOP, RESTART_WIDTH, NAV_HEIGHT,
        ILI9341_MAROON);
}

bool ensureParentDirectories(const String& relativePath) {
    for (size_t i = 0; i < relativePath.length(); ++i) {
        if (relativePath[i] != '/') {
            continue;
        }
        const String directory =
            "/" + relativePath.substring(0, i);
        if (!SD.exists(directory.c_str()) &&
            !SD.mkdir(directory.c_str())) {
            Serial.printf("SD: Could not create directory %s\n",
                directory.c_str());
            return false;
        }
    }
    return true;
}

String absolutePath(const String& relativePath) {
    return "/" + relativePath;
}

String temporaryPath(const String& relativePath) {
    return absolutePath(relativePath) + ".part";
}

bool removeSdFile(const String& path) {
    SdBusScope sdBus;
    return sdBus.ready() && (!SD.exists(path.c_str()) || SD.remove(path.c_str()));
}

bool removeTemporaryFiles(const AppRelease& app, const String& manifestTemp) {
    bool success = true;
    for (const ArtifactDownload& artifact : app.artifacts) {
        if (!removeSdFile(temporaryPath(artifact.relativePath))) {
            success = false;
        }
    }
    if (!manifestTemp.isEmpty() && !removeSdFile(manifestTemp)) {
        success = false;
    }
    return success;
}

bool writeManifestTemporary(
    const String& relativePath,
    const String& contents
) {
    const String path = temporaryPath(relativePath);
    SdBusScope sdBus;
    if (!sdBus.ready() ||
        !ensureParentDirectories(relativePath)) {
        return false;
    }
    if (SD.exists(path.c_str()) && !SD.remove(path.c_str())) {
        return false;
    }
    File output = SD.open(path.c_str(), FILE_WRITE);
    if (!output) {
        Serial.printf("SD: Could not create %s\n", path.c_str());
        return false;
    }
    const size_t written = output.write(
        reinterpret_cast<const uint8_t*>(contents.c_str()),
        contents.length()
    );
    output.flush();
    output.close();
    return written == contents.length();
}

bool downloadArtifact(const ArtifactDownload& artifact, String& failure) {
    const String url =
        String("https://kangry.com/cyd-apps/index.php?action=download&artifact_id=") +
        artifact.artifactId;
    WiFiClient plainClient;
    NetworkClientSecure secureClient;
    HTTPClient http;
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!ensureClockSynchronized()) {
        failure = "Could not synchronize clock for HTTPS.";
        return false;
    }
    secureClient.useBuiltinCACertBundle();
    if (!http.begin(secureClient, url)) {
        failure = "Could not start artifact download.";
        return false;
    }

    const int status = http.GET();
    if (status != HTTP_CODE_OK) {
        failure = "Artifact download failed (HTTP " + String(status) + ").";
        http.end();
        return false;
    }
    const int contentLength = http.getSize();
    if (contentLength >= 0 &&
        static_cast<uint32_t>(contentLength) != artifact.size) {
        failure = "Server size does not match the signed manifest.";
        http.end();
        return false;
    }

    const String tempPath = temporaryPath(artifact.relativePath);
    SdBusScope sdBus;
    if (!sdBus.ready() ||
        !ensureParentDirectories(artifact.relativePath)) {
        failure = "Could not prepare the SD card destination.";
        http.end();
        return false;
    }
    if (SD.exists(tempPath.c_str()) && !SD.remove(tempPath.c_str())) {
        failure = "Could not remove a previous partial download.";
        http.end();
        return false;
    }

    File output = SD.open(tempPath.c_str(), FILE_WRITE);
    if (!output) {
        failure = "Could not create a temporary SD card file.";
        http.end();
        return false;
    }

    HashingFileSink sink(output);
    const int transferResult = http.writeToStream(&sink);
    output.flush();
    output.close();
    http.end();

    uint8_t actualDigest[32];
    const bool hashFinished = sink.finish(actualDigest);
    if (transferResult < 0 || !hashFinished ||
        sink.bytesWritten() != artifact.size) {
        failure = "Download was incomplete; partial file removed.";
        removeSdFile(tempPath);
        return false;
    }

    uint8_t expectedDigest[32];
    if (!parseSha256(artifact.sha256, expectedDigest) ||
        memcmp(actualDigest, expectedDigest, sizeof(actualDigest)) != 0) {
        failure = "SHA256 mismatch; downloaded file removed.";
        Serial.printf("SHA256 mismatch for %s; deleting partial file\n",
            artifact.relativePath.c_str());
        removeSdFile(tempPath);
        return false;
    }
    return true;
}

// True if the SD card already holds exactly this version of a file.
bool isArtifactInstalled(const ArtifactDownload& artifact) {
    uint8_t expectedDigest[32];
    if (!parseSha256(artifact.sha256, expectedDigest)) {
        return false;
    }
    SdBusScope sdBus;
    const String path = absolutePath(artifact.relativePath);
    if (!sdBus.ready() || !SD.exists(path.c_str())) {
        return false;
    }
    File file = SD.open(path.c_str(), FILE_READ);
    if (!file || file.isDirectory() || file.size() != artifact.size) {
        if (file) {
            file.close();
        }
        return false;
    }

    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool valid = mbedtls_sha256_starts(&hash, 0) == 0;
    uint8_t buffer[1024];
    uint32_t remaining = artifact.size;
    while (valid && remaining > 0) {
        const size_t wanted =
            remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        const size_t received = file.read(buffer, wanted);
        valid = received == wanted &&
                mbedtls_sha256_update(&hash, buffer, received) == 0;
        remaining -= wanted;
    }
    file.close();
    uint8_t actualDigest[32];
    valid = valid && mbedtls_sha256_finish(&hash, actualDigest) == 0 &&
            memcmp(actualDigest, expectedDigest, sizeof(actualDigest)) == 0;
    mbedtls_sha256_free(&hash);
    return valid;
}

bool replaceSdFile(const String& tempPath, const String& destinationPath) {
    SdBusScope sdBus;
    if (!sdBus.ready()) {
        return false;
    }
    if (SD.exists(destinationPath.c_str()) &&
        !SD.remove(destinationPath.c_str())) {
        Serial.printf("SD: Could not replace %s\n", destinationPath.c_str());
        return false;
    }
    if (!SD.rename(tempPath.c_str(), destinationPath.c_str())) {
        Serial.printf("SD: Could not rename %s to %s\n",
            tempPath.c_str(), destinationPath.c_str());
        return false;
    }
    return true;
}

// The partition of the menu, or null if this device has none or runs from it.
const esp_partition_t* menuPartition() {
    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr
    );
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (partition == nullptr || running == nullptr ||
        partition->address == running->address) {
        return nullptr;
    }
    return partition;
}

// True if the menu partition holds exactly this version of the menu.
bool isMenuInstalled(const ArtifactDownload& artifact) {
    const esp_partition_t* partition = menuPartition();
    uint8_t expectedDigest[32];
    if (partition == nullptr || artifact.size > partition->size ||
        !parseSha256(artifact.sha256, expectedDigest)) {
        return false;
    }
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool valid = mbedtls_sha256_starts(&hash, 0) == 0;
    uint8_t buffer[1024];
    for (uint32_t offset = 0; valid && offset < artifact.size;) {
        const uint32_t remaining = artifact.size - offset;
        const size_t length =
            remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        valid = esp_partition_read(partition, offset, buffer, length) == ESP_OK &&
                mbedtls_sha256_update(&hash, buffer, length) == 0;
        offset += length;
    }
    uint8_t actualDigest[32];
    valid = valid && mbedtls_sha256_finish(&hash, actualDigest) == 0 &&
            memcmp(actualDigest, expectedDigest, sizeof(actualDigest)) == 0;
    mbedtls_sha256_free(&hash);
    return valid;
}

// Copies a downloaded and verified file to the menu partition.
bool writeMenuPartition(const String& path, const ArtifactDownload& artifact) {
    const esp_partition_t* partition = menuPartition();
    SdBusScope sdBus;
    if (partition == nullptr || artifact.size > partition->size ||
        !sdBus.ready()) {
        return false;
    }
    File file = SD.open(path.c_str(), FILE_READ);
    if (!file || file.size() != artifact.size) {
        if (file) {
            file.close();
        }
        return false;
    }
    const uint32_t sectorSize = 4096;
    uint8_t buffer[1024]; // sectorSize is a multiple of this
    bool valid = true;
    for (uint32_t offset = 0; valid && offset < artifact.size;) {
        const uint32_t remaining = artifact.size - offset;
        const size_t length =
            remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        valid = file.read(buffer, length) == length &&
                (offset % sectorSize != 0 ||
                    esp_partition_erase_range(
                        partition, offset, sectorSize) == ESP_OK) &&
                esp_partition_write(partition, offset, buffer, length) == ESP_OK;
        offset += length;
    }
    file.close();
    return valid;
}

bool installMenu(const ArtifactDownload& artifact) {
    const String path = temporaryPath(artifact.relativePath);
    for (int attempt = 1; attempt <= 3; ++attempt) {
        Serial.printf("[APP UPDATE] Writing the menu partition, attempt %d\n", attempt);
        if (writeMenuPartition(path, artifact) && isMenuInstalled(artifact)) {
            removeSdFile(path);
            return true;
        }
    }
    return false;
}

bool installRelease(AppRelease& listedApp) {
    showMessage("Verifying release...", listedApp.name);
    AppRelease app = {};
    // This also verifies the release signature
    if (!loadReleaseDetails(listedApp.id, listedApp.name, app)) {
        showError("Release unavailable",
            "Could not load or verify the release.");
        return false;
    }
    // The listed version was not verified. Do not install an older release instead.
    if (compareVersions(app.version, listedApp.version) < 0) {
        showError("Release unavailable",
            "The website offers an older version than listed.");
        return false;
    }

    uint32_t totalBytes = 0;
    for (const ArtifactDownload& artifact : app.artifacts) {
        uint8_t digest[32];
        if (!parseSha256(artifact.sha256, digest) ||
            artifact.size == 0 ||
            artifact.size > MAX_ARTIFACT_BYTES ||
            totalBytes > UINT32_MAX - artifact.size) {
            showError("Invalid release", "Artifact SHA256 or size is invalid.");
            return false;
        }
        totalBytes += artifact.size;
    }
    if (app.installToMenu) {
        const esp_partition_t* partition = menuPartition();
        if (partition == nullptr || app.artifacts[0].size > partition->size) {
            showError("Cannot install", partition == nullptr
                ? "This device has no menu partition."
                : "The menu is too large for its partition.");
            return false;
        }
    }

    String manifestRelativePath = app.id + ".json";
    const String manifestTemp = temporaryPath(manifestRelativePath);
    removeTemporaryFiles(app, manifestTemp);

    std::vector<const ArtifactDownload*> changedArtifacts;
    for (size_t i = 0; i < app.artifacts.size(); ++i) {
        char title[48];
        snprintf(
            title, sizeof(title), "Checking %u/%u",
            static_cast<unsigned>(i + 1),
            static_cast<unsigned>(app.artifacts.size())
        );
        showMessage(title, app.artifacts[i].relativePath);
        if (app.installToMenu
                ? !isMenuInstalled(app.artifacts[i])
                : !isArtifactInstalled(app.artifacts[i])) {
            changedArtifacts.push_back(&app.artifacts[i]);
        }
    }
    Serial.printf(
        "[APP UPDATE] %u of %u file(s) need downloading\n",
        static_cast<unsigned>(changedArtifacts.size()),
        static_cast<unsigned>(app.artifacts.size())
    );

    for (size_t i = 0; i < changedArtifacts.size(); ++i) {
        char title[48];
        snprintf(
            title, sizeof(title), "Downloading %u/%u",
            static_cast<unsigned>(i + 1),
            static_cast<unsigned>(changedArtifacts.size())
        );
        showMessage(title, changedArtifacts[i]->relativePath);
        String failure;
        if (!downloadArtifact(*changedArtifacts[i], failure)) {
            removeTemporaryFiles(app, manifestTemp);
            showError("Download failed", failure);
            return false;
        }
    }

    showMessage("Saving manifest...", app.id + ".json");
    if (!writeManifestTemporary(manifestRelativePath, app.manifestJson)) {
        removeTemporaryFiles(app, manifestTemp);
        showError("SD card error", "Could not save the verified manifest.");
        return false;
    }

    for (const ArtifactDownload* artifact : changedArtifacts) {
        if (app.installToMenu) {
            showMessage("Installing menu...", "Do not turn off the device.");
            if (!installMenu(*artifact)) {
                // The old menu is damaged now, but App Update still starts.
                removeTemporaryFiles(app, manifestTemp);
                showError("Menu not installed",
                    "Do not return to the menu. Tap GET to try again.");
                delay(5000);
                return false;
            }
            continue;
        }
        if (!replaceSdFile(
                temporaryPath(artifact->relativePath),
                absolutePath(artifact->relativePath))) {
            removeTemporaryFiles(app, manifestTemp);
            showError("SD card error", "Could not replace an application file.");
            return false;
        }
    }
    if (!replaceSdFile(manifestTemp, absolutePath(manifestRelativePath))) {
        showError("SD card error", "Could not save the root application manifest.");
        return false;
    }

    bool found = false;
    for (InstalledApp& installed : installedApps) {
        if (installed.id == app.id) {
            installed.version = app.version;
            found = true;
            break;
        }
    }
    if (!found) {
        InstalledApp installed = {app.id, app.version};
        installedApps.push_back(installed);
    }
    listedApp.version = app.version;
    listedApp.installed = true;
    listedApp.installedVersion = app.version;
    statusMessage = app.name + " installed successfully.";
    Serial.printf("Installed %s v%s to SD card\n",
        app.id.c_str(), app.version.c_str());
    return true;
}

void drawStatusScreen(const String& message) {
    showMessage("App Update", message);
}

void handleTouch(int x, int y) {
    if (y >= FILTER_TOP && y < FILTER_TOP + FILTER_HEIGHT) {
        const AppFilter selected = x < 108
            ? FILTER_UPDATED
            : x < 214
                ? FILTER_NEW
                : FILTER_ALL;
        if (currentFilter != selected) {
            currentFilter = selected;
            currentPage = 0;
            drawScreen();
        }
        return;
    }

    if (y >= LIST_TOP && y < LIST_TOP + ROW_COUNT * ROW_HEIGHT) {
        const size_t row = static_cast<size_t>((y - LIST_TOP) / ROW_HEIGHT);
        const size_t index = static_cast<size_t>(currentPage) * ROW_COUNT + row;
        if (index >= visibleApps.size()) {
            return;
        }
        if (x >= DOWNLOAD_X) {
            AppRelease& app = availableApps[visibleApps[index]];
            if (installRelease(app)) {
                drawScreen();
            } else {
                delay(1200);
                drawScreen();
            }
        }
        return;
    }

    if (y >= NAV_TOP && y < NAV_TOP + NAV_HEIGHT) {
        if (x >= RESTART_X && x < RESTART_X + RESTART_WIDTH) {
            cydReturnToMenu(); // restarts the device
            return;
        }
        const int pageCount = visibleApps.empty()
            ? 1
            : static_cast<int>((visibleApps.size() + ROW_COUNT - 1) / ROW_COUNT);
        if (x < 70 && currentPage > 0) {
            --currentPage;
            drawScreen();
        } else if (x >= NEXT_X && x < NEXT_X + NEXT_WIDTH + 8 &&
                   currentPage + 1 < pageCount) {
            ++currentPage;
            drawScreen();
        }
    }
}

// Wi-Fi setup, shown when no saved network works. The scan list, password page and
// storage are copied from wifi-login.cpp, so that a new device needs only App Update.

struct WifiNetwork {
    String ssid;
    int rssi;
    wifi_auth_mode_t security;
};

const size_t WIFI_ROWS = 7;
const int WIFI_LIST_TOP = 50;
const int WIFI_ROW_HEIGHT = 23;
const int WIFI_BACK_X = 250;
const uint32_t WIFI_RESCAN_MS = 30000;
const uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;

bool readTouch(int& x, int& y) {
    if (!ts.touched()) {
        return false;
    }
    const TS_Point point = ts.getPoint();
    x = constrain(map(point.x, 200, 3800, 0, 319), 0, 319);
    y = constrain(map(point.y, 200, 3800, 0, 239), 0, 239);
    return true;
}

// Otherwise the same touch would also press something on the next page.
void waitForTouchRelease() {
    while (ts.touched()) {
        delay(10);
    }
    delay(50);
}

// Same format as wifi-login.cpp: [length:1][ssid]['\0'][password]['\0']...
bool savePasswordsToNvs(const std::map<String, String>& saved) {
    std::vector<uint8_t> data;
    for (const auto& entry : saved) {
        data.push_back(static_cast<uint8_t>(entry.first.length()));
        for (size_t i = 0; i < entry.first.length(); ++i) {
            data.push_back(static_cast<uint8_t>(entry.first[i]));
        }
        data.push_back(0);
        for (size_t i = 0; i < entry.second.length(); ++i) {
            data.push_back(static_cast<uint8_t>(entry.second[i]));
        }
        data.push_back(0);
    }

    Preferences preferences;
    if (!preferences.begin("wifi_creds", false)) {
        return false;
    }
    const size_t written = preferences.putBytes("keys", data.data(), data.size());
    preferences.end();
    return written == data.size();
}

bool savePasswordToNvs(const String& ssid, const String& password) {
    std::map<String, String> saved;
    loadSavedPasswords(saved); // keep the other networks
    saved[ssid] = password;
    return savePasswordsToNvs(saved);
}

// WiFi Login imports this file, so the login also works after NVS was erased.
bool appendPasswordToSdCard(const String& ssid, const String& password) {
    SdBusScope sdBus;
    if (!sdBus.ready()) {
        return false;
    }
    File file = SD.open("/wifi-logins.txt", FILE_APPEND);
    if (!file) {
        return false;
    }
    if (file.size() == 0) {
        file.println("ssid\tpassword");
    }
    const String line = ssid + "\t" + password;
    const bool saved = file.println(line) >= line.length();
    file.close();
    return saved;
}

std::vector<WifiNetwork> scanWifiNetworks() {
    showMessage("Scanning Wi-Fi...");
    std::vector<WifiNetwork> networks;
    const int count = WiFi.scanNetworks(false, true); // strongest first
    for (int i = 0; i < count && networks.size() < WIFI_ROWS; ++i) {
        const String ssid = WiFi.SSID(i);
        bool skip = ssid.isEmpty(); // hidden
        for (const WifiNetwork& network : networks) {
            skip = skip || network.ssid == ssid; // more access points, same network
        }
        if (!skip) {
            networks.push_back({ssid, WiFi.RSSI(i), WiFi.encryptionType(i)});
        }
    }
    WiFi.scanDelete();
    return networks;
}

void drawWifiNetworks(const std::vector<WifiNetwork>& networks) {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    tft.fillRect(0, 0, 320, 30, ILI9341_BLUE);
    drawFittedText("Choose Wi-Fi network", 8, 7, 304, 2, ILI9341_WHITE);
    drawFittedText("SSID", 8, 36, 100, 1, ILI9341_YELLOW);
    drawFittedText("SIGNAL", 200, 36, 60, 1, ILI9341_YELLOW);
    drawFittedText("SECURITY", 263, 36, 57, 1, ILI9341_YELLOW);
    for (size_t row = 0; row < networks.size(); ++row) {
        const int y = WIFI_LIST_TOP + static_cast<int>(row) * WIFI_ROW_HEIGHT;
        const WifiNetwork& network = networks[row];
        drawFittedText(network.ssid, 8, y + 3, 186, 2, ILI9341_WHITE);
        drawFittedText(String(signalPercent(network.rssi)) + "%", 200, y + 7, 60, 1,
            network.rssi > -65 ? ILI9341_GREEN
                : network.rssi > -80 ? ILI9341_YELLOW : ILI9341_RED);
        drawFittedText(securityName(network.security), 263, y + 7, 57, 1,
            ILI9341_CYAN);
        tft.drawFastHLine(5, y + WIFI_ROW_HEIGHT - 1, 310, ILI9341_DARKGREY);
    }
    drawFittedText(
        networks.empty() ? "No networks found" : "Tap your network",
        8, NAV_TOP + 7, 220, 1, ILI9341_CYAN
    );
    drawButton("RESCAN", 236, NAV_TOP, 80, 22, ILI9341_BLUE);
}

// Password page with the on-screen keyboard. Returns false for BACK.
bool enterWifiPassword(const String& ssid, String& password) {
    tft.fillScreen(ILI9341_BLACK);
    tft.fillRect(0, 0, 320, 30, ILI9341_BLUE);
    drawFittedText("Login to " + ssid, 8, 7, WIFI_BACK_X - 14, 2, ILI9341_WHITE);
    drawButton("BACK", WIFI_BACK_X, 3, 66, 24, ILI9341_DARKGREY);
    tft.drawRect(8, 38, 304, 24, ILI9341_WHITE);
    drawFittedText("Password:", 12, 46, 60, 1, ILI9341_YELLOW);

    CydKbState keyboard;
    cydKeyboardBegin(tft, ts, keyboard, 0, 66, 320, 174, true);
    size_t shownLength = 0;
    while (true) {
        if (cydKeyboardUpdate(tft, ts, keyboard) == 1) {
            password = cydKeyboardBuffer;
            waitForTouchRelease();
            return true;
        }
        int x = 0;
        int y = 0;
        if (readTouch(x, y) && y < 30 && x >= WIFI_BACK_X) {
            waitForTouchRelease();
            return false;
        }
        const size_t length = strlen(cydKeyboardBuffer);
        if (length != shownLength) {
            shownLength = length;
            tft.fillRect(72, 39, 239, 22, ILI9341_BLACK);
            // Show the end of a long password, where the typing happens
            const size_t shown = 39;
            drawFittedText(
                cydKeyboardBuffer + (length > shown ? length - shown : 0),
                74, 46, 236, 1, ILI9341_WHITE
            );
        }
        delay(20);
    }
}

bool connectToWifi(const String& ssid, const String& password) {
    showMessage("Connecting...", ssid);
    WiFi.begin(ssid.c_str(), password.c_str());
    const uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED &&
           millis() - started < WIFI_CONNECT_TIMEOUT_MS) {
        delay(250);
    }
    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }
    WiFi.disconnect(); // a scan fails while it is still trying to connect
    return false;
}

// Returns once the device is connected.
void setUpWifi() {
    WiFi.disconnect(); // may still be trying a saved network, then a scan fails
    while (true) {
        const std::vector<WifiNetwork> networks = scanWifiNetworks();
        drawWifiNetworks(networks);
        waitForTouchRelease();

        const uint32_t scanned = millis();
        int selected = -1;
        int x = 0;
        int y = 0;
        while (selected < 0 && millis() - scanned < WIFI_RESCAN_MS) {
            if (readTouch(x, y)) {
                if (y >= NAV_TOP && x >= 236) {
                    break; // RESCAN
                }
                const int row = (y - WIFI_LIST_TOP) / WIFI_ROW_HEIGHT;
                if (y >= WIFI_LIST_TOP && row < static_cast<int>(networks.size())) {
                    selected = row;
                }
            }
            delay(20);
        }
        if (selected < 0) {
            continue;
        }
        waitForTouchRelease();

        const WifiNetwork& network = networks[selected];
        String password;
        if (network.security != WIFI_AUTH_OPEN &&
            network.security != WIFI_AUTH_OWE &&
            !enterWifiPassword(network.ssid, password)) {
            continue;
        }
        if (!connectToWifi(network.ssid, password)) {
            showError("Login failed", "Check the password and try again.");
            delay(3000);
            continue;
        }

        const bool savedToNvs = savePasswordToNvs(network.ssid, password);
        const bool savedToSd = appendPasswordToSdCard(network.ssid, password);
        if (!savedToNvs || !savedToSd) {
            showError("Password not saved", !savedToNvs
                ? "Connected, but the device could not store the password."
                : "Connected, but wifi-logins.txt could not be written.");
            delay(3000);
        }
        return;
    }
}

// Backup and sharing of the data that is stored on the device (NVS), see section 7 of
// src/cyd-web-app/README.md. The website keeps a log of the Wi-Fi passwords and game data
// of all devices in the family, and sends back what this device does not have.

// Public, like all of this source. The website only exchanges data with devices that were
// approved there with devices.php.
const char FAMILY_CODE[] = "polo";
const char SYNC_URL[] = "https://kangry.com/cyd-apps/index.php?action=sync";
const char WIFI_NAMESPACE[] = "wifi_creds";
const char SYNC_NAMESPACE[] = "cyd-sync"; // the key of this device
const size_t SYNC_KEY_BYTES = 16;
// Belongs to the menu and the system, not to games
const char* const SYNC_IGNORED_NAMESPACES[] = {
    WIFI_NAMESPACE, SYNC_NAMESPACE, "cyd-menu", "nvs.net80211", "phy", "dhcp_state"
};
// Limits of the website
const size_t SYNC_MAX_RECORDS = 64;
const size_t SYNC_MAX_VALUE_BYTES = 4000;
const size_t SYNC_MAX_TOTAL_BYTES = 12 * 1024;
const size_t SCORE_ENTRY_BYTES = 24; // name[16], uint32 score, uint32 seconds
const size_t SCORE_OFFSET = 16;
// The storage has about 500 entries of 32 bytes. Downloads leave this many free.
const size_t NVS_RESERVED_ENTRIES = 120;
const size_t MAX_WIFI_BYTES = 1000; // all saved passwords together

struct NvsRecord {
    String space; // the namespace
    String key;
    String type;  // "blob", "str", or "u8" to "i64"
    std::vector<uint8_t> value;
};

const struct {
    nvs_type_t type;
    const char* name;
} NVS_TYPES[] = {
    {NVS_TYPE_BLOB, "blob"}, {NVS_TYPE_STR, "str"},
    {NVS_TYPE_U8, "u8"}, {NVS_TYPE_I8, "i8"},
    {NVS_TYPE_U16, "u16"}, {NVS_TYPE_I16, "i16"},
    {NVS_TYPE_U32, "u32"}, {NVS_TYPE_I32, "i32"},
    {NVS_TYPE_U64, "u64"}, {NVS_TYPE_I64, "i64"}
};

template <typename Number>
bool readNvsNumber(nvs_handle_t handle, NvsRecord& record,
    esp_err_t (*get)(nvs_handle_t, const char*, Number*)) {
    Number number = 0;
    if (get(handle, record.key.c_str(), &number) != ESP_OK) {
        return false;
    }
    record.value.resize(sizeof(number));
    memcpy(record.value.data(), &number, sizeof(number));
    return true;
}

template <typename Number>
bool writeNvsNumber(nvs_handle_t handle, const NvsRecord& record,
    esp_err_t (*set)(nvs_handle_t, const char*, Number)) {
    Number number = 0;
    if (record.value.size() != sizeof(number)) {
        return false;
    }
    memcpy(&number, record.value.data(), sizeof(number));
    return set(handle, record.key.c_str(), number) == ESP_OK;
}

bool readNvsValue(nvs_handle_t handle, NvsRecord& record) {
    const char* key = record.key.c_str();
    const String& type = record.type;
    if (type == "blob" || type == "str") {
        const bool isText = type == "str"; // its length includes the final zero
        size_t length = 0;
        if ((isText ? nvs_get_str(handle, key, nullptr, &length)
                    : nvs_get_blob(handle, key, nullptr, &length)) != ESP_OK ||
            length > SYNC_MAX_VALUE_BYTES) {
            return false;
        }
        record.value.resize(length);
        return length == 0 || (isText
            ? nvs_get_str(handle, key,
                reinterpret_cast<char*>(record.value.data()), &length)
            : nvs_get_blob(handle, key, record.value.data(), &length)) == ESP_OK;
    }
    if (type == "u8") return readNvsNumber<uint8_t>(handle, record, nvs_get_u8);
    if (type == "i8") return readNvsNumber<int8_t>(handle, record, nvs_get_i8);
    if (type == "u16") return readNvsNumber<uint16_t>(handle, record, nvs_get_u16);
    if (type == "i16") return readNvsNumber<int16_t>(handle, record, nvs_get_i16);
    if (type == "u32") return readNvsNumber<uint32_t>(handle, record, nvs_get_u32);
    if (type == "i32") return readNvsNumber<int32_t>(handle, record, nvs_get_i32);
    if (type == "u64") return readNvsNumber<uint64_t>(handle, record, nvs_get_u64);
    if (type == "i64") return readNvsNumber<int64_t>(handle, record, nvs_get_i64);
    return false;
}

bool writeNvsValue(nvs_handle_t handle, const NvsRecord& record) {
    const char* key = record.key.c_str();
    const String& type = record.type;
    if (type == "blob") {
        return nvs_set_blob(handle, key, record.value.data(),
            record.value.size()) == ESP_OK;
    }
    if (type == "str") {
        return !record.value.empty() && record.value.back() == 0 &&
            nvs_set_str(handle, key,
                reinterpret_cast<const char*>(record.value.data())) == ESP_OK;
    }
    if (type == "u8") return writeNvsNumber<uint8_t>(handle, record, nvs_set_u8);
    if (type == "i8") return writeNvsNumber<int8_t>(handle, record, nvs_set_i8);
    if (type == "u16") return writeNvsNumber<uint16_t>(handle, record, nvs_set_u16);
    if (type == "i16") return writeNvsNumber<int16_t>(handle, record, nvs_set_i16);
    if (type == "u32") return writeNvsNumber<uint32_t>(handle, record, nvs_set_u32);
    if (type == "i32") return writeNvsNumber<int32_t>(handle, record, nvs_set_i32);
    if (type == "u64") return writeNvsNumber<uint64_t>(handle, record, nvs_set_u64);
    if (type == "i64") return writeNvsNumber<int64_t>(handle, record, nvs_set_i64);
    return false;
}

// True if the storage stays free enough for the games and for Wi-Fi passwords.
bool hasNvsRoom(size_t bytes) {
    nvs_stats_t stats = {};
    return nvs_get_stats(nullptr, &stats) == ESP_OK &&
        stats.available_entries >= bytes / 32 + 4 + NVS_RESERVED_ENTRIES;
}

bool saveNvsRecord(const NvsRecord& record) {
    if (!hasNvsRoom(record.value.size())) {
        Serial.printf("[SYNC] No room for %s/%s\n",
            record.space.c_str(), record.key.c_str());
        return false;
    }
    nvs_handle_t handle;
    if (nvs_open(record.space.c_str(), NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    const bool saved =
        writeNvsValue(handle, record) && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    Serial.printf("[SYNC] %s/%s %s\n", record.space.c_str(), record.key.c_str(),
        saved ? "stored" : "could not be stored");
    return saved;
}

bool isSyncedNamespace(const String& space) {
    for (const char* ignored : SYNC_IGNORED_NAMESPACES) {
        if (space == ignored) {
            return false;
        }
    }
    return true;
}

// Lists the data of the games, without the values.
std::vector<NvsRecord> listNvsRecords() {
    std::vector<NvsRecord> records;
    nvs_iterator_t iterator = nullptr;
    esp_err_t result = nvs_entry_find(
        NVS_DEFAULT_PART_NAME, nullptr, NVS_TYPE_ANY, &iterator);
    while (result == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(iterator, &info);
        if (isSyncedNamespace(info.namespace_name)) {
            for (const auto& type : NVS_TYPES) {
                if (type.type == info.type) {
                    records.push_back(
                        {info.namespace_name, info.key, type.name, {}});
                }
            }
        }
        result = nvs_entry_next(&iterator);
    }
    nvs_release_iterator(iterator);
    return records;
}

NvsRecord* findNvsRecord(std::vector<NvsRecord>& records, const NvsRecord& wanted) {
    for (NvsRecord& record : records) {
        if (record.space == wanted.space && record.key == wanted.key) {
            return &record;
        }
    }
    return nullptr;
}

String encodeBase64(const void* data, size_t length) {
    size_t encodedLength = 0;
    std::vector<unsigned char> encoded((length + 2) / 3 * 4 + 1);
    mbedtls_base64_encode(encoded.data(), encoded.size(), &encodedLength,
        static_cast<const unsigned char*>(data), length);
    return String(reinterpret_cast<const char*>(encoded.data()), encodedLength);
}

bool decodeBase64(JsonVariantConst value, std::vector<uint8_t>& output) {
    const char* text = value.as<const char*>();
    if (text == nullptr) {
        return false;
    }
    const size_t length = strlen(text);
    size_t decodedLength = 0;
    output.resize(length / 4 * 3 + 3);
    if (length > 0 && mbedtls_base64_decode(output.data(), output.size(),
        &decodedLength, reinterpret_cast<const unsigned char*>(text), length) != 0) {
        return false;
    }
    output.resize(decodedLength);
    return true;
}

bool decodeNvsRecord(JsonVariantConst value, NvsRecord& record) {
    return getString(value["namespace"], record.space) &&
        getString(value["key"], record.key) &&
        getString(value["type"], record.type) &&
        record.space.length() < NVS_NS_NAME_MAX_SIZE &&
        record.key.length() < NVS_KEY_NAME_MAX_SIZE &&
        isSyncedNamespace(record.space) &&
        decodeBase64(value["value"], record.value);
}

struct SyncIdentity {
    char device[13];             // the MAC address
    uint8_t key[SYNC_KEY_BYTES]; // random, because a MAC address can be copied
    bool approved;               // at the last contact with the website
};

// Reads who this device is. The key is made the first time.
bool loadSyncIdentity(SyncIdentity& identity) {
    const uint64_t mac = ESP.getEfuseMac(); // first byte lowest
    for (int i = 0; i < 6; ++i) {
        snprintf(identity.device + i * 2, 3, "%02X",
            static_cast<unsigned>(mac >> (8 * i) & 0xFF));
    }
    Preferences preferences;
    if (!preferences.begin(SYNC_NAMESPACE, false)) {
        return false;
    }
    bool ready = preferences.getBytesLength("key") == SYNC_KEY_BYTES &&
        preferences.getBytes("key", identity.key, SYNC_KEY_BYTES) == SYNC_KEY_BYTES;
    identity.approved = ready && preferences.getBool("approved", false);
    if (!ready) {
        esp_fill_random(identity.key, SYNC_KEY_BYTES);
        ready = preferences.putBytes("key", identity.key, SYNC_KEY_BYTES) ==
            SYNC_KEY_BYTES;
    }
    preferences.end();
    return ready;
}

void saveApproval(SyncIdentity& identity, bool approved) {
    if (identity.approved == approved) {
        return;
    }
    identity.approved = approved;
    Preferences preferences;
    if (preferences.begin(SYNC_NAMESPACE, false)) {
        preferences.putBool("approved", approved);
        preferences.end();
    }
}

void addSyncIdentity(JsonDocument& request, const SyncIdentity& identity) {
    request["family"] = FAMILY_CODE;
    request["device"] = identity.device;
    request["key"] = encodeBase64(identity.key, SYNC_KEY_BYTES);
}

// Sends a request, and remembers whether the website approves this device.
bool sendSyncRequest(const String& request, SyncIdentity& identity,
    JsonDocument& response) {
    if (!fetchJson(SYNC_URL, response, &request) || !response["ok"].as<bool>()) {
        return false;
    }
    saveApproval(identity, response["trusted"].as<bool>());
    return true;
}

// Creates the request, and reads the values that it contains into the records.
String createSyncRequest(const SyncIdentity& identity,
    const std::map<String, String>& passwords, std::vector<NvsRecord>& records) {
    JsonDocument request;
    addSyncIdentity(request, identity);
    const String ssid = WiFi.SSID();
    request["ssid"] = encodeBase64(ssid.c_str(), ssid.length());

    JsonArray wifi = request["wifi"].to<JsonArray>();
    for (const auto& entry : passwords) {
        const bool valid = !entry.first.isEmpty() && entry.first.length() <= 32 &&
            entry.second.length() <= 64;
        if (valid && (wifi.size() < SYNC_MAX_RECORDS - 1 || entry.first == ssid)) {
            JsonObject network = wifi.add<JsonObject>();
            network["ssid"] =
                encodeBase64(entry.first.c_str(), entry.first.length());
            network["password"] =
                encodeBase64(entry.second.c_str(), entry.second.length());
        }
    }

    JsonArray data = request["data"].to<JsonArray>();
    size_t total = 0;
    for (NvsRecord& record : records) {
        nvs_handle_t handle;
        if (data.size() >= SYNC_MAX_RECORDS ||
            nvs_open(record.space.c_str(), NVS_READONLY, &handle) != ESP_OK) {
            continue;
        }
        const bool read = readNvsValue(handle, record);
        nvs_close(handle);
        if (!read || total + record.value.size() > SYNC_MAX_TOTAL_BYTES) {
            Serial.printf("[SYNC] Not included: %s/%s\n",
                record.space.c_str(), record.key.c_str());
            record.value.clear();
            continue;
        }
        total += record.value.size();
        JsonObject entry = data.add<JsonObject>();
        entry["namespace"] = record.space;
        entry["key"] = record.key;
        entry["type"] = record.type;
        entry["value"] = encodeBase64(record.value.data(), record.value.size());
    }

    String body;
    serializeJson(request, body);
    return body;
}

// Adds the networks that the family knows. Returns how many are new or changed.
int applyWifiPasswords(JsonArrayConst networks, std::map<String, String> passwords) {
    size_t bytes = 0;
    for (const auto& entry : passwords) {
        bytes += entry.first.length() + entry.second.length() + 3;
    }
    const String connected = WiFi.SSID();
    int changes = 0;
    for (JsonVariantConst network : networks) {
        std::vector<uint8_t> name;
        std::vector<uint8_t> secret;
        if (!decodeBase64(network["ssid"], name) ||
            !decodeBase64(network["password"], secret) ||
            name.empty() || name.size() > 32 || secret.size() > 64 ||
            std::count(name.begin(), name.end(), 0) > 0 ||
            std::count(secret.begin(), secret.end(), 0) > 0) {
            continue;
        }
        const String ssid(reinterpret_cast<const char*>(name.data()), name.size());
        const String password(
            reinterpret_cast<const char*>(secret.data()), secret.size());
        const auto known = passwords.find(ssid);
        if (ssid == connected || // this one works already
            (known != passwords.end() && known->second == password)) {
            continue;
        }
        const size_t added = known != passwords.end()
            ? password.length() : ssid.length() + password.length() + 3;
        if (bytes + added > MAX_WIFI_BYTES) {
            continue;
        }
        bytes += added;
        passwords[ssid] = password;
        ++changes;
    }
    if (changes == 0) {
        return 0;
    }
    return hasNvsRoom(bytes) && savePasswordsToNvs(passwords) ? changes : 0;
}

uint32_t scoreAt(const std::vector<uint8_t>& list, size_t entry) {
    uint32_t score = 0;
    memcpy(&score, list.data() + entry * SCORE_ENTRY_BYTES + SCORE_OFFSET,
        sizeof(score));
    return score;
}

// Stores the merged high scores. The game that made the list decides its length.
bool applyScores(NvsRecord merged, NvsRecord* local) {
    if (merged.type != "blob" || merged.value.empty() ||
        merged.value.size() % SCORE_ENTRY_BYTES != 0) {
        return false;
    }
    if (local != nullptr) {
        const size_t length = local->value.size();
        if (local->type != "blob" || length == 0 ||
            length % SCORE_ENTRY_BYTES != 0 || length > merged.value.size()) {
            return false; // something else, or not uploaded
        }
        merged.value.resize(length);
        if (merged.value == local->value) {
            return false;
        }
        // No place can have a lower score than before
        for (size_t i = 0; i < length / SCORE_ENTRY_BYTES; ++i) {
            if (scoreAt(merged.value, i) < scoreAt(local->value, i)) {
                Serial.println("[SYNC] Merged scores are incomplete, ignored");
                return false;
            }
        }
    }
    return saveNvsRecord(merged);
}

bool askRestore(const String& game, const String& date) {
    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    drawFittedText("Restore saved game?", 8, 20, 304, 2, ILI9341_WHITE);
    drawFittedText(game, 8, 56, 304, 2, ILI9341_CYAN);
    drawFittedText("Not on this device any more. Saved on " + date + ".",
        8, 86, 304, 1, ILI9341_WHITE);
    drawButton("RESTORE", 20, 130, 130, 50, ILI9341_DARKGREEN, 2);
    drawButton("NO", 170, 130, 130, 50, ILI9341_DARKGREY, 2);
    waitForTouchRelease();
    while (true) {
        int x = 0;
        int y = 0;
        if (readTouch(x, y) && y >= 130 && y < 180) {
            if (x >= 20 && x < 150) {
                waitForTouchRelease();
                return true;
            }
            if (x >= 170 && x < 300) {
                waitForTouchRelease();
                return false;
            }
        }
        delay(20);
    }
}

// Offers the data that this device had before. Existing data is never replaced.
int restoreBackup(JsonArrayConst backup, std::vector<NvsRecord>& records) {
    std::map<String, bool> answers; // one question for each game
    int restored = 0;
    for (JsonVariantConst value : backup) {
        NvsRecord record;
        if (!decodeNvsRecord(value, record) ||
            findNvsRecord(records, record) != nullptr) {
            continue;
        }
        if (answers.count(record.space) == 0) {
            String date;
            getString(value["date"], date);
            answers[record.space] = askRestore(record.space, date);
        }
        if (answers[record.space] && saveNvsRecord(record)) {
            ++restored;
        }
    }
    return restored;
}

// Returns a short report for the screen. A problem here must never stop App Update.
String syncDeviceData() try {
    const char failed[] = "No backup: the website did not accept it.";
    SyncIdentity identity = {};
    if (!loadSyncIdentity(identity)) {
        return "No backup: the storage of the device is full.";
    }
    if (!identity.approved) {
        // Do not send any passwords before the website knows this device
        JsonDocument hello;
        JsonDocument answer;
        addSyncIdentity(hello, identity);
        hello["hello"] = true;
        String request;
        serializeJson(hello, request);
        if (!sendSyncRequest(request, identity, answer)) {
            return failed;
        }
    }
    const String notApproved =
        String("No backup: approve device ") + identity.device + " first.";
    if (!identity.approved) {
        return notApproved;
    }

    std::map<String, String> passwords;
    loadSavedPasswords(passwords);
    std::vector<NvsRecord> records = listNvsRecords();
    JsonDocument response;
    {
        const String request = createSyncRequest(identity, passwords, records);
        Serial.printf("[SYNC] Sending %u networks and %u records (%u bytes)\n",
            static_cast<unsigned>(passwords.size()),
            static_cast<unsigned>(records.size()),
            static_cast<unsigned>(request.length()));
        if (!sendSyncRequest(request, identity, response)) {
            return failed;
        }
    }
    if (!identity.approved) {
        return notApproved;
    }

    const int networks =
        applyWifiPasswords(response["wifi"].as<JsonArrayConst>(), passwords);
    int scores = 0;
    // The games on this device first, in case there is no room for the others
    for (const bool onDevice : {true, false}) {
        for (JsonVariantConst value : response["scores"].as<JsonArrayConst>()) {
            NvsRecord merged;
            if (!decodeNvsRecord(value, merged)) {
                continue;
            }
            NvsRecord* local = findNvsRecord(records, merged);
            if ((local != nullptr) == onDevice && applyScores(merged, local)) {
                ++scores;
            }
        }
    }
    const int restored =
        restoreBackup(response["backup"].as<JsonArrayConst>(), records);

    String report = "Backup OK.";
    if (networks > 0) report += " New Wi-Fi: " + String(networks) + ".";
    if (scores > 0) report += " New scores: " + String(scores) + ".";
    if (restored > 0) report += " Restored: " + String(restored) + ".";
    return report;
} catch (const std::bad_alloc&) {
    return "No backup: not enough memory.";
}

void failAndWait(const char* title, const String& detail) {
    showError(title, detail);
    while (true) {
        delay(1000);
    }
}

} // namespace

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }

    drawStatusScreen("Mounting SD card...");
    initSdCard();
    if (!sdCardMounted) {
        failAndWait("SD card unavailable", "Insert a formatted SD card and reset.");
    }

    drawStatusScreen("Connecting to saved Wi-Fi...");
    if (!autoLoginToWifi(false)) {
        setUpWifi();
    }

    if (sodium_init() < 0) {
        failAndWait("Crypto unavailable", "Could not initialize signature verification.");
    }

    // Not after a crash: App Update must always be able to install a newer version
    String syncReport;
    if (!isSafeMode()) {
        drawStatusScreen("Saving and sharing game data...");
        syncReport = syncDeviceData();
        Serial.println(syncReport);
    }

    drawStatusScreen("Reading installed applications...");
    if (!readInstalledApps()) {
        failAndWait("SD card error", "Could not read the SD card root.");
    }

    drawStatusScreen("Loading app catalog...");
    if (!loadAvailableApps()) {
        failAndWait("Catalog unavailable", "Could not load the app catalog.");
    }

    statusMessage = isSafeMode()
        ? "Restarted after a crash: only App Update is listed."
        : syncReport;
    if (isUpdaterMissingOnSd()) {
        currentFilter = FILTER_NEW;
        if (!isSafeMode()) {
            statusMessage = "Get App Update first, then the other apps.";
        }
    }
    appUpdateReady = true;
    drawScreen();
}

void loop() {
    if (!appUpdateReady) {
        delay(1000);
        return;
    }
    if (!ts.touched()) {
        touchWasDown = false;
        delay(10);
        return;
    }
    if (touchWasDown) {
        delay(10);
        return;
    }
    touchWasDown = true;

    const TS_Point point = ts.getPoint();
    const int x = constrain(
        map(point.x, 200, 3800, 0, 319),
        0, 319
    );
    const int y = constrain(
        map(point.y, 200, 3800, 0, 239),
        0, 239
    );
    handleTouch(x, y);
}
