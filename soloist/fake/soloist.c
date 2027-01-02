// A pretended Soloist: the same words on the command line, in its folder, in its log and on its WebSocket, as Spotify's
// docs and the real program's `--help` give them. SOLO in the environment is its manner for a test.
#ifdef _WIN32
#include "unix.h"
#else
#include <CommonCrypto/CommonDigest.h>
#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
static void sha1(const char *p, size_t n, unsigned char *d) {
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CC_SHA1(p, n, d);
}
static int is_locked(const char *p) { return flock(open(p, O_CREAT | O_RDWR, 0666), LOCK_EX | LOCK_NB); }
#define PLATFORM "macos/aarch64"
#endif

#ifndef BUILD
#define BUILD (time(NULL) / 86400 * 86400)
#endif
static char data[1024], uri[256] = "", context[256] = "";
static const char *manner;
static int line = -1, in, playing, active, volume = 40, at;
static volatile sig_atomic_t over;
static void bye(int s) { (void)s; if (strcmp(manner, "deaf")) over = 1; }
static const char *file(const char *name) { static char p[2048]; snprintf(p, sizeof p, "%s/%s", data, name); return p; }
static void put(const char *name, const char *text) { FILE *f = fopen(file(name), "w"); if (!f) exit(1); fputs(text, f); fclose(f); }
static int is(const char *m) { return !strcmp(manner, m); }

