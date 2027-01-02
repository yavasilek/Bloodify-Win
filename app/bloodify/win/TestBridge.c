// CI only. Exercise the real player pipes with a test feed in a disposable folder.
#include <windows.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VERSION "0"
#define WIN_SUFFIX "-test"
static uint64_t give(const wchar_t *s, uint8_t *out, size_t room) { return 0; }
#include "update.h"

static bool receive(const char *expected) {
    uint8_t line[128] = {0};
    for (int i = 0; i < 600; i++) {
        uint64_t n = bl_update_read(line, sizeof line);
        if (!update_out) break;
        if (n) return n == strlen(expected) && !memcmp(line, expected, n);
        Sleep(25);
    }
    return false;
}

int main(void) {
    bl_update_send(1, 1);
    if (!receive("available:0.3.0-win.10")) return 1;
    bl_update_send(2, 1);
    if (!receive("ready")) return 2;
    bl_update_send(0, 1);
    puts("Player / hidden helper pipe check passed");
    return 0;
}
