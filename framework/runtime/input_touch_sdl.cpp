#include <math.h>
#include <string.h>

#include <SDL3/SDL.h>
#include "imgui.h"

extern "C" {
#include "input_map.h"
#include "input_touch.h"
#include "platform/platform.h"
#include "ui/menu.h"
}

// Android's touch controls live in the swapchain overlay, not in Java: normalized SDL finger events and ImGui share
// the window's pixel coordinates. A finger owns the control it landed on until release, so buttons, the D-pad and both
// sticks work together. The D-pad and sticks instead follow that finger's current position.
enum { TC_MENU = 1, TC_STICK_L, TC_STICK_R, TC_DPAD, TC_IMGUI, TC_BUTTON = 16 };
enum { MAX_FINGERS = 10, MAX_CONTROLS = 20 };

typedef struct {
    int id;
    float x, y, r;
    const char *label;
    uint64_t bit;
} TouchControl;

typedef struct {
    int used, control, primary;
    SDL_TouchID touch;
    SDL_FingerID finger;
    float x, y;
} TouchFinger;

static PlatMutex touch_lock = PLAT_MUTEX_INIT;
static TouchControl controls[MAX_CONTROLS];
static int control_count, view_w, view_h, menu_open;
static TouchFinger fingers[MAX_FINGERS];

int input_touch_visible(void) {
#ifdef __ANDROID__
    return 1;
#else
    return 0;
#endif
}

static void add_control(int id, float x, float y, float r, const char *label, uint64_t bit) {
    if (control_count < MAX_CONTROLS) controls[control_count++] = {id, x, y, r, label, bit};
}

// Under touch_lock.
static void layout_locked(void) {
    control_count = 0;
    float w = (float)view_w, h = (float)view_h, s = h / 1080.0f;
    if (menu_open) {
        add_control(TC_MENU, w - 78 * s, 78 * s, 58 * s, "BACK", 0);
        return;
    }
    add_control(TC_MENU, w * 0.5f, 168 * s, 50 * s, "MENU", 0);
    add_control(TC_BUTTON, w * 0.5f - 100 * s, 72 * s, 43 * s, "-", 1ull << B_MINUS);
    add_control(TC_BUTTON, w * 0.5f + 100 * s, 72 * s, 43 * s, "+", 1ull << B_PLUS);
    add_control(TC_BUTTON, 72 * s, 72 * s, 54 * s, "L", 1ull << B_L);
    add_control(TC_BUTTON, 202 * s, 72 * s, 54 * s, "ZL", 1ull << B_ZL);
    add_control(TC_BUTTON, w - 72 * s, 72 * s, 54 * s, "R", 1ull << B_R);
    add_control(TC_BUTTON, w - 202 * s, 72 * s, 54 * s, "ZR", 1ull << B_ZR);
    add_control(TC_BUTTON, 180 * s, h - 414 * s, 43 * s, "L3", 1ull << B_STICK_L);
    add_control(TC_BUTTON, w - 540 * s, h - 414 * s, 43 * s, "R3", 1ull << B_STICK_R);
    float ax = w - 200 * s, ay = h - 190 * s;
    add_control(TC_BUTTON, ax + 80 * s, ay, 56 * s, "A", 1ull << B_A);
    add_control(TC_BUTTON, ax, ay + 80 * s, 56 * s, "B", 1ull << B_B);
    add_control(TC_BUTTON, ax, ay - 80 * s, 56 * s, "X", 1ull << B_X);
    add_control(TC_BUTTON, ax - 80 * s, ay, 56 * s, "Y", 1ull << B_Y);
    add_control(TC_STICK_L, 180 * s, h - 190 * s, 135 * s, NULL, 0);
    add_control(TC_STICK_R, w - 540 * s, h - 190 * s, 135 * s, NULL, 0);
    add_control(TC_DPAD, 480 * s, h - 190 * s, 140 * s, NULL, 0);
}

static int finger_slot(SDL_TouchID touch, SDL_FingerID finger) {
    for (int i = 0; i < MAX_FINGERS; i++)
        if (fingers[i].used && fingers[i].touch == touch && fingers[i].finger == finger) return i;
    return -1;
}

static int hit_control(float x, float y) {
    float px = x * view_w, py = y * view_h;
    for (int i = control_count - 1; i >= 0; i--) {
        const TouchControl *c = &controls[i];
        float dx = px - c->x, dy = py - c->y;
        if (dx * dx + dy * dy <= c->r * c->r) return c->id == TC_BUTTON ? (int)(TC_BUTTON + i) : c->id;
    }
    return 0;
}

static int control_index(int control) {
    if (control >= TC_BUTTON && control < TC_BUTTON + control_count) return control - TC_BUTTON;
    for (int i = 0; i < control_count; i++) if (controls[i].id == control) return i;
    return -1;
}

