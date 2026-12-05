// ==========================================
// Common CYD configuration and setup
// ==========================================
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_lvgl.cpp"



namespace {

lv_obj_t *messageBox = nullptr;

void hideMessageBox(lv_event_t *event) {
    if (lv_event_get_code(event) == LV_EVENT_CLICKED &&
        messageBox != nullptr) {
        lv_obj_add_flag(messageBox, LV_OBJ_FLAG_HIDDEN);
    }
}

void createMessageBox() {
    lv_obj_t *screen = lv_scr_act();
    lv_obj_set_style_bg_color(screen, Color_dark_navy, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);

    messageBox = lv_obj_create(screen);
    lv_obj_set_size(messageBox, 250, 150);
    lv_obj_center(messageBox);
    lv_obj_set_style_bg_color(messageBox, Color_panel, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(messageBox, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(messageBox, Color_blue_border, LV_PART_MAIN);
    lv_obj_set_style_border_width(messageBox, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(messageBox, 12, LV_PART_MAIN);
    lv_obj_clear_flag(messageBox, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *label = lv_label_create(messageBox);
    lv_label_set_text(label, "Press the button");
    lv_obj_set_style_text_color(label, Color_dark_navy, LV_PART_MAIN);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t *button = lv_btn_create(messageBox);
    lv_obj_set_size(button, 150, 48);
    lv_obj_align(button, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_set_style_bg_color(button, Color_blue,
        static_cast<lv_style_selector_t>(
            static_cast<uint32_t>(LV_PART_MAIN) |
            static_cast<uint32_t>(LV_STATE_DEFAULT)));
    lv_obj_set_style_bg_color(button, Color_dark_blue,
        static_cast<lv_style_selector_t>(
            static_cast<uint32_t>(LV_PART_MAIN) |
            static_cast<uint32_t>(LV_STATE_PRESSED)));
    lv_obj_set_style_radius(button, 8, LV_PART_MAIN);
    lv_obj_add_event_cb(button, hideMessageBox, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *buttonLabel = lv_label_create(button);
    lv_label_set_text(buttonLabel, "Press me");
    lv_obj_set_style_text_color(buttonLabel, Color_panel, LV_PART_MAIN);
    lv_obj_center(buttonLabel);
}

} // namespace

void setup() {
    setup_display();
    setup_touch();
    if (!cydStartup("LVGL Test", "1.0.0")) {
        cydReturnToMenu();
        return;
    }

    if (setup_lvgl()) {
        createMessageBox();
    }
}

void loop() {
    handle_lvgl();
    delay(5);
}
