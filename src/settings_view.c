#include "settings_view.h"
#include "app.h"
#include "fs.h"
#include "library.h"
#include "text.h"
#include "textbox.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Logical units.
#define MARGIN 28.0f
#define COLUMN 820.0f // the widest that everything gets

static struct {
    TextBox box;
    const char *error; // about what is in the box, or NULL
    char usual[1200];  // the folder that an empty box stands for
} v;

void settings_view_open(void)
{
    const char *path = library_path();
    // Half a path would be another folder.
    textbox_set(&v.box, strlen(path) < sizeof v.box.text ? path : "");
    v.error = NULL;
    char *usual = fs_default_library();
    snprintf(v.usual, sizeof v.usual, "%s", usual ? usual : "");
    free(usual);
}

static void use_folder(void)
{
    v.error = app_use_library(v.box.text);
    plat_request_redraw();
}

void settings_view_draw(DrawList *list, float dt)
{
    (void)dt;
    list->background = BACKGROUND;
    float s = list->scale;
    float column = fmaxf(fminf((float)list->width / s - 2 * MARGIN, COLUMN), 60);
    float left = roundf(((float)list->width / s - column) / 2 * s), w = roundf(column * s);

    const char *back = "\xE2\x86\x90  Library";
    float x = left - 10 * s, y = 22 * s, h = 34 * s, back_w = text_width(back, 14 * s) + 20 * s;
    bool hover = ui_hover(x, y, back_w, h);
    if (hover)
        draw_quad(list, (Quad){.x = x, .y = y, .w = back_w, .h = h, .radius = 8 * s,
                               .color = CARD});
    text_draw(list, back, left, ui_baseline(y, h, 14 * s), 14 * s,
              hover ? TEXT_BRIGHT : TEXT_NORMAL, 0);
    if (ui_clicked(x, y, back_w, h)) {
        app_show_library();
        return;
    }

    text_draw(list, "Settings", left, 104 * s, 28 * s, TEXT_BRIGHT, w);
    text_draw(list, "Library folder", left, 146 * s, 16 * s, TEXT_BRIGHT, w);
    text_draw(list, "Your manga are in here, and this is where downloads go.", left, 168 * s,
              13 * s, TEXT_NORMAL, w);
    textbox_draw(list, &v.box, v.usual, left, roundf(184 * s), w, roundf(44 * s));
    if (ui_button(list, "Use this folder", left, roundf(240 * s))) {
        use_folder();
        return; // maybe another screen shows now
    }
    if (v.error) {
        float error_x = left + ui_button_width("Use this folder", s) + 14 * s;
        text_draw(list, v.error, error_x, ui_baseline(roundf(240 * s), MENU_BUTTON * s, 13 * s),
                  13 * s, 0xFFE8B98C, fmaxf(left + w - error_x, 1));
    }

    char usual[1300];
    snprintf(usual, sizeof usual, "Leave it empty for the usual one, %s", v.usual);
    const char *const notes[] = {
        usual,
        "This moves no files. To take your manga along, move their folder first and choose it "
        "here after that.",
        "Downloads that are not finished go on when you come back to the folder they are for.",
    };
    for (int i = 0; i < 3; i++)
        text_draw(list, notes[i], left, (300 + 20 * (float)i) * s, 13 * s, TEXT_DIM, w);
}

void settings_view_event(const Event *event)
{
    if (event->type == EVENT_PASTE && strlen(event->text) >= sizeof v.box.text) {
        v.error = "That is too long for a folder";
        return;
    }
    if (textbox_event(&v.box, event)) {
        v.error = NULL;
        return;
    }
    if (event->type != EVENT_KEY)
        return;
    if (event->key == KEY_ENTER)
        use_folder();
    else if (event->key == KEY_BACK)
        app_show_library();
}