void input_touch_layout(uint32_t w, uint32_t h, int open) {
    int release_mouse = 0;
    plat_mutex_lock(&touch_lock);
    int changed = menu_open != !!open;
    if (changed) {
        for (int i = 0; i < MAX_FINGERS; i++) release_mouse |= fingers[i].used && fingers[i].primary;
        memset(fingers, 0, sizeof fingers);
    }
    view_w = (int)w; view_h = (int)h; menu_open = !!open;
    layout_locked();
    plat_mutex_unlock(&touch_lock);
    if (release_mouse) menu_event_mouse_button(0, 0);
}

void input_touch_reset(void) {
    int release_mouse = 0;
    plat_mutex_lock(&touch_lock);
    for (int i = 0; i < MAX_FINGERS; i++) release_mouse |= fingers[i].used && fingers[i].primary;
    memset(fingers, 0, sizeof fingers);
    plat_mutex_unlock(&touch_lock);
    if (release_mouse) menu_event_mouse_button(0, 0);
}

void input_touch_event(const SDL_Event *e) {
    if (!input_touch_visible()) return;
    if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        input_touch_reset();
        return;
    }
    bool down = e->type == SDL_EVENT_FINGER_DOWN;
    bool motion = e->type == SDL_EVENT_FINGER_MOTION;
    bool up = e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED;
    if (!down && !motion && !up) return;
    if (!view_w || !view_h) {
        int w = 0, h = 0;
        SDL_Window *win = SDL_GetWindowFromID(e->tfinger.windowID);
        if (win && SDL_GetWindowSizeInPixels(win, &w, &h)) input_touch_layout((uint32_t)w, (uint32_t)h, menu_is_open());
        if (!view_w || !view_h) return;
    }
    int toggle = 0, mouse = -1;
    float x = e->tfinger.x, y = e->tfinger.y;
    plat_mutex_lock(&touch_lock);
    int slot = finger_slot(e->tfinger.touchID, e->tfinger.fingerID);
    if (down) {
        if (slot < 0) {
            for (int i = 0; i < MAX_FINGERS; i++) if (!fingers[i].used && slot < 0) slot = i;
        }
        if (slot >= 0) {
            int control = hit_control(x, y);
            if (menu_open && !control) control = TC_IMGUI;
            if (control) {
                TouchFinger *f = &fingers[slot];
                *f = (TouchFinger){1, control, 0, e->tfinger.touchID, e->tfinger.fingerID, x, y};
                if (control == TC_MENU) toggle = 1;
                else if (control == TC_IMGUI) {
                    int have_primary = 0;
                    for (int i = 0; i < MAX_FINGERS; i++)
                        if (i != slot && fingers[i].used && fingers[i].primary) have_primary = 1;
                    if (!have_primary) { f->primary = 1; mouse = 1; }
                }
            }
        }
    } else if (slot >= 0) {
        TouchFinger *f = &fingers[slot];
        f->x = x; f->y = y;
        if (up) {
            if (f->primary) mouse = 0;
            memset(f, 0, sizeof *f);
        } else if (f->primary) mouse = 2;
    }
    plat_mutex_unlock(&touch_lock);
    if (mouse >= 0) {
        menu_event_mouse_pos(x * view_w, y * view_h);
        if (mouse != 2) menu_event_mouse_button(0, mouse);
    }
    if (toggle) menu_toggle();
}

static void stick_sample(const TouchFinger *f, const TouchControl *c, int32_t out[2]) {
    float dx = (f->x * view_w - c->x) / c->r, dy = (f->y * view_h - c->y) / c->r;
    float len = sqrtf(dx * dx + dy * dy);
    if (len > 1) { dx /= len; dy /= len; }
    if (len < 0.12f) dx = dy = 0;
    out[0] = (int32_t)(dx * 32767);
    out[1] = (int32_t)(-dy * 32767);
}

void input_touch_poll(uint64_t *buttons, int32_t left[2], int32_t right[2]) {
    *buttons = 0; left[0] = left[1] = right[0] = right[1] = 0;
    plat_mutex_lock(&touch_lock);
    if (!menu_open) {
        for (int i = 0; i < MAX_FINGERS; i++) {
            const TouchFinger *f = &fingers[i];
            if (!f->used) continue;
            int ci = control_index(f->control);
            if (ci < 0) continue;
            const TouchControl *c = &controls[ci];
            if (f->control >= TC_BUTTON) *buttons |= c->bit;
            else if (f->control == TC_STICK_L) stick_sample(f, c, left);
            else if (f->control == TC_STICK_R) stick_sample(f, c, right);
            else if (f->control == TC_DPAD) {
                float dx = (f->x * view_w - c->x) / c->r, dy = (f->y * view_h - c->y) / c->r;
                if (dx < -0.25f) *buttons |= 1ull << B_LEFT;
                if (dx > 0.25f) *buttons |= 1ull << B_RIGHT;
                if (dy < -0.25f) *buttons |= 1ull << B_UP;
                if (dy > 0.25f) *buttons |= 1ull << B_DOWN;
            }
        }
    }
    plat_mutex_unlock(&touch_lock);
}

