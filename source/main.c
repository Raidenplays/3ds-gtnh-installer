// GTNH 3DS Installer: installs the newest build of GTNH 3DS (Raidenplays/gtnh-3ds, a private repo) straight onto the 3DS.
//
// First run: GitHub's device sign-in. The top screen shows a short code; the player enters it at github.com/login/device
// on their phone and taps Authorize. The token GitHub gives back is kept on the SD card (sdmc:/3ds/gtnh3ds-installer/token.txt)
// and never leaves the 3DS. After that: open, A to install the newest build, A again to play.
#include <3ds.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CLIENT_ID "Ov23lik6uDcgG8VnC9st"          // the "GTNH 3DS Installer" OAuth app (public by design)
#define REPO "Raidenplays/gtnh-3ds"
#define ASSET "gtnh3ds.cia"
#define GAME_TITLE_ID 0x000400000A8E4700ULL       // UniqueId 0xA8E47 (meta/gtnh3ds.rsf)
#define DIR "sdmc:/3ds/gtnh3ds-installer"
#define TOKEN_FILE DIR "/token.txt"
#define USER_AGENT "gtnh3ds-installer/1.0"

static PrintConsole top, bottom;
static char token[256];

// ---------------------------------------------------------------- screens

static void status(const char* fmt, ...) {
    consoleSelect(&top);
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

static void clearTop(void) { consoleSelect(&top); consoleClear(); printf("\x1b[1;1H\x1b[36mGTNH 3DS Installer\x1b[0m\n\n"); }

static void controls(const char* text) { consoleSelect(&bottom); consoleClear(); printf("\x1b[2;1H%s", text); consoleSelect(&top); }

static u32 waitKey(u32 mask) {
    while (aptMainLoop()) {
        hidScanInput();
        const u32 k = hidKeysDown() & mask;
        if (k) return k;
        gspWaitForVBlank();
    }
    return KEY_START;
}

// ---------------------------------------------------------------- tiny JSON lookups

// the string value of "key" (first one at or after `from`), into out; false if none
static bool jsonString(const char* json, const char* key, char* out, size_t size) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    while (*++p == ' ') {}
    if (*p != '"') return false;
    size_t n = 0;
    for (++p; *p && *p != '"' && n + 1 < size; ++p) {
        if (*p == '\\' && p[1]) {
            ++p;
            out[n++] = *p == 'n' ? '\n' : *p == 'r' ? ' ' : *p == 't' ? ' ' : *p;
        } else out[n++] = *p;
    }
    out[n] = 0;
    return true;
}

static long long jsonNumber(const char* json, const char* key) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return -1;
    p = strchr(p + strlen(pat), ':');
    return p ? strtoll(p + 1, NULL, 10) : -1;
}

// ---------------------------------------------------------------- HTTP

typedef struct { char* data; u32 size; u32 status; char location[1024]; } Reply;

static void freeReply(Reply* r) { free(r->data); r->data = NULL; r->size = 0; }

// One request (no redirects followed). body: form data for a POST, or NULL for a GET.
static Result request(const char* url, const char* body, const char* accept, bool auth, Reply* out) {
    memset(out, 0, sizeof *out);
    httpcContext c;
    Result rc = httpcOpenContext(&c, body ? HTTPC_METHOD_POST : HTTPC_METHOD_GET, url, 0);
    if (R_FAILED(rc)) return rc;
    httpcSetSSLOpt(&c, SSLCOPT_DisableVerify);
    httpcSetKeepAlive(&c, HTTPC_KEEPALIVE_ENABLED);
    httpcAddRequestHeaderField(&c, "User-Agent", USER_AGENT);
    httpcAddRequestHeaderField(&c, "Accept", accept);
    if (auth) {
        char h[300];
        snprintf(h, sizeof h, "Bearer %s", token);
        httpcAddRequestHeaderField(&c, "Authorization", h);
        httpcAddRequestHeaderField(&c, "X-GitHub-Api-Version", "2022-11-28");
    }
    if (body) {
        httpcAddRequestHeaderField(&c, "Content-Type", "application/x-www-form-urlencoded");
        httpcAddPostDataRaw(&c, (const u32*)body, strlen(body));
    }
    rc = httpcBeginRequest(&c);
    if (R_SUCCEEDED(rc)) rc = httpcGetResponseStatusCode(&c, &out->status);
    if (R_SUCCEEDED(rc) && out->status >= 300 && out->status < 400) httpcGetResponseHeader(&c, "Location", out->location, sizeof out->location - 1);
    if (R_SUCCEEDED(rc)) {
        u32 cap = 4096, got = 0;
        out->data = malloc(cap + 1);
        for (;;) {
            u32 n = 0;
            const Result d = httpcDownloadData(&c, (u8*)out->data + got, cap - got, &n);
            got += n;
            if (d == (Result)HTTPC_RESULTCODE_DOWNLOADPENDING) {
                if (got == cap) { cap *= 2; out->data = realloc(out->data, cap + 1); }
                continue;
            }
            if (R_FAILED(d)) rc = d;
            break;
        }
        out->size = got;
        out->data[got] = 0;
    }
    httpcCloseContext(&c);
    return rc;
}

