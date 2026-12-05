// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"

namespace {

const uint8_t AUDIO_PIN = 26;

void showStatus(const char *message) {
    tft.fillRect(0, 92, SCREEN_WIDTH, 48, ILI9341_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_CYAN);
    tft.setCursor(24, 104);
    tft.println(message);
}

void playRisingTone() {
    Serial.println("Playing rising tone");
    showStatus("Rising tone");

    for (int frequency = 300; frequency <= 1800; frequency += 25) {
        tone(AUDIO_PIN, frequency);
        delay(8);
    }
    noTone(AUDIO_PIN);
}

void playExplosion() {
    Serial.println("Playing explosion");
    showStatus("Explosion");

    for (int burst = 0; burst < 18; ++burst) {
        tone(AUDIO_PIN, random(100, 1200));
        delay(random(6, 16));
    }

    for (int frequency = 500; frequency >= 80; frequency -= 20) {
        tone(AUDIO_PIN, frequency);
        delay(10);
    }
    noTone(AUDIO_PIN);
}

} // namespace

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup("Audio Test", "1.0.0")) {
        cydReturnToMenu();
        return;
    }
    pinMode(AUDIO_PIN, OUTPUT);
    randomSeed(micros());

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(50, 36);
    tft.println("Audio test");

    playRisingTone();
    delay(250);
    playExplosion();
    delay(250);
    showStatus("Test complete");
    Serial.println("Audio test complete");
}

void loop() {
    delay(1000);
}
