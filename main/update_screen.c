#include "update_screen.h"

static lv_obj_t *view;

void roundie_update_screen(lv_display_t *display, bool active)
{
    if (active == (view != NULL)) {
        return;
    }
    if (!active) {
        lv_display_enable_invalidation(display, true);
        lv_obj_delete(view);
        view = NULL;
        lv_obj_invalidate(lv_screen_active());
        lv_obj_invalidate(lv_layer_top());
        return;
    }
    view = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(view);
    lv_obj_set_size(view, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(view, lv_color_hex(0x0b1320), 0);
    lv_obj_set_style_bg_opa(view, LV_OPA_COVER, 0);
    lv_obj_add_flag(view, LV_OBJ_FLAG_CLICKABLE); /* blocks the widgets below */
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *label = lv_label_create(view);
    lv_label_set_text(label, "Aktualizacja\nNie wyłączaj zasilania");
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xffffff), 0);
    lv_obj_center(label);

    lv_refr_now(display);
    lv_display_enable_invalidation(display, false);
}