// ---------------------------------------------------------------- the token

static bool loadToken(void) {
    FILE* f = fopen(TOKEN_FILE, "r");
    if (!f) return false;
    const bool ok = fgets(token, sizeof token, f) != NULL;
    fclose(f);
    token[strcspn(token, "\r\n ")] = 0;
    return ok && token[0];
}

static void saveToken(void) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(DIR, 0777);
    FILE* f = fopen(TOKEN_FILE, "w");
    if (f) { fputs(token, f); fclose(f); }
}

static void forgetToken(void) { remove(TOKEN_FILE); token[0] = 0; }

// GitHub's device flow: a code to approve on the phone, then the token
static bool signIn(void) {
    clearTop();
    status("Asking GitHub for a sign-in code...\n");
    Reply r;
    Result rc = request("https://github.com/login/device/code", "client_id=" CLIENT_ID "&scope=repo", "application/json", false, &r);
    char device[128] = "", user[32] = "", verify[128] = "https://github.com/login/device";
    if (R_FAILED(rc) || r.status != 200 || !jsonString(r.data, "device_code", device, sizeof device) || !jsonString(r.data, "user_code", user, sizeof user)) {
        status("\x1b[31mCouldn't reach GitHub (%08lX, HTTP %lu).\x1b[0m\nIs Wi-Fi on?\n", rc, r.status);
        freeReply(&r);
        return false;
    }
    jsonString(r.data, "verification_uri", verify, sizeof verify);
    long long interval = jsonNumber(r.data, "interval");
    if (interval < 5) interval = 5;
    const long long expires = jsonNumber(r.data, "expires_in");
    freeReply(&r);

    clearTop();
    printf("On your phone, go to:\n\n  \x1b[33m%s\x1b[0m\n\nand enter this code:\n\n", verify);
    printf("        \x1b[32m%s\x1b[0m\n\n", user);
    printf("then tap Authorize.\n\nWaiting for you to approve...\n");
    controls("B: cancel");
    const u64 start = osGetTime();
    char body[256];
    snprintf(body, sizeof body, "client_id=" CLIENT_ID "&device_code=%s&grant_type=urn:ietf:params:oauth:grant-type:device_code", device);
    while (aptMainLoop()) {
        for (long long t = 0; t < interval * 60; ++t) { // (wait the interval GitHub asks for, watching for B)
            hidScanInput();
            if (hidKeysDown() & KEY_B) return false;
            gspWaitForVBlank();
        }
        if (expires > 0 && (long long)(osGetTime() - start) / 1000 > expires) { status("\n\x1b[31mThe code ran out. Try again.\x1b[0m\n"); return false; }
        rc = request("https://github.com/login/oauth/access_token", body, "application/json", false, &r);
        if (R_SUCCEEDED(rc) && r.status == 200) {
            char err[64] = "";
            if (jsonString(r.data, "access_token", token, sizeof token)) { freeReply(&r); saveToken(); return true; }
            jsonString(r.data, "error", err, sizeof err);
            if (!strcmp(err, "slow_down")) interval += 5;
            else if (strcmp(err, "authorization_pending")) { status("\n\x1b[31mGitHub said: %s\x1b[0m\n", err); freeReply(&r); return false; }
        }
        freeReply(&r);
    }
    return false;
}

// ---------------------------------------------------------------- install

