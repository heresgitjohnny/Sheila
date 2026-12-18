#include "ui.h"
#include <stdio.h>
#include <string.h>
#include "face.h"
#include "lvgl.h"
#include "sheila_art.h"

#define W 640
#define H 172
#define BACKGROUND lv_color_hex(0x10161D)
#define PANEL      lv_color_hex(0x1D2732)
#define LINE       lv_color_hex(0x354454)
#define INK        lv_color_hex(0xF2F5F7)
#define QUIET      lv_color_hex(0xA3B1BF)
#define WATTLE     lv_color_hex(0xFFC72C)
#define DARK       lv_color_hex(0x1A1400)
#define RED        lv_color_hex(0xE5484D)
#define GREEN      lv_color_hex(0x5BC48B)
#define ANSWER_MAX 6000
#define LOGOS      16

static ui_callback_t callback;
static lv_obj_t *talk, *talk_mic, *talk_icon, *talk_text;      // chat and digits screens
static lv_obj_t *transcript, *you, *answer;            // chat screen
static lv_obj_t *sheila, *mouth, *eyes, *hand;         // chat screen, while she talks
static face_t face;
static int (*loudness)(void);
static lv_obj_t *entry;                                // typing screen
static lv_obj_t *tile_art[LOGOS];                      // models screen
static lv_image_dsc_t logos[LOGOS];                    // kept between visits to the models screen
static char logo_owner[LOGOS][40];
static char shown_key[LOGOS][40];
static char answer_buffer[ANSWER_MAX];
static size_t answer_length;

static void emit(ui_event_type_t type, int index)
{
    ui_event_t event = {.type = type, .index = index};
    callback(&event);
}

// The event type and index are packed into the LVGL user data.
#define DATA(type, index) ((void *)(intptr_t)((type) << 8 | ((index) & 0xff)))
static void on_click(lv_event_t *e)
{
    intptr_t data = (intptr_t)lv_event_get_user_data(e);
    emit(data >> 8, (int8_t)(data & 0xff));
}

static void on_talk(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) emit(UI_TALK_DOWN, 0);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) emit(UI_TALK_UP, 0);
}

static lv_obj_t *new_screen(void)
{
    talk = talk_mic = talk_icon = talk_text = transcript = you = answer = entry = NULL;
    sheila = mouth = eyes = hand = NULL;
    memset(tile_art, 0, sizeof tile_art);
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, BACKGROUND, 0);
    lv_obj_set_style_text_color(screen, INK, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    return screen;
}

static void show(lv_obj_t *screen) { lv_screen_load_anim(screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, true); }

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

static lv_obj_t *box(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, bool strong, ui_event_type_t type, int index)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, strong ? WATTLE : PANEL, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_min_height(b, 44, 0);
    lv_obj_add_event_cb(b, on_click, LV_EVENT_CLICKED, DATA(type, index));
    lv_obj_center(label(b, text, &lv_font_montserrat_18, strong ? DARK : INK));
    return b;
}

static void animate(lv_timer_t *timer);

void ui_init(ui_callback_t cb, int (*get_loudness)(void))
{
    callback = cb;
    loudness = get_loudness;
    lv_lock();
    lv_timer_create(animate, 40, NULL);
    lv_unlock();
}

// --- messages, calibration, lists and typing ------------------------------------

void ui_message(const char *title, const char *detail, const char *action)
{
    lv_lock();
    lv_obj_t *s = new_screen();
    lv_obj_t *column = box(s, action ? 420 : 600, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(column, 6, 0);
    lv_obj_align(column, LV_ALIGN_LEFT_MID, 24, 0);
    lv_obj_t *t = label(column, title, &lv_font_montserrat_24, INK);
    lv_obj_set_width(t, lv_pct(100));
    if (detail) {
        lv_obj_t *d = label(column, detail, &lv_font_montserrat_18, QUIET);
        lv_obj_set_width(d, lv_pct(100));
    }
    if (action) {
        lv_obj_t *b = button(s, action, true, UI_OK, 0);
        lv_obj_set_size(b, 160, 56);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -20, 0);
    }
    show(s);
    lv_unlock();
}

