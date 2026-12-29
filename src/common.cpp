
#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include "common.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

void cydSetStartupTouchReader(bool (*reader)(int*, int*));

namespace {

bool (*startupTouchReader)(int*, int*) = nullptr;

} // namespace

void cydSetStartupTouchReader(bool (*reader)(int*, int*)) {
    startupTouchReader = reader;
}

// ==========================================
// CYD ESP32-2432S028R configuration
// ==========================================

// Display pins
#define TFT_MISO 12
#define TFT_MOSI 13
#define TFT_SCLK 14
#define TFT_CS   15
#define TFT_DC   2
#define TFT_RST  -1
#define TFT_BL   21

// Display dimensions
#define SCREEN_WIDTH  320
#define SCREEN_HEIGHT 240

// SPI display
SPIClass displaySPI(HSPI);

Adafruit_ILI9341 tft(
    &displaySPI,
    TFT_DC,
    TFT_CS,
    TFT_RST
);

namespace {

const int STARTUP_BUTTON_X = 16;
const int STARTUP_BUTTON_WIDTH = 288;
const int STARTUP_RUN_Y = 78;
const int STARTUP_MENU_Y = 150;
const int STARTUP_BUTTON_HEIGHT = 56;

void drawCydStartupCenteredText(const char* text, int y, uint8_t size, uint16_t color) {
    const int textWidth = static_cast<int>(strlen(text)) * 6 * size;
    const int x = (SCREEN_WIDTH - textWidth) / 2;
    tft.setTextSize(size);
    tft.setTextColor(color);
    tft.setCursor(x > 0 ? x : 0, y);
    tft.print(text);
}

void drawStartupCountdown(uint32_t secondsRemaining, bool disabled) {
    tft.fillRect(0, 49, SCREEN_WIDTH, 16, ILI9341_BLACK);
    if (disabled) {
        drawCydStartupCenteredText("Automatic start disabled", 52, 1, ILI9341_WHITE);
    } else {
        char countdown[32];
        snprintf(countdown, sizeof(countdown), "Starting in %lu seconds",
                 static_cast<unsigned long>(secondsRemaining));
        drawCydStartupCenteredText(countdown, 52, 1, ILI9341_WHITE);
    }
}

void drawStartupButton(const char* label, int y, uint16_t fillColor) {
    tft.fillRoundRect(
        STARTUP_BUTTON_X, y, STARTUP_BUTTON_WIDTH, STARTUP_BUTTON_HEIGHT,
        8, fillColor
    );
    tft.drawRoundRect(
        STARTUP_BUTTON_X, y, STARTUP_BUTTON_WIDTH, STARTUP_BUTTON_HEIGHT,
        8, ILI9341_WHITE
    );

    const int textWidth = static_cast<int>(strlen(label)) * 12;
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor((SCREEN_WIDTH - textWidth) / 2, y + 20);
    tft.print(label);
}

void drawStartupScreen(const char* programName, const char* programVersion) {
    const char* name = programName != nullptr ? programName : "CYD application";
    const char* version = programVersion != nullptr ? programVersion : "";
    const uint8_t titleSize = strlen(name) <= 26 ? 2 : 1;

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextWrap(false);
    drawCydStartupCenteredText(name, 8, titleSize, ILI9341_WHITE);
    drawCydStartupCenteredText(version, 31, 1, ILI9341_WHITE);
    drawStartupButton("RUN PROGRAM", STARTUP_RUN_Y, ILI9341_GREEN);
    drawStartupButton("RETURN TO MENU", STARTUP_MENU_Y, ILI9341_BLUE);
}

bool isInsideStartupButton(int x, int y, int buttonY) {
    return x >= STARTUP_BUTTON_X &&
           x < STARTUP_BUTTON_X + STARTUP_BUTTON_WIDTH &&
           y >= buttonY &&
           y < buttonY + STARTUP_BUTTON_HEIGHT;
}

} // namespace

void setup_display() {

    Serial.begin(115200);

    // Backlight
    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, HIGH);

    // Initialize SPI
    displaySPI.begin(
        TFT_SCLK,
        TFT_MISO,
        TFT_MOSI,
        TFT_CS
    );

    // Initialize display
    tft.begin();
    tft.setRotation(DEFAULT_ROTATION);

    delay(500);

   // drawHeader();

    Serial.println("System Info initialized");
}

bool cydStartup(
    const char* programName,
    const char* programVersion,
    uint32_t timeoutMs
) {
    if (startupTouchReader == nullptr) {
        Serial.println("ERROR: cydStartup requires setup_touch() first");
        tft.fillScreen(ILI9341_BLACK);
        drawCydStartupCenteredText("Touch setup required", 108, 2, ILI9341_RED);
        return false;
    }

    drawStartupScreen(programName, programVersion);

    const uint32_t startMs = millis();
    uint32_t lastCountdown = UINT32_MAX;
    bool touchArmed = false;

    while (true) {
        const uint32_t elapsedMs = millis() - startMs;
        if (timeoutMs != 0 && elapsedMs >= timeoutMs) {
            Serial.println("Startup timeout: running program");
            return true;
        }

        if (timeoutMs == 0) {
            if (lastCountdown != 0) {
                drawStartupCountdown(0, true);
                lastCountdown = 0;
            }
        } else {
            const uint32_t remainingMs = timeoutMs - elapsedMs;
            const uint32_t remainingSeconds =
                remainingMs / 1000 + (remainingMs % 1000 != 0 ? 1 : 0);
            if (remainingSeconds != lastCountdown) {
                drawStartupCountdown(remainingSeconds, false);
                lastCountdown = remainingSeconds;
            }
        }

        int x = 0;
        int y = 0;
        const bool touched = startupTouchReader(&x, &y);
        if (!touched) {
            touchArmed = true;
        } else if (touchArmed) {
            touchArmed = false;
            if (isInsideStartupButton(x, y, STARTUP_RUN_Y)) {
                Serial.println("Startup selection: run program");
                return true;
            }
            if (isInsideStartupButton(x, y, STARTUP_MENU_Y)) {
                Serial.println("Startup selection: return to menu");
                return false;
            }
        }

        delay(10);
    }
}

void cydReturnToMenu() {
    const esp_partition_t* factoryPartition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP,
        ESP_PARTITION_SUBTYPE_APP_FACTORY,
        nullptr
    );
    if (factoryPartition == nullptr) {
        Serial.println("RETURN TO MENU failed: factory application partition not found.");
        tft.fillScreen(ILI9341_BLACK);
        drawCydStartupCenteredText("Menu unavailable", 72, 2, ILI9341_YELLOW);
        drawCydStartupCenteredText("Factory app partition", 112, 1, ILI9341_WHITE);
        drawCydStartupCenteredText("is missing. Upload menu.", 128, 1, ILI9341_WHITE);
        while (true) {
            delay(1000);
        }
    }

    const esp_err_t result = esp_ota_set_boot_partition(factoryPartition);
    if (result != ESP_OK) {
        Serial.printf(
            "RETURN TO MENU failed to select factory partition: %s\n",
            esp_err_to_name(result)
        );
        tft.fillScreen(ILI9341_BLACK);
        drawCydStartupCenteredText("Menu restart failed", 96, 2, ILI9341_RED);
        while (true) {
            delay(1000);
        }
    }

    Serial.println("Returning to factory selector.");
    // The display keeps its picture during a restart, so it would show again
    tft.fillScreen(ILI9341_BLACK);
    esp_restart();
}

