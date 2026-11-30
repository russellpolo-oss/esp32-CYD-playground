#include <lvgl.h>



namespace {

const uint16_t DISPLAY_BUFFER_ROWS = 20;
const size_t DISPLAY_BUFFER_PIXELS =
    static_cast<size_t>(SCREEN_WIDTH) * DISPLAY_BUFFER_ROWS;

lv_color_t displayBuffer[DISPLAY_BUFFER_PIXELS];
lv_disp_draw_buf_t drawBuffer;
lv_disp_drv_t displayDriver;
lv_indev_drv_t inputDriver;
uint32_t previousTick = 0;
bool lvglReady = false;

static_assert(sizeof(lv_color_t) == sizeof(uint16_t),
    "LVGL must use 16-bit colors for this display");

void flushDisplay(lv_disp_drv_t *display, const lv_area_t *area,
    lv_color_t *colors) {
    int32_t width = area->x2 - area->x1 + 1;
    int32_t height = area->y2 - area->y1 + 1;
    tft.drawRGBBitmap(area->x1, area->y1,
        reinterpret_cast<const uint16_t *>(colors), width, height);
    lv_disp_flush_ready(display);
}

void readTouch(lv_indev_drv_t *input, lv_indev_data_t *data) {
    (void)input;
    if (!ts.touched()) {
        data->state = LV_INDEV_STATE_REL;
        return;
    }

    TS_Point point = ts.getPoint();
    data->point.x = constrain(
        map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1),
        0, SCREEN_WIDTH - 1);
    data->point.y = constrain(
        map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1),
        0, SCREEN_HEIGHT - 1);
    data->state = LV_INDEV_STATE_PR;
}

} // namespace

bool setup_lvgl() {
    lv_init();

    lv_disp_draw_buf_init(&drawBuffer, displayBuffer, nullptr,
        DISPLAY_BUFFER_PIXELS);
    lv_disp_drv_init(&displayDriver);
    displayDriver.hor_res = SCREEN_WIDTH;
    displayDriver.ver_res = SCREEN_HEIGHT;
    displayDriver.flush_cb = flushDisplay;
    displayDriver.draw_buf = &drawBuffer;
    if (lv_disp_drv_register(&displayDriver) == nullptr) {
        Serial.println("ERROR: LVGL display driver registration failed");
        return false;
    }

    lv_indev_drv_init(&inputDriver);
    inputDriver.type = LV_INDEV_TYPE_POINTER;
    inputDriver.read_cb = readTouch;
    if (lv_indev_drv_register(&inputDriver) == nullptr) {
        Serial.println("ERROR: LVGL touchscreen driver registration failed");
        return false;
    }

    previousTick = millis();
    lvglReady = true;
    return true;
}

void handle_lvgl() {
    if (!lvglReady) {
        return;
    }

    uint32_t now = millis();
    lv_tick_inc(now - previousTick);
    previousTick = now;
    lv_timer_handler();
}