void ui_target(int x, int y, const char *text)
{
    lv_lock();
    lv_obj_t *s = new_screen();
    lv_obj_t *l = label(s, text, &lv_font_montserrat_18, INK);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    lv_obj_t *ring = box(s, 36, 36);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 4, 0);
    lv_obj_set_style_border_color(ring, WATTLE, 0);
    lv_obj_set_pos(ring, x - 18, y - 18);
    lv_obj_t *dot = box(s, 8, 8);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(dot, WATTLE, 0);
    lv_obj_set_pos(dot, x - 4, y - 4);
    show(s);
    lv_unlock();
}

static void header(lv_obj_t *s, const char *title, bool back)
{
    if (back) {
        lv_obj_t *b = button(s, LV_SYMBOL_LEFT, false, UI_BACK, 0);
        lv_obj_set_size(b, 52, 44);
        lv_obj_set_pos(b, 8, 6);
    }
    lv_obj_t *t = label(s, title, &lv_font_montserrat_18, INK);
    lv_obj_set_pos(t, back ? 72 : 16, 18);
}

void ui_list(const char *title, const char *const *rows, int count, bool back)
{
    lv_lock();
    lv_obj_t *s = new_screen();
    header(s, title, back);
    lv_obj_t *list = box(s, W, H - 56);
    lv_obj_set_pos(list, 0, 56);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_hor(list, 8, 0);
    lv_obj_set_style_pad_bottom(list, 8, 0);
    lv_obj_set_style_pad_gap(list, 8, 0);
    for (int i = 0; i < count; i++) {
        lv_obj_t *b = button(list, rows[i], false, UI_PICK, i);
        lv_obj_set_size(b, 304, 48);
        lv_obj_t *l = lv_obj_get_child(b, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_size(l, 272, 22);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    }
    show(s);
    lv_unlock();
}

static void on_typed(lv_event_t *e)
{
    const char *text = lv_textarea_get_text(entry);
    if (!text[0] && !lv_textarea_get_password_mode(entry)) return;  // open Wi-Fi has no password
    ui_event_t event = {.type = UI_TEXT};
    snprintf(event.text, sizeof event.text, "%s", text);
    callback(&event);
}

static void on_reveal(lv_event_t *e)
{
    bool hidden = !lv_textarea_get_password_mode(entry);
    lv_textarea_set_password_mode(entry, hidden);
    lv_label_set_text(lv_event_get_user_data(e), hidden ? LV_SYMBOL_EYE_OPEN : LV_SYMBOL_EYE_CLOSE);
}

void ui_entry(const char *title, ui_entry_t type, const char *initial, bool back)
{
    static const char *const code_keys[] = {
        "1", "2", "3", "4", "5", LV_SYMBOL_BACKSPACE, "\n",
        "6", "7", "8", "9", "0", LV_SYMBOL_OK, ""};
    static const lv_buttonmatrix_ctrl_t code_control[12] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

    lv_lock();
    lv_obj_t *s = new_screen();
    int top = type == UI_TYPE_CODE ? 52 : 38;
    if (back) {
        lv_obj_t *b = button(s, LV_SYMBOL_LEFT, false, UI_BACK, 0);
        lv_obj_set_style_min_height(b, 0, 0);
        lv_obj_set_size(b, 44, top - 4);
        lv_obj_set_pos(b, 2, 2);
    }
    lv_obj_t *t = label(s, title, &lv_font_montserrat_18, INK);
    lv_obj_set_width(t, 210);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_height(t, 22);
    lv_obj_set_pos(t, back ? 54 : 10, (top - 22) / 2);

    entry = lv_textarea_create(s);
    lv_textarea_set_one_line(entry, true);
    lv_textarea_set_max_length(entry, type == UI_TYPE_CODE ? 6 : 99);
    lv_textarea_set_password_mode(entry, type == UI_TYPE_PASSWORD);
    lv_textarea_set_text(entry, initial ? initial : "");
    lv_obj_set_style_pad_ver(entry, (top - 4 - 22) / 2, 0);
    lv_obj_set_size(entry, type == UI_TYPE_PASSWORD ? 316 : 362, top - 4);
    lv_obj_set_pos(entry, 272, 2);
    lv_obj_set_style_bg_color(entry, PANEL, 0);
    lv_obj_set_style_text_color(entry, INK, 0);
    lv_obj_set_style_border_color(entry, LINE, 0);
    lv_obj_set_style_border_color(entry, INK, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_scrollbar_mode(entry, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_state(entry, LV_STATE_FOCUSED);
    if (type == UI_TYPE_PASSWORD) {
        lv_obj_t *eye = lv_button_create(s);
        lv_obj_set_size(eye, 44, top - 4);
        lv_obj_set_pos(eye, 592, 2);
        lv_obj_set_style_bg_color(eye, PANEL, 0);
        lv_obj_set_style_shadow_width(eye, 0, 0);
        lv_obj_t *icon = label(eye, LV_SYMBOL_EYE_OPEN, &lv_font_montserrat_18, INK);
        lv_obj_center(icon);
        lv_obj_add_event_cb(eye, on_reveal, LV_EVENT_CLICKED, icon);
    }

    lv_obj_t *k = lv_keyboard_create(s);
    if (type == UI_TYPE_CODE) {
        lv_keyboard_set_map(k, LV_KEYBOARD_MODE_USER_1, code_keys, code_control);
        lv_keyboard_set_mode(k, LV_KEYBOARD_MODE_USER_1);
    }
    lv_keyboard_set_textarea(k, entry);
    lv_obj_set_size(k, W, H - top);
    lv_obj_align(k, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(k, BACKGROUND, 0);
    lv_obj_set_style_pad_all(k, 2, 0);
    lv_obj_set_style_pad_gap(k, 3, 0);
    lv_obj_set_style_text_font(k, type == UI_TYPE_CODE ? &lv_font_montserrat_24 : &lv_font_montserrat_18, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(k, PANEL, LV_PART_ITEMS);
    lv_obj_set_style_text_color(k, INK, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(k, 0, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(k, LINE, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(k, INK, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(k, WATTLE, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(k, DARK, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_add_event_cb(k, on_typed, LV_EVENT_READY, NULL);
    show(s);
    lv_unlock();
}

// --- talking ----------------------------------------------------------------------

// LVGL's symbols don't include a microphone, so this is drawn from simple shapes.
static lv_obj_t *microphone(lv_obj_t *parent)
{
    lv_obj_t *mic = box(parent, 40, 50);
    lv_obj_remove_flag(mic, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *cradle = lv_arc_create(mic);
    lv_obj_remove_style_all(cradle);
    lv_obj_set_size(cradle, 36, 36);
    lv_obj_align(cradle, LV_ALIGN_TOP_MID, 0, 5);
    lv_arc_set_bg_angles(cradle, 0, 180);
    lv_obj_set_style_arc_width(cradle, 4, 0);
    lv_obj_set_style_arc_rounded(cradle, true, 0);
    lv_obj_set_style_arc_color(cradle, DARK, 0);
    static const int16_t parts[3][5] = {{18, 30, 9, 11, 0}, {4, 7, 2, 18, 40}, {20, 4, 2, 10, 46}};  // w h radius x y
    for (int i = 0; i < 3; i++) {
        lv_obj_t *part = box(mic, parts[i][0], parts[i][1]);
        lv_obj_set_pos(part, parts[i][3], parts[i][4]);
        lv_obj_set_style_radius(part, parts[i][2], 0);
        lv_obj_set_style_bg_opa(part, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(part, DARK, 0);
        lv_obj_remove_flag(part, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_remove_flag(cradle, LV_OBJ_FLAG_CLICKABLE);
    return mic;
}

static void add_talk_button(lv_obj_t *s)
{
    talk = lv_button_create(s);
    lv_obj_set_size(talk, 128, 128);
    lv_obj_align(talk, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_radius(talk, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(talk, 0, 0);
    lv_obj_set_style_border_width(talk, 5, 0);
    lv_obj_set_flex_flow(talk, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(talk, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(talk, 2, 0);
    lv_obj_remove_flag(talk, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_ext_click_area(talk, 12);
    lv_obj_add_event_cb(talk, on_talk, LV_EVENT_ALL, NULL);
    talk_mic = microphone(talk);
    talk_icon = label(talk, "", &lv_font_montserrat_40, DARK);
    talk_text = label(talk, "", &lv_font_montserrat_18, DARK);
}

static lv_obj_t *picture(lv_obj_t *parent, const lv_image_dsc_t *image, int x, int y)
{
    lv_obj_t *p = lv_image_create(parent);
    lv_image_set_src(p, image);
    lv_obj_set_pos(p, x, y);
    return p;
}

// Sheila covers the Talk button. Touches pass through her to it, so pressing her interrupts her.
static void add_sheila(lv_obj_t *s)
{
    sheila = picture(s, &sheila_picture, W - SHEILA_SIZE, (H - SHEILA_SIZE) / 2);
    hand = picture(sheila, &sheila_hand[0], SHEILA_HAND_X, SHEILA_HAND_Y);
    eyes = picture(sheila, &sheila_eyes[0], SHEILA_EYES_X, SHEILA_EYES_Y);
    mouth = picture(sheila, &sheila_mouth[0], SHEILA_MOUTH_X, SHEILA_MOUTH_Y);
    lv_obj_t *pill = label(sheila, "Talk", &lv_font_montserrat_14, DARK);
    lv_obj_set_style_bg_color(pill, WATTLE, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(pill, 12, 0);
    lv_obj_set_style_pad_ver(pill, 4, 0);
    lv_obj_align(pill, LV_ALIGN_BOTTOM_RIGHT, -6, -6);
    lv_obj_add_flag(sheila, LV_OBJ_FLAG_HIDDEN);
}

static void show_face(void)
{
    // Setting the same picture again would still redraw it.
    if (lv_image_get_src(mouth) != &sheila_mouth[face.mouth]) lv_image_set_src(mouth, &sheila_mouth[face.mouth]);
    if (lv_image_get_src(eyes) != &sheila_eyes[face.eyes]) lv_image_set_src(eyes, &sheila_eyes[face.eyes]);
    if (lv_image_get_src(hand) != &sheila_hand[face.hand]) lv_image_set_src(hand, &sheila_hand[face.hand]);
}

static void animate(lv_timer_t *timer)
{
    if (!sheila || lv_obj_has_flag(sheila, LV_OBJ_FLAG_HIDDEN)) return;
    if (face_step(&face, lv_tick_get(), loudness())) show_face();
}

static void set_state(ui_state_t state)
{
    static const struct { const char *icon, *text; } look[] = {
        [UI_READY] = {"", "Talk"}  /* with the microphone */,
        [UI_LISTENING] = {LV_SYMBOL_STOP, "Listening"},
        [UI_THINKING] = {LV_SYMBOL_REFRESH, "Thinking"},
        [UI_SPEAKING] = {LV_SYMBOL_VOLUME_MAX, "Speaking"},
        [UI_BUSY] = {LV_SYMBOL_REFRESH, "Checking"},
    };
    if (!talk) return;
    if (sheila) {
        if (state == UI_SPEAKING && lv_obj_has_flag(sheila, LV_OBJ_FLAG_HIDDEN)) {
            face_start(&face, lv_tick_get());
            show_face();
        }
        lv_obj_set_flag(sheila, LV_OBJ_FLAG_HIDDEN, state != UI_SPEAKING);
        lv_obj_set_ext_click_area(talk, state == UI_SPEAKING ? 24 : 12);
    }
    bool quiet = state == UI_THINKING || state == UI_SPEAKING || state == UI_BUSY;
    lv_color_t fill = state == UI_LISTENING ? RED : quiet ? PANEL : WATTLE;
    lv_color_t ink = state == UI_LISTENING ? INK : quiet ? INK : DARK;
    lv_color_t ring = state == UI_LISTENING ? INK : state == UI_SPEAKING ? GREEN : quiet ? LINE : WATTLE;
    lv_obj_set_style_bg_color(talk, fill, 0);
    lv_obj_set_style_border_color(talk, ring, 0);
    lv_obj_set_style_text_color(talk_icon, ink, 0);
    lv_obj_set_style_text_color(talk_text, ink, 0);
    lv_obj_set_flag(talk_mic, LV_OBJ_FLAG_HIDDEN, state != UI_READY);
    lv_obj_set_flag(talk_icon, LV_OBJ_FLAG_HIDDEN, state == UI_READY);
    lv_label_set_text_static(talk_icon, look[state].icon);
    lv_label_set_text_static(talk_text, look[state].text);
}

void ui_state(ui_state_t state)
{
    lv_lock();
    set_state(state);
    lv_unlock();
}

void ui_digits(const char *title, const char *digits)
{
    char spaced[48] = "";
    for (size_t i = 0; digits[i] && i < 12; i++) {
        size_t n = strlen(spaced);
        snprintf(spaced + n, sizeof spaced - n, "%s%c", i == 0 ? "" : i % 4 == 0 ? "     " : "  ", digits[i]);
    }
    lv_lock();
    lv_obj_t *s = new_screen();
    lv_obj_set_pos(label(s, title, &lv_font_montserrat_18, QUIET), 20, 14);
    lv_obj_align(label(s, spaced, &lv_font_montserrat_40, INK), LV_ALIGN_LEFT_MID, 20, 0);
    lv_obj_t *hint = label(s, "Hold the button and read the numbers aloud, one at a time.", &lv_font_montserrat_14, QUIET);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 20, -14);
    add_talk_button(s);
    set_state(UI_READY);
    show(s);
    lv_unlock();
}

// --- models -----------------------------------------------------------------------

static void draw_logo(int tile)
{
    for (int i = 0; i < LOGOS; i++) {
        if (!tile_art[tile] || !logos[i].data || strcmp(logo_owner[i], shown_key[tile]) != 0) continue;
        lv_obj_clean(tile_art[tile]);
        lv_obj_set_style_bg_color(tile_art[tile], lv_color_white(), 0);
        lv_obj_t *image = lv_image_create(tile_art[tile]);
        lv_image_set_src(image, &logos[i]);
        lv_obj_set_size(image, 48, 48);
        lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CONTAIN);
        lv_obj_center(image);
    }
}

void ui_logo(int index, const uint8_t *png, size_t size)
{
    lv_lock();
    int slot = 0;
    while (slot < LOGOS && logos[slot].data) slot++;
    bool is_png = size > 24 && memcmp(png, "\x89PNG", 4) == 0;
    uint32_t w = is_png ? png[18] << 8 | png[19] : 0, h = is_png ? png[22] << 8 | png[23] : 0;
    if (slot < LOGOS && index < LOGOS && w && h && w <= 512 && h <= 512 && !png[16] && !png[17]) {
        logos[slot] = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RAW_ALPHA, .w = w, .h = h},
            .data_size = size, .data = png};
        snprintf(logo_owner[slot], sizeof logo_owner[0], "%s", shown_key[index]);
        draw_logo(index);
    }
    lv_unlock();
}

void ui_models(const ui_model_t *models, int count)
{
    lv_lock();
    lv_obj_t *s = new_screen();
    lv_obj_set_pos(label(s, "Who would you like to ask?", &lv_font_montserrat_18, INK), 16, 10);
    lv_obj_t *gear = button(s, LV_SYMBOL_SETTINGS, false, UI_SETTINGS, 0);
    lv_obj_set_style_min_height(gear, 0, 0);
    lv_obj_set_size(gear, 56, 36);
    lv_obj_align(gear, LV_ALIGN_TOP_RIGHT, -6, 3);
    lv_obj_t *row = box(s, W, H - 42);
    lv_obj_set_pos(row, 0, 42);
    lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(row, LV_DIR_HOR);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_hor(row, 10, 0);
    lv_obj_set_style_pad_column(row, 10, 0);
    for (int i = 0; i < count && i < LOGOS; i++) {
        const ui_model_t *m = &models[i];
        snprintf(shown_key[i], sizeof shown_key[0], "%s", m->key);
        lv_obj_t *tile = lv_button_create(row);
        lv_obj_set_size(tile, 168, 122);
        lv_obj_set_style_bg_color(tile, PANEL, 0);
        lv_obj_set_style_bg_color(tile, LINE, LV_STATE_PRESSED);
        lv_obj_set_style_shadow_width(tile, 0, 0);
        lv_obj_set_style_radius(tile, 12, 0);
        lv_obj_set_style_pad_all(tile, 10, 0);
        lv_obj_add_event_cb(tile, on_click, LV_EVENT_CLICKED, DATA(UI_PICK, i));

        lv_obj_t *art = box(tile, 56, 56);
        lv_obj_set_style_radius(art, 10, 0);
        lv_obj_set_style_bg_opa(art, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(art, LINE, 0);
        lv_obj_remove_flag(art, LV_OBJ_FLAG_CLICKABLE);
        char initial[2] = {m->vendor[0], 0};
        lv_obj_center(label(art, initial, &lv_font_montserrat_24, INK));
        tile_art[i] = art;

        lv_obj_align(label(tile, m->routing, &lv_font_montserrat_14, strcmp(m->routing, "AU") ? QUIET : GREEN),
                     LV_ALIGN_TOP_RIGHT, 0, 0);
        lv_obj_t *vendor = label(tile, m->vendor, &lv_font_montserrat_14, QUIET);
        lv_obj_set_pos(vendor, 64, 38);
        lv_label_set_long_mode(vendor, LV_LABEL_LONG_DOT);
        lv_obj_set_size(vendor, 84, 18);
        lv_obj_t *name = label(tile, m->name, &lv_font_montserrat_18, INK);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_size(name, 148, 40);
        lv_obj_set_pos(name, 0, 60);
        lv_obj_set_style_text_line_space(name, -2, 0);
        draw_logo(i);
    }
    show(s);
    lv_unlock();
}

// --- conversation -------------------------------------------------------------------

void ui_chat(const ui_model_t *model, const char *greeting)
{
    lv_lock();
    lv_obj_t *s = new_screen();
    lv_obj_t *back = button(s, LV_SYMBOL_LEFT, false, UI_BACK, 0);
    lv_obj_set_size(back, 52, 44);
    lv_obj_set_pos(back, 6, 4);
    lv_obj_t *up = button(s, LV_SYMBOL_PLUS, false, UI_VOLUME, 1);
    lv_obj_set_size(up, 52, 44);
    lv_obj_set_pos(up, 6, 72);
    lv_obj_t *down = button(s, LV_SYMBOL_MINUS, false, UI_VOLUME, -1);
    lv_obj_set_size(down, 52, 44);
    lv_obj_set_pos(down, 6, 122);

    lv_obj_t *name = label(s, model->name, &lv_font_montserrat_14, QUIET);
    lv_obj_set_pos(name, 70, 4);

    transcript = box(s, 396, H - 26);
    lv_obj_set_pos(transcript, 70, 24);
    lv_obj_add_flag(transcript, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(transcript, LV_DIR_VER);
    lv_obj_set_flex_flow(transcript, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(transcript, 6, 0);
    lv_obj_set_style_pad_bottom(transcript, 8, 0);
    you = label(transcript, "", &lv_font_montserrat_18, WATTLE);
    lv_obj_set_width(you, 388);
    lv_obj_add_flag(you, LV_OBJ_FLAG_HIDDEN);
    answer = label(transcript, greeting, &lv_font_montserrat_18, INK);
    lv_obj_set_width(answer, 388);
    answer_length = 0;
    answer_buffer[0] = 0;

    add_talk_button(s);
    add_sheila(s);
    set_state(UI_READY);
    show(s);
    lv_unlock();
}

static void scroll_to_end(void)
{
    lv_obj_update_layout(transcript);
    lv_obj_scroll_to_y(transcript, LV_COORD_MAX, LV_ANIM_OFF);
}

void ui_chat_you(const char *text)
{
    lv_lock();
    if (transcript) {
        lv_obj_remove_flag(you, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(you, text);
        answer_length = 0;
        answer_buffer[0] = 0;
        lv_label_set_text_static(answer, answer_buffer);
        scroll_to_end();
    }
    lv_unlock();
}

void ui_chat_answer(const char *text)
{
    lv_lock();
    if (transcript) {
        size_t n = strlen(text);
        if (n > ANSWER_MAX - 1 - answer_length) n = ANSWER_MAX - 1 - answer_length;
        memcpy(answer_buffer + answer_length, text, n);
        answer_length += n;
        answer_buffer[answer_length] = 0;
        lv_label_set_text_static(answer, answer_buffer);
        scroll_to_end();
    }
    lv_unlock();
}

void ui_toast(const char *text)
{
    lv_lock();
    lv_obj_clean(lv_layer_top());
    lv_obj_t *t = label(lv_layer_top(), text, &lv_font_montserrat_18, INK);
    lv_obj_set_style_bg_color(t, LINE, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(t, 16, 0);
    lv_obj_set_style_pad_ver(t, 8, 0);
    lv_obj_set_style_radius(t, 10, 0);
    lv_obj_set_style_max_width(t, 460, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, -40, 6);
    lv_obj_delete_delayed(t, 2500);
    lv_unlock();
}
