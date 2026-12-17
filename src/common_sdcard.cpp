#include "common_sdcard.h"

#include <SD.h>
#include <SPI.h>

bool sdCardMounted = false;

// The SD card and touchscreen share the ESP32's default SPI
// peripheral, so the bus must be re-pointed around every SD
// access and restored to the touch pins afterwards (same
// pattern as sdcard_test.cpp / menu.cpp).
bool selectSdBus() {
  SPI.end();
  return SPI.begin(SD_CARD_SCK, SD_CARD_MISO, SD_CARD_MOSI, SD_CARD_CS);
}

bool selectTouchBus() {
  SPI.end();
  return SPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
}

bool mountSdCard() {
  if (!selectSdBus()) {
    Serial.println("SD: SPI bus init failed");
    return false;
  }
  if (!SD.begin(SD_CARD_CS, SPI)) {
    Serial.println("SD: card mount failed");
    selectTouchBus();
    return false;
  }
  selectTouchBus();
  return true;
}

void initSdCard() {
  sdCardMounted = mountSdCard();
  if (sdCardMounted) {
    Serial.println("SD card ready");
  } else {
    Serial.println("SD card unavailable - SD access disabled");
  }
}