// A calculator: the kind on a phone. Type a number, an operator, another
// number; = or the next operator shows the result. % is a percentage of the
// first number when adding or subtracting (200 + 10 % = 220), a hundredth
// otherwise. Works on every screen size; drawn on the top layer, over the
// dashboard, until the close button.
#include "calc.h"
#include "ui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define C_BG     0x15171a
#define C_KEY    0x2a2f35
#define C_OP     0x5a4313
#define C_ACCENT 0xf5a623
#define C_MUTED  0xb0b0b0
#define MAX_DIGITS 15

static lv_obj_t *s_scr, *s_disp, *s_expr;
static char s_entry[MAX_DIGITS + 4] = "0";   // what is being typed, or the last result
static double s_acc;                         // the first number of a sum
static char s_op;                            // + - x /, or 0
static bool s_fresh = true;                  // the next digit starts a new number
static bool s_err;

static const char *MAP[] = {
    "C", "+/-", "%", "/", "\n",
    "7", "8", "9", "x", "\n",
    "4", "5", "6", "-", "\n",
    "1", "2", "3", "+", "\n",
    "0", ".", LV_SYMBOL_BACKSPACE, "=", "",
};

static void fmt(double v, char *out, size_t n)
{
    if (!isfinite(v)) { snprintf(out, n, "Error"); return; }
    snprintf(out, n, "%.10g", v);
    if (!strcmp(out, "-0")) snprintf(out, n, "0");
}

static double apply(double a, char op, double b)
{
    switch (op) {
    case '+': return a + b;
    case '-': return a - b;
    case 'x': return a * b;
    case '/': return b == 0 ? NAN : a / b;
    default:  return b;
    }
}

static void show(void)
{
    lv_label_set_text(s_disp, s_err ? "Error" : s_entry);
    if (s_op && !s_err) {
        char a[32];
        fmt(s_acc, a, sizeof(a));
        lv_label_set_text_fmt(s_expr, "%s %c", a, s_op);
    } else {
        lv_label_set_text(s_expr, "");
    }
}

static void reset(void)
{
    snprintf(s_entry, sizeof(s_entry), "0");
    s_acc = 0;
    s_op = 0;
    s_fresh = true;
    s_err = false;
}

static void result(double v)
{
    if (!isfinite(v)) { s_err = true; return; }
    fmt(v, s_entry, sizeof(s_entry));
}

static void key(const char *k)
{
    if (s_err && strcmp(k, "C")) reset();
    const double cur = atof(s_entry);
    if (k[0] >= '0' && k[0] <= '9' && !k[1]) {
        if (s_fresh || !strcmp(s_entry, "0")) { snprintf(s_entry, sizeof(s_entry), "%s", k); s_fresh = false; }
        else if (strlen(s_entry) < MAX_DIGITS) strcat(s_entry, k);
    } else if (!strcmp(k, ".")) {
        if (s_fresh) { snprintf(s_entry, sizeof(s_entry), "0."); s_fresh = false; }
        else if (!strchr(s_entry, '.') && strlen(s_entry) < MAX_DIGITS) strcat(s_entry, ".");
    } else if (!strcmp(k, "C")) {
        reset();
    } else if (!strcmp(k, "+/-")) {
        if (s_entry[0] == '-') memmove(s_entry, s_entry + 1, strlen(s_entry));
        else if (strcmp(s_entry, "0") && strlen(s_entry) < MAX_DIGITS) {
            memmove(s_entry + 1, s_entry, strlen(s_entry) + 1);
            s_entry[0] = '-';
        }
    } else if (!strcmp(k, "%")) {
        result(s_op == '+' || s_op == '-' ? s_acc * cur / 100 : cur / 100);
        s_fresh = true;
    } else if (!strcmp(k, LV_SYMBOL_BACKSPACE)) {
        if (!s_fresh) {
            s_entry[strlen(s_entry) - 1] = 0;
            if (!s_entry[0] || !strcmp(s_entry, "-")) snprintf(s_entry, sizeof(s_entry), "0");
        }
    } else if (!strcmp(k, "=")) {
        if (s_op) { result(apply(s_acc, s_op, cur)); s_op = 0; }
        s_fresh = true;
    } else {                            // + - x /
        if (s_op && !s_fresh) { s_acc = apply(s_acc, s_op, cur); result(s_acc); }
        else if (!s_op) s_acc = cur;
        if (!s_err) s_op = k[0];
        s_fresh = true;
    }
    show();
}

static void on_key(lv_event_t *e)
{
    lv_obj_t *m = lv_event_get_target(e);
    const uint32_t id = lv_buttonmatrix_get_selected_button(m);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
    key(lv_buttonmatrix_get_button_text(m, id));
}

static void on_close(lv_event_t *e)
{
    lv_obj_delete(s_scr);
    s_scr = NULL;
}

void calc_open(void)
{
    if (s_scr) return;
    reset();
    s_scr = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, PX(6), 0);
    lv_obj_set_style_pad_row(s_scr, PX(4), 0);
    lv_obj_set_flex_flow(s_scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);       // nothing under it gets the taps
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // The top row: close on the left, the sum so far and the number on the right.
    lv_obj_t *top = lv_obj_create(s_scr);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *close = lv_button_create(top);
    lv_obj_set_style_bg_color(close, lv_color_hex(C_KEY), 0);
    lv_obj_set_style_pad_all(close, PX(8), 0);
    lv_obj_t *x = lv_label_create(close);
    lv_label_set_text(x, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(x, UI.body, 0);
    lv_obj_align(close, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_event_cb(close, on_close, LV_EVENT_CLICKED, NULL);

    s_expr = lv_label_create(top);
    lv_obj_set_style_text_font(s_expr, UI.body, 0);
    lv_obj_set_style_text_color(s_expr, lv_color_hex(C_MUTED), 0);
    lv_obj_align(s_expr, LV_ALIGN_TOP_RIGHT, 0, 0);
    s_disp = lv_label_create(top);
    lv_obj_set_style_text_font(s_disp, UI.h >= 400 ? UI.huge : UI.big, 0);
    lv_obj_set_style_text_color(s_disp, lv_color_white(), 0);
    lv_obj_align(s_disp, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_height(top, lv_font_get_line_height(UI.body) + lv_font_get_line_height(UI.h >= 400 ? UI.huge : UI.big));

    lv_obj_t *m = lv_buttonmatrix_create(s_scr);
    lv_buttonmatrix_set_map(m, MAP);
    lv_obj_set_width(m, LV_PCT(100));
    lv_obj_set_flex_grow(m, 1);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);
    lv_obj_set_style_pad_gap(m, PX(4), 0);
    lv_obj_set_style_bg_color(m, lv_color_hex(C_KEY), LV_PART_ITEMS);
    lv_obj_set_style_text_color(m, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_text_font(m, UI.mid, LV_PART_ITEMS);
    lv_obj_set_style_radius(m, PX(6), LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(m, 0, LV_PART_ITEMS);
    // The operators and = stand out: shown "checked", in amber.
    lv_obj_set_style_bg_color(m, lv_color_hex(C_OP), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(C_ACCENT), LV_PART_ITEMS | LV_STATE_CHECKED);
    static const uint8_t ops[] = { 3, 7, 11, 15, 19 };      // / x - + =
    for (size_t i = 0; i < sizeof(ops); i++) lv_buttonmatrix_set_button_ctrl(m, ops[i], LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_add_event_cb(m, on_key, LV_EVENT_VALUE_CHANGED, NULL);
    show();
}
