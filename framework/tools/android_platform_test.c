// Link with runtime/platform/linux.c using -ffunction-sections -Wl,--gc-sections.
#include "platform.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static const char *storage;
const char *SDL_GetAndroidInternalStoragePath(void) { return storage; }

static PlatFiber *root, *fiber;

static unsigned fpcr(void) {
    unsigned long value;
    __asm__ volatile("mrs %0, fpcr" : "=r"(value));
    return (unsigned)value;
}

static void set_fpcr(unsigned value) {
    __asm__ volatile("msr fpcr, %0" :: "r"((unsigned long)value) : "memory");
}

static void fiber_main(void *arg) {
    int *phase = arg;
    assert(!(fpcr() & (3u << 22)));
    set_fpcr(2u << 22);
    *phase = 1;
    plat_fiber_switch(root);
    assert((fpcr() & (3u << 22)) == (2u << 22));
    *phase = 2;
    plat_fiber_switch(root);
    assert(0);
}

static void wait_for_release(void *arg) {
    int *release = arg;
    while (!__atomic_load_n(release, __ATOMIC_ACQUIRE)) plat_sleep_ns(1000000);
}

int main(void) {
    char path[128];
    assert(!plat_exe_path(path, sizeof path));
    storage = "/data/user/0/test/files";
    assert(!plat_exe_path(path, 0) && !plat_exe_path(path, 1));
    assert(plat_exe_path(path, sizeof path));
    assert(!strcmp(path, "/data/user/0/test/files/haya"));
    unsetenv("TMPDIR");
    assert(plat_temp_dir(path, sizeof path) && !strcmp(path, storage));
    int release = 0, phase = 0;
    PlatThread *worker = plat_thread_new(wait_for_release, &release, "platform-test");
    assert(worker && !plat_thread_join_ns(worker, 1000000));
    __atomic_store_n(&release, 1, __ATOMIC_RELEASE);
    assert(plat_thread_join_ns(worker, 2000000000));
    root = plat_fiber_self();
    assert((fiber = plat_fiber_new(1u << 20, fiber_main, &phase)));
    set_fpcr(1u << 22);
    plat_fiber_switch(fiber);
    assert(phase == 1 && (fpcr() & (3u << 22)) == (1u << 22));
    plat_fiber_switch(fiber);
    assert(phase == 2 && (fpcr() & (3u << 22)) == (1u << 22));
    set_fpcr(0);
    plat_fiber_free(fiber);
    plat_fiber_unself();
    puts("Android ARM64 platform test passed");
    return 0;
}