static Result installFrom(const char* url, u64 total) {
    httpcContext c;
    Result rc = httpcOpenContext(&c, HTTPC_METHOD_GET, url, 0);
    if (R_FAILED(rc)) return rc;
    httpcSetSSLOpt(&c, SSLCOPT_DisableVerify);
    httpcSetKeepAlive(&c, HTTPC_KEEPALIVE_ENABLED);
    httpcAddRequestHeaderField(&c, "User-Agent", USER_AGENT);
    rc = httpcBeginRequest(&c);
    u32 code = 0;
    if (R_SUCCEEDED(rc)) rc = httpcGetResponseStatusCode(&c, &code);
    if (R_SUCCEEDED(rc) && code != 200) { status("\x1b[31mDownload failed: HTTP %lu\x1b[0m\n", code); httpcCloseContext(&c); return -1; }
    u32 dl = 0, size = 0;
    httpcGetDownloadSizeState(&c, &dl, &size);
    if (size) total = size;

    Handle cia;
    if (R_SUCCEEDED(rc)) rc = AM_StartCiaInstall(MEDIATYPE_SD, &cia);
    if (R_FAILED(rc)) { status("\x1b[31mCouldn't start the install (%08lX).\x1b[0m\n", rc); httpcCloseContext(&c); return rc; }

    const u32 CHUNK = 256 * 1024;
    u8* buf = malloc(CHUNK);
    u64 written = 0;
    int lastPct = -1;
    for (;;) {
        u32 n = 0;
        const Result d = httpcDownloadData(&c, buf, CHUNK, &n);
        if (n) {
            u32 w = 0;
            rc = FSFILE_Write(cia, &w, written, buf, n, 0);
            if (R_FAILED(rc)) break;
            written += n;
        }
        const int pct = total ? (int)(written * 100 / total) : 0;
        if (pct != lastPct) {
            lastPct = pct;
            consoleSelect(&bottom);
            printf("\x1b[6;1H");
            char bar[33];
            for (int i = 0; i < 32; ++i) bar[i] = i < pct * 32 / 100 ? '#' : '-';
            bar[32] = 0;
            printf(" [%s] %3d%%\n\n %llu of %llu MB    ", bar, pct, written >> 20, total >> 20);
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        if (d == (Result)HTTPC_RESULTCODE_DOWNLOADPENDING) continue;
        if (R_FAILED(d)) rc = d;
        break;
    }
    free(buf);
    httpcCloseContext(&c);
    if (R_FAILED(rc) || (total && written != total)) {
        AM_CancelCIAInstall(cia);
        status("\x1b[31mThe download stopped (%08lX, %llu of %llu bytes).\x1b[0m\n", rc, written, total);
        return R_FAILED(rc) ? rc : -1;
    }
    rc = AM_FinishCiaInstall(cia);
    if (R_FAILED(rc)) status("\x1b[31mThe install didn't finish (%08lX).\x1b[0m\n", rc);
    return rc;
}

typedef struct { char name[128], date[32], notes[1024]; long long asset; u64 size; } Build;

// the "latest" release: its name, date, notes, and the .cia's asset number. 1 found, 0 none, -1 signed out, -2 no network
static int newestBuild(Build* b) {
    memset(b, 0, sizeof *b);
    Reply r;
    const Result rc = request("https://api.github.com/repos/" REPO "/releases/tags/latest", NULL, "application/vnd.github+json", true, &r);
    if (R_FAILED(rc)) { freeReply(&r); return -2; }
    if (r.status == 401) { freeReply(&r); return -1; }
    if (r.status != 200) { status("\x1b[31mGitHub answered HTTP %lu.\x1b[0m\n", r.status); freeReply(&r); return 0; }
    jsonString(r.data, "name", b->name, sizeof b->name);
    jsonString(r.data, "published_at", b->date, sizeof b->date);
    jsonString(r.data, "body", b->notes, sizeof b->notes);
    const char* a = strstr(r.data, "\"name\":\"" ASSET "\"");
    if (!a) a = strstr(r.data, "\"name\": \"" ASSET "\"");
    if (a) { // its asset object: back to the start of it for the id, on for the size
        const char* s = a;
        while (s > r.data && *s != '{') --s;
        b->asset = jsonNumber(s, "id");
        b->size = (u64)jsonNumber(a, "size");
    }
    freeReply(&r);
    return b->asset > 0 ? 1 : 0;
}

static Result install(const Build* b) {
    clearTop();
    status("Installing %s...\n\nKeep the 3DS awake and on Wi-Fi.\n", b->name);
    controls("Downloading and installing...");
    char url[200];
    snprintf(url, sizeof url, "https://api.github.com/repos/" REPO "/releases/assets/%lld", b->asset);
    Reply r;
    Result rc = request(url, NULL, "application/octet-stream", true, &r);
    if (R_SUCCEEDED(rc) && r.status == 200) { freeReply(&r); status("\x1b[31mGitHub sent the file without a link.\x1b[0m\n"); return -1; }
    if (R_FAILED(rc) || !r.location[0]) { status("\x1b[31mGitHub didn't give a download link (%08lX, HTTP %lu).\x1b[0m\n", rc, r.status); freeReply(&r); return R_FAILED(rc) ? rc : -1; }
    char location[1024];
    strcpy(location, r.location);
    freeReply(&r);
    return installFrom(location, b->size); // (the link is signed: it goes without the token)
}

static void launchGame(void) {
    u8 param[0x300] = {0}, hmac[0x20] = {0};
    APT_PrepareToDoApplicationJump(0, GAME_TITLE_ID, MEDIATYPE_SD);
    APT_DoApplicationJump(param, sizeof param, hmac);
}

// ---------------------------------------------------------------- main

int main(void) {
    gfxInitDefault();
    consoleInit(GFX_TOP, &top);
    consoleInit(GFX_BOTTOM, &bottom);
    httpcInit(0x1000);
    amInit();
    acInit();

    bool quit = false, jump = false;
    while (!quit && aptMainLoop()) {
        u32 wifi = 0;
        if (R_FAILED(ACU_GetWifiStatus(&wifi)) || !wifi) {
            clearTop();
            status("\x1b[31mNo Wi-Fi.\x1b[0m Turn it on, then press A.\n");
            controls("A: try again    START: quit");
            if (waitKey(KEY_A | KEY_START) & KEY_START) break;
            continue;
        }
        if (!token[0] && !loadToken()) {
            if (!signIn()) {
                controls("A: try again    START: quit");
                if (waitKey(KEY_A | KEY_START) & KEY_START) break;
                continue;
            }
        }
        clearTop();
        status("Looking for the newest build...\n");
        Build b;
        const int found = newestBuild(&b);
        if (found == -1) { forgetToken(); continue; } // (signed out on GitHub's side: sign in again)
        if (found <= 0) {
            if (found == -2) status("\x1b[31mCouldn't reach GitHub.\x1b[0m\n");
            else status("No build to install yet.\n");
            controls("A: try again    START: quit    SELECT: sign out");
            const u32 k = waitKey(KEY_A | KEY_START | KEY_SELECT);
            if (k & KEY_START) break;
            if (k & KEY_SELECT) forgetToken();
            continue;
        }
        clearTop();
        printf("Newest build: \x1b[32m%s\x1b[0m\n", b.name);
        printf("Published:    %.10s %.5s UTC\n", b.date, b.date[0] ? b.date + 11 : "");
        printf("Size:         %llu MB\n\n", b.size >> 20);
        printf("%.700s\n", b.notes);
        controls("A: install    Y: play without installing\nSELECT: sign out    START: quit");
        const u32 k = waitKey(KEY_A | KEY_Y | KEY_START | KEY_SELECT);
        if (k & KEY_START) break;
        if (k & KEY_SELECT) { forgetToken(); continue; }
        if (k & KEY_Y) { jump = true; break; }
        const Result rc = install(&b);
        if (R_SUCCEEDED(rc)) {
            status("\n\x1b[32mInstalled!\x1b[0m\n");
            controls("A: play now    B: back    START: quit");
            const u32 k2 = waitKey(KEY_A | KEY_B | KEY_START);
            if (k2 & KEY_A) { jump = true; break; }
            if (k2 & KEY_START) break;
        } else {
            controls("A: try again    START: quit");
            if (waitKey(KEY_A | KEY_START) & KEY_START) break;
        }
    }
    if (jump) launchGame();

    acExit();
    amExit();
    httpcExit();
    gfxExit();
    return 0;
}
