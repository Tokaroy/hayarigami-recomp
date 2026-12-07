// From framework/: clang++ -I runtime tools/dlss_no_sdk_test.c runtime/vk_dlss.cpp -o ../build/dlss-no-sdk-test.exe
// Omit SDK include directories to exercise the fallback. Run the resulting executable.
#include "vk_dlss.h"
int main(void) { vk_dlss_fg_tick(); return vk_dlss_fg_on(); }
