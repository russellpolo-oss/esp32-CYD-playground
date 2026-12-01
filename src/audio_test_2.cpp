// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"

enum class SoundEffect : uint8_t {
    RisingTone,
    Explosion
};

namespace {

const uint8_t AUDIO_PIN = 26;

enum class SoundPhase : uint8_t {
    Idle,
    RisingTone,
    ExplosionBursts,
    ExplosionFall
};

SoundPhase currentPhase = SoundPhase::Idle;
uint32_t nextSoundUpdate = 0;
uint8_t risingStep = 0;
uint8_t explosionBurst = 0;
int explosionFrequency = 500;

void showStatus(const char *message) {
    tft.fillRect(0, 92, SCREEN_WIDTH, 48, ILI9341_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_CYAN);
    tft.setCursor(24, 104);
    tft.println(message);
}

}

void startSound(SoundEffect effect) {
    nextSoundUpdate = millis();

    switch (effect) {
    case SoundEffect::RisingTone:
        risingStep = 0;
        currentPhase = SoundPhase::RisingTone;
        break;
    case SoundEffect::Explosion:
        explosionBurst = 0;
        explosionFrequency = 500;
        currentPhase = SoundPhase::ExplosionBursts;
        break;
    }
}

bool isSoundPlaying() {
    return currentPhase != SoundPhase::Idle;
}

void processSound() {
    if (currentPhase == SoundPhase::Idle || (int32_t)(millis() - nextSoundUpdate) < 0) {
        return;
    }

    switch (currentPhase) {
    case SoundPhase::Idle:
        break;
    case SoundPhase::RisingTone:
        if (risingStep > 60) {
            noTone(AUDIO_PIN);
            currentPhase = SoundPhase::Idle;
            break;
        }
        tone(AUDIO_PIN, 300 + risingStep * 25);
        ++risingStep;
        nextSoundUpdate = millis() + 8;
        break;
    case SoundPhase::ExplosionBursts:
        if (explosionBurst >= 18) {
            currentPhase = SoundPhase::ExplosionFall;
            nextSoundUpdate = millis();
            break;
        }
        tone(AUDIO_PIN, random(100, 1200));
        ++explosionBurst;
        nextSoundUpdate = millis() + random(6, 16);
        break;
    case SoundPhase::ExplosionFall:
        if (explosionFrequency < 80) {
            noTone(AUDIO_PIN);
            currentPhase = SoundPhase::Idle;
            break;
        }
        tone(AUDIO_PIN, explosionFrequency);
        explosionFrequency -= 20;
        nextSoundUpdate = millis() + 10;
        break;
    }
}

void setup() {
    setup_display();
    pinMode(AUDIO_PIN, OUTPUT);
    randomSeed(micros());

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(50, 36);
    tft.println("Audio test");

    Serial.println("Playing rising tone");
    showStatus("Rising tone");
    startSound(SoundEffect::RisingTone);
}

void loop() {
    static bool explosionStarted = false;
    static bool testCompleteShown = false;
    processSound();

    if (!isSoundPlaying() && !explosionStarted) {
        explosionStarted = true;
        Serial.println("Playing explosion");
        showStatus("Explosion");
        startSound(SoundEffect::Explosion);
    } else if (!isSoundPlaying() && explosionStarted && !testCompleteShown) {
        testCompleteShown = true;
        showStatus("Test complete");
        Serial.println("Audio test complete");
    }
    delay(1);
}
