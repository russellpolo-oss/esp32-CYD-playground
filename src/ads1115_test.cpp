#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"

#include <Wire.h>
#include <Adafruit_ADS1X15.h>


// CYD Application Package Information
#define CYD_APP_NAME       "ADS1115 Test"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/unknown.jpg"
#define CYD_APP_ID "ads1115_test"

uint16_t ads_xpos = 0;
uint16_t ads_ypos = 0;
bool button1 = false;
bool button2 = false;
bool button3 = false;




namespace {

const uint8_t I2C_SDA_PIN = 27;
const uint8_t I2C_SCL_PIN = 22;
const uint8_t ADS1115_ADDRESS = 0x48;
const uint32_t READ_INTERVAL_MS = 250;

Adafruit_ADS1115 ads;
bool adsInitialized = false;

void drawChannelValue(uint8_t channel, int16_t value) {
    const int rowTop = 48 + channel * 44;
    tft.fillRect(0, rowTop, SCREEN_WIDTH, 40, ILI9341_BLACK);
    tft.setCursor(32, rowTop + 4);
    tft.setTextSize(3);
    tft.setTextColor(ILI9341_CYAN);
    tft.printf("A%d: %5d", static_cast<int>(channel), value);
}

} // namespace

void readads1115() {
    uint16_t ads_temp = 0;
    if (!adsInitialized) {
        return;
    }
    ads_xpos = ads.readADC_SingleEnded(0);
    ads_ypos = ads.readADC_SingleEnded(1);
    ads_temp = ads.readADC_SingleEnded(2);
        // low value means jostick button pressed. 
    if (ads_temp < 2000) {
        button1 = true;
    } else {
        button1 = false;
    }
    ads_temp = ads.readADC_SingleEnded(3);
        // multiplexted button 
        // ~ 13000 means nothing pressed. 
        // > 20000 means button 3 pressed.
        //  < 3000 means button 2 pressed.
    if (ads_temp > 20000) {
        button3 = true;
    } else {
        button3 = false;
    }
    if (ads_temp < 3000) {
        button2 = true;
    } else {
        button2 = false;
    }
    
}

// display ads_xpos + ads_ypos + buttons statuses in small line onbottom of screen.
// in format X: %%% y: %%% z: B1: 0 B2: 0 B3: 0  (0/1 for pressed/released)
void drawButtonStatus() {
    tft.fillRect(0, SCREEN_HEIGHT - 16, SCREEN_WIDTH, 16, ILI9341_BLACK);
    tft.setCursor(4, SCREEN_HEIGHT - 12);
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_WHITE);
    tft.printf("X: %d  Y: %d  B1:%s  B2: %s  B3: %s", 
        ads_xpos,
        ads_ypos,
        button1 ? "1" : "0",
        button2 ? "1" : "0",
        button3 ? "1" : "0");
}

void setup() {
    setup_display();
    setup_touch();
        if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(2);
    tft.setCursor(32, 12);
    tft.println("ADS1115 test");

    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
    adsInitialized = ads.begin(ADS1115_ADDRESS, &Wire);
    if (!adsInitialized) {
        tft.setTextColor(ILI9341_RED);
        tft.setTextSize(2);
        tft.setCursor(16, 96);
        tft.println("ADS1115 not found");
        Serial.println("ERROR: ADS1115 not found at I2C address 0x48");
        return;
    }

    ads.setGain(GAIN_ONE);
    Serial.println("ADS1115 initialized at I2C address 0x48");
}

void loop() {
    if (!adsInitialized) {
        delay(1000);
        return;
    }

    for (uint8_t channel = 0; channel < 4; ++channel) {
        int16_t value = ads.readADC_SingleEnded(channel);
        drawChannelValue(channel, value);
    }
    readads1115();
    drawButtonStatus();
    delay(READ_INTERVAL_MS);
}
