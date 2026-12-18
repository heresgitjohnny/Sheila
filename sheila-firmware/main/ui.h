// Every screen. Uses only LVGL, so it also runs on a computer for testing.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    UI_OK,         // the button on a message screen
    UI_BACK,
    UI_PICK,       // index: list row or model tile
    UI_TEXT,       // text: what was typed
    UI_SETTINGS,
    UI_VOLUME,     // index: -1 or 1
    UI_TALK_DOWN,
    UI_TALK_UP,
} ui_event_type_t;

typedef struct {
    ui_event_type_t type;
    int index;
    char text[128];
} ui_event_t;

typedef enum { UI_TYPE_TEXT, UI_TYPE_PASSWORD, UI_TYPE_CODE } ui_entry_t;
typedef enum { UI_READY, UI_LISTENING, UI_THINKING, UI_SPEAKING, UI_BUSY } ui_state_t;

typedef struct {
    char key[40], vendor[32], name[48], routing[8];
    char *logo_url;
} ui_model_t;

typedef void (*ui_callback_t)(const ui_event_t *event);

void ui_init(ui_callback_t callback, int (*loudness)(void));  // loudness: of Sheila's voice, to move her mouth
void ui_message(const char *title, const char *detail, const char *button);  // detail and button can be NULL
void ui_target(int x, int y, const char *text);  // a spot to tap, for calibration
void ui_list(const char *title, const char *const *rows, int count, bool back);
void ui_entry(const char *title, ui_entry_t type, const char *initial, bool back);
void ui_digits(const char *title, const char *digits);
void ui_models(const ui_model_t *models, int count);
void ui_logo(int index, const uint8_t *png, size_t size);  // keeps png
void ui_chat(const ui_model_t *model, const char *greeting);
void ui_chat_you(const char *text);      // replaces your words
void ui_chat_answer(const char *text);   // adds to Sheila's words
void ui_state(ui_state_t state);         // for the chat and digits screens
void ui_toast(const char *text);
