// Build with the Android NDK: clang native_smoke.c -ldl -o native_smoke
// Run: native_smoke /absolute/libhaya_xlate.so EXPECTED_HEX /writable/smoke-directory
// Synthetic vertex shader only; no game data or Java host required.
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef int (*translate_fn)(const char *, const char *, char *, int);
typedef int (*identity_fn)(char *, int);

int main(int argc, char **argv) {
    assert(argc == 4 && strlen(argv[2]) == 64);
    const char *root = argv[3];
    assert(!strchr(root, '"') && !strchr(root, 92));
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    translate_fn translate = (translate_fn)dlsym(library, "xlate_translate_json");
    identity_fn identity = (identity_fn)dlsym(library, "xlate_identity_hex");
    assert(translate && identity);
    char hex[66];
    memset(hex, 'X', sizeof(hex));
    assert(identity(NULL, 65) == -1 && identity(hex, 64) == -1 && hex[0] == 'X');
    assert(identity(hex, 65) == 0 && hex[64] == 0 && hex[65] == 'X');
    assert(strcmp(hex, argv[2]) == 0 && strspn(hex, "0123456789abcdef") == 64);
    char error[512];
    const char *bad[] = { "{", "{}", "{\"job\":{}}", "{\"job\":{\"key\":\"../escape\"}}", "{\"job\":{\"key\":\"two/path\"}}" };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        error[0] = 0;
        assert(translate(bad[i], root, error, sizeof(error)) == -1 && error[0]);
        if (i >= 2) assert(strstr(error, "key"));
    }
    assert(translate(NULL, root, error, sizeof(error)) == -1);
    assert(translate("{}", NULL, error, sizeof(error)) == -1);
    assert(translate("{}", "", error, sizeof(error)) == -1);
    char tiny = 'X';
    assert(translate("{}", root, &tiny, 1) == -1 && tiny == 0);
    assert(mkdir(root, 0700) == 0 || errno == EEXIST);
    char code[2048], request[4096], output[2048];
    assert(snprintf(code, sizeof(code), "%s/shader.bin", root) < (int)sizeof(code));
    FILE *f = fopen(code, "wb");
    assert(f);
    uint32_t header[20] = {2 | (3 << 5) | (1 << 10)};
    uint64_t words[] = {UINT64_C(0x001F8000FC0007E0), UINT64_C(0xE30000000007000F), 0, 0};
    assert(fwrite(header, sizeof(header), 1, f) == 1 && fwrite(words, sizeof(words), 1, f) == 1);
    assert(fclose(f) == 0);
    assert(snprintf(request, sizeof(request), "{\"job\":{\"key\":\"native-smoke_1\",\"stage\":\"vs\",\"code\":\"%s\",\"debug\":false},\"out\":\"/proc/ignored-envelope-output\"}", code) < (int)sizeof(request));
    if (translate(request, root, error, sizeof(error))) { fprintf(stderr, "%s\n", error); return 1; }
    assert(error[0] == 0);
    assert(snprintf(output, sizeof(output), "%s/native-smoke_1.spv", root) < (int)sizeof(output));
    f = fopen(output, "rb");
    uint32_t magic = 0;
    assert(f && fread(&magic, sizeof(magic), 1, f) == 1 && magic == 0x07230203);
    assert(fclose(f) == 0);
    printf("PASS identity=%s envelope=override keys=confined errors=rejected synthetic=SPIR-V\n", hex);
    return 0;
}
