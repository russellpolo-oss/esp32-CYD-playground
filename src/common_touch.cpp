#include <XPT2046_Touchscreen.h>

void cydSetStartupTouchReader(bool (*reader)(int*, int*));

// CYD touchscreen pins
#define TOUCH_CS  33
#define TOUCH_IRQ 36
#define TOUCH_MOSI 32
#define TOUCH_MISO 39
#define TOUCH_CLK  25

XPT2046_Touchscreen ts(TOUCH_CS, TOUCH_IRQ);

namespace {

bool readStartupTouch(int* x, int* y) {
    if (!ts.touched()) {
        return false;
    }

    const TS_Point point = ts.getPoint();
    *x = constrain(map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1),
                   0, SCREEN_WIDTH - 1);
    *y = constrain(map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1),
                   0, SCREEN_HEIGHT - 1);
    return true;
}

} // namespace


void setup_touch() {

    // The XPT2046 library uses the global SPI bus.
    // Initialize it with the CYD touchscreen pins.
    SPI.begin(
        TOUCH_CLK,
        TOUCH_MISO,
        TOUCH_MOSI,
        TOUCH_CS
    );

    // Initialize touchscreen
    ts.begin();
    ts.setRotation(DEFAULT_ROTATION);

    Serial.println("Touchscreen initialized");
    cydSetStartupTouchReader(readStartupTouch);
}

