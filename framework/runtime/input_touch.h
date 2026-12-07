#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
static inline int input_touch_visible(void) { return 0; }
static inline void input_touch_layout(uint32_t w, uint32_t h, int open) { (void)w; (void)h; (void)open; }
static inline void input_touch_poll(uint64_t *b, int32_t l[2], int32_t r[2]) {
    *b = 0; l[0] = l[1] = r[0] = r[1] = 0;
}
static inline void input_touch_draw(void) {}
#else
typedef union SDL_Event SDL_Event;
int input_touch_visible(void);
void input_touch_layout(uint32_t w, uint32_t h, int menu_open);
void input_touch_event(const SDL_Event *e);
void input_touch_reset(void);
void input_touch_poll(uint64_t *buttons, int32_t left[2], int32_t right[2]);
void input_touch_draw(void);
int input_touch_selftest(void);
#endif

#ifdef __cplusplus
}
#endif
