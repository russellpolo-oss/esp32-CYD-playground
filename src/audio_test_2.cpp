// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"

// CYD Application Package Information
#define CYD_APP_NAME       "audio"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/unknown.jpg"
#define CYD_APP_ID "audio_test_2"




enum class SoundEffect : uint8_t {
    RisingTone,
    Explosion
};

namespace {

const uint8_t AUDIO_PIN = 26;
const uint32_t AUDIO_TASK_STACK = 2048;
const UBaseType_t AUDIO_TASK_PRIORITY = 1;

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

TaskHandle_t audioTaskHandle = nullptr;
QueueHandle_t soundQueue = nullptr;

void showStatus(const char *message) {
    tft.fillRect(0, 92, SCREEN_WIDTH, 48, ILI9341_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_CYAN);
    tft.setCursor(24, 104);
    tft.println(message);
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

void audioTask(void *param) {
    SoundEffect effect;
    for (;;) {
        if (xQueueReceive(soundQueue, &effect, portMAX_DELAY) == pdTRUE) {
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

            while (currentPhase != SoundPhase::Idle) {
                processSound();
                vTaskDelay(1);
            }
        }
    }
}

} // namespace

void startSound(SoundEffect effect) {
    if (soundQueue) {
        xQueueSend(soundQueue, &effect, 0);
    }
}

bool isSoundPlaying() {
    return currentPhase != SoundPhase::Idle;
}

void setup() {
    setup_display();
    setup_touch();
        if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }
    pinMode(AUDIO_PIN, OUTPUT);
    randomSeed(micros());

    soundQueue = xQueueCreate(4, sizeof(SoundEffect));

    xTaskCreatePinnedToCore(
        audioTask,
        "Audio",
        AUDIO_TASK_STACK,
        nullptr,
        AUDIO_TASK_PRIORITY,
        &audioTaskHandle,
        0
    );

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(50, 36);
    tft.println("Audio test");
}

void loop() {
    startSound(SoundEffect::RisingTone);
    showStatus("Rising tone");
    delay(2000);

    startSound(SoundEffect::Explosion);
    showStatus("Explosion");
    delay(2000);

    showStatus("Test complete");

    for (;;) {
        delay(100);
    }
}