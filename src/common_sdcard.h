#ifndef COMMON_SDCARD_H
#define COMMON_SDCARD_H

#include <Arduino.h>
#include "common_touch.h"

// CYD SD card pins. The card shares the ESP32's default SPI
// peripheral with the touchscreen, so the bus must be re-pointed
// around every SD access and restored to the touch pins afterwards.
#define SD_CARD_CS 5
#define SD_CARD_SCK 18
#define SD_CARD_MISO 19
#define SD_CARD_MOSI 23

// True once an SD card has been mounted successfully.
extern bool sdCardMounted;

// Point the shared SPI bus at the SD card pins.
bool selectSdBus();

// Point the shared SPI bus at the touchscreen pins.
bool selectTouchBus();

// Mount the SD card, leaving the bus on the touch pins afterwards.
bool mountSdCard();

// Mount the SD card and record availability in sdCardMounted.
void initSdCard();

#endif // COMMON_SDCARD_H