static void say(const char *t) {
    unsigned char h[4] = {0x81};
    size_t n = strlen(t), k = 2;
    if (line < 0) return;
    if (n < 126) h[1] = n; else { h[1] = 126; h[2] = n >> 8; h[3] = n; k = 4; }
    write(line, h, k); write(line, t, n);
}
static void auth(void) { char b[200]; snprintf(b, sizeof b, "{\"type\":\"auth_state\",\"logged_in\":%s,\"is_active\":%s,\"device_name\":\"x\"}", in ? "true" : "false", active ? "true" : "false"); say(b); }
static void state(void) {
    struct timeval t; gettimeofday(&t, NULL);
    char b[3000];
    snprintf(b, sizeof b, "{\"type\":\"playback_state\",\"status\":\"%s\",\"audio_quality\":{\"tier\":\"lossless\",\"source_bit_depth\":24},\"item\":{\"uri\":\"%s\",\"entity_type\":\"track\",\"decorations\":{\"identity\":{\"name\":\"Söng \\\"1\\\"\"},\"visual_identity\":{\"cover\":[{\"url\":\"https://i/s\",\"size\":\"small\"},{\"url\":\"https://i/l\",\"size\":\"large\"},{\"url\":\"https://i/x\",\"size\":\"xlarge\"}]},\"parent\":{\"entity\":{\"decorations\":{\"identity\":{\"name\":\"Album\"}}}},\"creators\":[{\"entity\":{\"decorations\":{\"identity\":{\"name\":\"A\"}}}},{\"entity\":{\"decorations\":{\"identity\":{\"name\":\"B\"}}}}],\"playback\":{\"duration_ms\":210000}}},\"context\":{\"uri\":\"%s\"},\"position\":{\"position_ms\":%d,\"timestamp_ms\":%lld,\"speed\":%s},\"volume\":%d,\"is_active\":%s,\"options\":{\"shuffle\":false,\"repeat\":\"off\"}}",
        playing ? "playing" : *uri ? "paused" : "idle", uri, context, at, t.tv_sec * 1000LL + t.tv_usec / 1000, playing ? "1.0" : "0.0", volume, active ? "true" : "false");
    say(b);
}
static int has(const char *m, const char *w) { return strstr(m, w) != NULL; }
static int number(const char *m, const char *name) { const char *p = strstr(m, name); return p ? atoi(p + strlen(name)) : -1; }
static void heard(const char *m) {
    FILE *f = fopen(file("heard"), "a"); fprintf(f, "%s\n", m); fclose(f);
    if (!in) { say("{\"type\":\"error\",\"message\":\"command requires authentication\"}"); return; }
    const char *u = strstr(m, "\"uri\":\"");
    if (has(m, "\"play\"")) {
        if (has(m, "crash")) { if (has(m, "crash-now")) raise(SIGKILL); abort(); }
        if (u) { sscanf(u + 7, "%200[^\"]", has(m, ":playlist:") ? context : uri); if (has(m, ":playlist:")) strcpy(uri, "spotify:track:first"); at = 0; }
        playing = active = 1; state();
    } else if (has(m, "\"pause\"")) { playing = 0; state(); }
    else if (has(m, "\"seek\"")) { at = number(m, "\"position_ms\":"); char b[200]; struct timeval t; gettimeofday(&t, NULL); snprintf(b, sizeof b, "{\"type\":\"position_sync\",\"position\":{\"position_ms\":%d,\"timestamp_ms\":%lld,\"speed\":1.0}}", at, t.tv_sec * 1000LL + t.tv_usec / 1000); say(b); }
    else if (has(m, "\"set_volume\"")) { volume = number(m, "\"volume\":"); char b[80]; snprintf(b, sizeof b, "{\"type\":\"volume_changed\",\"volume\":%d}", volume); say(b); }
    else if (has(m, "\"get_queue\"")) say("{\"type\":\"queue_changed\",\"previous\":[],\"upcoming\":[{\"uid\":\"1\",\"source\":\"queue\",\"item\":{\"uri\":\"spotify:track:q\",\"decorations\":{\"identity\":{\"name\":\"Next\"}}}},{\"uid\":\"2\",\"source\":\"context\",\"item\":{\"uri\":\"spotify:track:c\",\"decorations\":{}}}]}");
    else if (has(m, "\"add_to_queue\"") && !has(m, ":track:")) { say("{\"type\":\"error\",\"message\":\"not a track\"}"); return; }
    if (!has(m, "\"get_")) say("{\"type\":\"command_result\",\"command\":\"x\"}");
}
// A command from another device, as librespot reads it. SOLO=norow: the row is forgotten; nolist: only plain lists go;
// nothing: neither does.
static void told(void) {
    static char m[70000]; FILE *f = fopen(file("connect"), "r"); if (!f) return;
    size_t n = fread(m, 1, sizeof m - 1, f); m[n] = 0; fclose(f); unlink(file("connect"));
    printf("08:00:00 I websocket: received message with ident: hm://connect-state/v1/player/command\n"); fflush(stdout);
    if (!has(m, "\"endpoint\":\"play\"") || !has(m, "\"logging_params\":{") || !has(m, "\"play_origin\":{")) return;
    char list[200] = "", song[200] = "", first[200] = "spotify:track:first"; const char *p;
    if ((p = strstr(m, "\"context\":{\"uri\":\""))) sscanf(p + 18, "%190[^\"]", list);
    if ((p = strstr(m, "\"track_uri\":\""))) sscanf(p + 13, "%190[^\"]", song);
    printf("08:00:00 I play, context uri: %s, url: context://%s\n", list, list); fflush(stdout);
    if (*list ? is("nolist") || is("nothing") || has(list, ":collection") : is("nothing") || !(p = strstr(m, "\"pages\":[{\"tracks\":[{\"uri\":\""))) {
        printf("08:00:00 E parseLoadedContext failed: 404 context://%s?x\n", list); fflush(stdout); *uri = *context = 0; playing = 0; state(); return; }
    if (!*list) sscanf(p + 28, "%190[^\"]", first);
    strcpy(context, *list ? list : "spotify:webapi:1"); strcpy(uri, *song && !(is("norow") && *list) ? song : first);
    at = (p = strstr(m, "\"seek_to\":")) ? atoi(p + 10) : 0; playing = active = 1; state();
}
static int all(int fd, void *p, size_t n) { while (n) { ssize_t k = read(fd, p, n); if (k <= 0) return 0; p = (char *)p + k; n -= k; } return 1; }
static void frame(void) {
    unsigned char h[2], e[8], mask[4]; static char m[70000];
    if (!all(line, h, 2)) goto gone;
    size_t n = h[1] & 127;
    if (n == 126) { if (!all(line, e, 2)) goto gone; n = e[0] << 8 | e[1]; }
    if (n >= sizeof m || !all(line, mask, 4) || !all(line, m, n)) goto gone;
    for (size_t i = 0; i < n; i++) m[i] ^= mask[i & 3];
    m[n] = 0;
    if ((h[0] & 15) == 1) heard(m);
    else if ((h[0] & 15) == 8) goto gone;
    else if ((h[0] & 15) == 9) { h[0] = 0x8a; h[1] = n; write(line, h, 2); write(line, m, n); }
    return;
gone: close(line); line = -1;
}
static void greet(int s) {
    char b[4096] = "", r[400], key[100] = ""; size_t n = 0; unsigned char d[20]; static const char *A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int c = accept(s, NULL, NULL);
    while (n < sizeof b - 1 && !strstr(b, "\r\n\r\n")) { ssize_t k = read(c, b + n, sizeof b - 1 - n); if (k <= 0) { close(c); return; } n += k; b[n] = 0; }
    char *p = strcasestr(b, "sec-websocket-key: "); if (!p) { close(c); return; }
    sscanf(p + 19, "%60[^\r]", key); strcat(key, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    sha1(key, strlen(key), d);
    char o[29]; for (int i = 0; i < 7; i++) { int a = d[i * 3] << 16 | d[i * 3 + 1] << 8 | (i < 6 ? d[i * 3 + 2] : 0); for (int j = 0; j < 4; j++) o[i * 4 + j] = A[a >> (18 - 6 * j) & 63]; } o[27] = '='; o[28] = 0;
    snprintf(r, sizeof r, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", o);
    write(c, r, strlen(r)); line = c; auth(); if (in) state();
}

int main(int argc, char **argv) {
    manner = getenv("SOLO"); if (!manner) manner = "";
    if (argc > 1 && !strcmp(argv[1], "--version")) { long b = BUILD; printf("soloist 9.9.9 build %ld (20260101) (gfake) (" PLATFORM ")\n", b); return 0; }
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--data-dir")) snprintf(data, sizeof data, "%s", argv[i + 1]);
    if (argc > 1 && !strcmp(argv[1], "setup-api-key")) {
        char k[5000]; printf("Paste your API key and press Enter.\nAPI key: "); fflush(stdout);
        if (!fgets(k, sizeof k, stdin)) return 1;
        k[strcspn(k, "\n")] = 0; mkdir(file("credentials"), 0777); put("credentials/api_key", k); printf("API key saved.\n"); return 0;
    }
    char b[300] = ""; FILE *f = fopen(file("credentials/api_key"), "r"); if (!f || !fgets(b, sizeof b, f)) { printf("Error: API key setup is incomplete.\n"); return 1; } fclose(f);
    if (is_locked(file(".lock"))) { printf("Error: in use\n"); return 1; }
    f = fopen(file("args"), "w"); for (int i = 0; i < argc; i++) fprintf(f, "%s\n", argv[i]); fclose(f);
    if (is("expired")) return 10;
    if (is("broken")) return 1;
    if (is("deaf")) signal(SIGHUP, SIG_IGN);
    signal(SIGTERM, bye); signal(SIGINT, bye); signal(SIGPIPE, SIG_IGN);
    snprintf(b, sizeof b, "%d", getpid()); put("soloist.pid", b);
    int s = socket(AF_INET, SOCK_STREAM, 0); struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)}; socklen_t n = sizeof a;
    bind(s, (void *)&a, n); listen(s, 4); getsockname(s, (void *)&a, &n);
    printf("2026-10-19 08:18:40.642: client expires in 86 days\nready, device_name=x device_id=abc123\n");
    int paired = !access(file("paired"), F_OK), ticks = 0; char port[20]; snprintf(port, sizeof port, "%d", ntohs(a.sin_port)); put("ws.port", port);
    if (paired) printf("restoring session\n");
    fflush(stdout);
    while (!over) {
        fd_set r; FD_ZERO(&r); FD_SET(s, &r); if (line >= 0) FD_SET(line, &r);
        struct timeval t = {0, 50000};
        if (select((line > s ? line : s) + 1, &r, NULL, NULL, &t) > 0) { if (line >= 0 && FD_ISSET(line, &r)) frame(); else if (FD_ISSET(s, &r)) { if (line >= 0) close(line); greet(s); } }
        ticks++; if (in) told();
        if (!in && (paired || !access(file("choose"), F_OK)) && ticks > 3) {
            int before = !access(file("refused"), F_OK);
            if (is("slow") && ticks < 500) continue;
            if (is("denied")) { printf("E Auth code grant failed, error: session_access_denied\n"); fflush(stdout); unlink(file("choose")); continue; }
            if (is("badkey") || (is("passing") && !before)) { put("refused", ""); printf("login failed: make sure the API key is valid\n"); fflush(stdout); ticks = -100000; continue; }
            in = 1; put("paired", ""); printf("logged in as someone\n"); fflush(stdout); auth(); state();
        }
        if (in && !access(file("leave"), F_OK)) { unlink(file("leave")); unlink(file("paired")); unlink(file("choose")); paired = in = active = playing = 0; printf("logged out\n"); fflush(stdout); auth(); }
    }
    unlink(file("ws.port")); unlink(file("soloist.pid")); return 0;
}