static void text_center(ImDrawList *dl, float x, float y, const char *text, ImU32 color) {
    ImVec2 size = ImGui::CalcTextSize(text);
    dl->AddText(ImVec2(x - size.x * 0.5f, y - size.y * 0.5f), color, text);
}

void input_touch_draw(void) {
    TouchControl cs[MAX_CONTROLS];
    TouchFinger fs[MAX_FINGERS];
    plat_mutex_lock(&touch_lock);
    int n = control_count, w = view_w, h = view_h;
    memcpy(cs, controls, sizeof cs);
    memcpy(fs, fingers, sizeof fs);
    plat_mutex_unlock(&touch_lock);
    if (!n) return;
    float s = h / 1080.0f;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    for (int i = 0; i < n; i++) {
        const TouchControl *c = &cs[i];
        const TouchFinger *held = NULL;
        for (int j = 0; j < MAX_FINGERS; j++) {
            int match = c->id == TC_BUTTON ? fs[j].control == TC_BUTTON + i : fs[j].control == c->id;
            if (fs[j].used && match) { held = &fs[j]; break; }
        }
        ImU32 fill = held ? IM_COL32(70, 190, 230, 190) : IM_COL32(20, 28, 38, 115);
        ImU32 edge = IM_COL32(235, 245, 255, held ? 220 : 105);
        if (c->id == TC_DPAD) {
            dl->AddCircleFilled(ImVec2(c->x, c->y), c->r, fill);
            dl->AddCircle(ImVec2(c->x, c->y), c->r, edge, 0, 2.0f);
            text_center(dl, c->x, c->y - 76 * s, "^", IM_COL32_WHITE);
            text_center(dl, c->x, c->y + 76 * s, "v", IM_COL32_WHITE);
            text_center(dl, c->x - 76 * s, c->y, "<", IM_COL32_WHITE);
            text_center(dl, c->x + 76 * s, c->y, ">", IM_COL32_WHITE);
            continue;
        }
        if (c->id == TC_STICK_L || c->id == TC_STICK_R) {
            float kx = c->x, ky = c->y;
            if (held) {
                float dx = held->x * w - c->x, dy = held->y * h - c->y;
                float len = sqrtf(dx * dx + dy * dy);
                if (len > c->r) { dx *= c->r / len; dy *= c->r / len; }
                kx += dx; ky += dy;
            }
            dl->AddCircleFilled(ImVec2(c->x, c->y), c->r, fill);
            dl->AddCircle(ImVec2(c->x, c->y), c->r, edge, 0, 2.0f);
            dl->AddCircleFilled(ImVec2(kx, ky), 57 * s, IM_COL32(220, 235, 245, held ? 210 : 115));
            dl->AddCircle(ImVec2(kx, ky), 57 * s, edge, 0, 2.0f);
            continue;
        }
        dl->AddCircleFilled(ImVec2(c->x, c->y), c->r, fill);
        dl->AddCircle(ImVec2(c->x, c->y), c->r, edge, 0, 2.0f);
        text_center(dl, c->x, c->y, c->label, IM_COL32(245, 250, 255, 235));
    }
}

static void test_event(Uint32 type, SDL_FingerID id, float x, float y) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = type; e.tfinger.touchID = 1; e.tfinger.fingerID = id; e.tfinger.x = x; e.tfinger.y = y;
    input_touch_event(&e);
}

int input_touch_selftest(void) {
#ifdef __ANDROID__
    input_touch_layout(1920, 1080, 0);
    uint64_t b; int32_t l[2], r[2];
    test_event(SDL_EVENT_FINGER_DOWN, 1, 180.0f / 1920, 890.0f / 1080);  // left stick
    test_event(SDL_EVENT_FINGER_DOWN, 2, 1800.0f / 1920, 890.0f / 1080); // A, simultaneously
    input_touch_poll(&b, l, r);
    int ok = (b & (1ull << B_A)) != 0;
    test_event(SDL_EVENT_FINGER_MOTION, 1, 315.0f / 1920, 890.0f / 1080);
    input_touch_poll(&b, l, r);
    ok &= l[0] == 32767 && l[1] == 0 && (b & (1ull << B_A));
    test_event(SDL_EVENT_FINGER_UP, 1, 315.0f / 1920, 890.0f / 1080);
    input_touch_poll(&b, l, r);
    ok &= l[0] == 0 && l[1] == 0 && (b & (1ull << B_A));
    test_event(SDL_EVENT_FINGER_DOWN, 3, 570.0f / 1920, 800.0f / 1080); // D-pad up + right
    input_touch_poll(&b, l, r);
    ok &= (b & (1ull << B_UP)) && (b & (1ull << B_RIGHT)) && (b & (1ull << B_A));
    test_event(SDL_EVENT_FINGER_CANCELED, 3, 570.0f / 1920, 800.0f / 1080);
    test_event(SDL_EVENT_FINGER_UP, 2, 1800.0f / 1920, 890.0f / 1080);
    input_touch_poll(&b, l, r);
    ok &= b == 0;
    input_touch_reset();
    return ok;
#else
    return 1;
#endif
}
