// GTNH 3DS Installer: installs the newest build of GTNH 3DS (Raidenplays/gtnh-3ds, a private repo) straight onto the 3DS.
//
// First run: GitHub's device sign-in. The top screen shows a short code; the player enters it at github.com/login/device
// on their phone and taps Authorize. The token GitHub gives back is kept on the SD card (sdmc:/3ds/gtnh3ds-installer/token.txt)
// and never leaves the 3DS. After that: open, A to install the newest build, A again to play.
#include <3ds.h>
#include <curl/curl.h>
#include <malloc.h>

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
}

static void clearTop(void) { consoleSelect(&top); consoleClear(); printf("\x1b[1;1H\x1b[36mGTNH 3DS Installer\x1b[0m\n\n"); }

static void controls(const char* text) { consoleSelect(&bottom); consoleClear(); printf("\x1b[2;1H%s", text); consoleSelect(&top); gfxFlushBuffers(); }

static u32 waitKey(u32 mask) {
    while (aptMainLoop()) {
        hidScanInput();
        const u32 k = hidKeysDown() & mask;
        if (k) return k;
        gfxFlushBuffers(); // (what the consoles drew, out of the CPU's cache and onto the screens)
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

// (the 3DS's own SSL can't talk to GitHub's servers any more, so this goes through curl and mbedTLS)
static size_t keep(char* p, size_t size, size_t n, void* user) {
    Reply* r = user;
    const size_t len = size * n;
    char* grown = realloc(r->data, r->size + len + 1);
    if (!grown) return 0;
    r->data = grown;
    memcpy(r->data + r->size, p, len);
    r->size += len;
    r->data[r->size] = 0;
    return len;
}

static CURL* easy(const char* url, struct curl_slist** headers, const char* accept, bool auth) {
    CURL* c = curl_easy_init();
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 128 * 1024L);
    char h[300];
    snprintf(h, sizeof h, "Accept: %s", accept);
    *headers = curl_slist_append(NULL, h);
    if (auth) {
        snprintf(h, sizeof h, "Authorization: Bearer %s", token);
        *headers = curl_slist_append(*headers, h);
        *headers = curl_slist_append(*headers, "X-GitHub-Api-Version: 2022-11-28");
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, *headers);
    return c;
}

// One request (no redirects followed). body: form data for a POST, or NULL for a GET.
static Result request(const char* url, const char* body, const char* accept, bool auth, Reply* out) {
    memset(out, 0, sizeof *out);
    out->data = calloc(1, 1);
    struct curl_slist* headers = NULL;
    CURL* c = easy(url, &headers, accept, auth);
    if (body) curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, keep);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    const CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    out->status = (u32)code;
    char* loc = NULL;
    if (curl_easy_getinfo(c, CURLINFO_REDIRECT_URL, &loc) == CURLE_OK && loc) snprintf(out->location, sizeof out->location, "%s", loc);
    curl_easy_cleanup(c);
    curl_slist_free_all(headers);
    return rc == CURLE_OK ? 0 : (Result)(0xC0000000u | rc);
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

// The build comes down to a file on the SD card first, then goes in from there a piece at a time as FBI installs a .cia
// (fed straight from the download, the 3DS's installer turned it away partway: E0E083F2, misaligned size)
#define CIA_FILE DIR "/download.cia"
#define CHUNK 0x20000
typedef struct { FILE* f; u64 done, total; int lastPct; const char* what; } Sink;

static void progress(Sink* k) {
    const int pct = k->total ? (int)(k->done * 100 / k->total) : 0;
    if (pct == k->lastPct) return;
    k->lastPct = pct;
    consoleSelect(&bottom);
    char bar[33];
    for (int i = 0; i < 32; ++i) bar[i] = i < pct * 32 / 100 ? '#' : '-';
    bar[32] = 0;
    printf("\x1b[4;1H %-12s\n\n [%s] %3d%%\n\n %llu of %llu MB    ", k->what, bar, pct, k->done >> 20, k->total >> 20);
    consoleSelect(&top);
    gfxFlushBuffers();
}

static size_t toFile(char* p, size_t size, size_t n, void* user) {
    Sink* k = user;
    const size_t len = size * n;
    if (fwrite(p, 1, len, k->f) != len) return 0;
    k->done += len;
    progress(k);
    return len;
}

static bool keepOnly = false; // X on the main screen: just put the .cia on the SD card, for FBI to install
#define KEEP_FILE "sdmc:/cias/gtnh3ds.cia"

static Result installFrom(const char* url, u64 total) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(DIR, 0777);
    mkdir("sdmc:/cias", 0777);
    const char* file = keepOnly ? KEEP_FILE : CIA_FILE;
    // ---- down
    Sink k = {fopen(file, "wb"), 0, total, -1, "Downloading"};
    if (!k.f) { status("\x1b[31mCan't write to the SD card.\x1b[0m\n"); return -1; }
    setvbuf(k.f, NULL, _IOFBF, 256 * 1024);
    struct curl_slist* headers = NULL;
    CURL* c = easy(url, &headers, "application/octet-stream", false); // (the link is signed: no token)
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, toFile);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &k);
    const CURLcode cc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    curl_slist_free_all(headers);
    fclose(k.f);
    if (cc != CURLE_OK || code != 200 || (total && k.done != total)) {
        status("\x1b[31mThe download stopped (%s, HTTP %ld, %llu of %llu MB).\x1b[0m\n", curl_easy_strerror(cc), code, k.done >> 20, total >> 20);
        remove(file);
        return -1;
    }
    total = k.done;
    if (keepOnly) { status("\nSaved to \x1b[33m%s\x1b[0m\nIn FBI: SD > cias > gtnh3ds.cia > Install CIA.\n", KEEP_FILE); return 0; }
    // ---- in
    FILE* f = fopen(CIA_FILE, "rb");
    u8* buf = memalign(0x1000, CHUNK);
    Handle cia;
    // The copy already there goes first, as FBI does: the 3DS can keep the old one over a build with the same version
    // (the game keeps its worlds on the SD card, not with it, so nothing is lost)
    if (f && buf) {
        AM_TitleEntry had;
        u64 tid = GAME_TITLE_ID;
        if (R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &tid, &had))) { status("Taking the old copy off...\n"); AM_DeleteTitle(MEDIATYPE_SD, GAME_TITLE_ID); }
    }
    Result rc = f && buf ? AM_StartCiaInstall(MEDIATYPE_SD, &cia) : -1;
    if (R_FAILED(rc)) { status("\x1b[31mCouldn't start the install (%08lX).\x1b[0m\n", rc); if (f) fclose(f); free(buf); remove(CIA_FILE); return rc; }
    Sink in = {NULL, 0, total, -1, "Installing"};
    while (in.done < total) {
        const size_t n = fread(buf, 1, CHUNK, f);
        if (n == 0) { rc = -1; break; }
        u32 w = 0;
        rc = FSFILE_Write(cia, &w, in.done, buf, (u32)n, 0);
        if (R_FAILED(rc)) break;
        in.done += n;
        progress(&in);
    }
    fclose(f);
    free(buf);
    remove(CIA_FILE);
    if (R_FAILED(rc)) {
        AM_CancelCIAInstall(cia);
        status("\x1b[31mThe 3DS wouldn't take the file (%08lX) at %llu MB.\x1b[0m\n", rc, in.done >> 20);
        return in.done == 0 ? rc : -1;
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
    rc = installFrom(location, b->size); // (the link is signed: it goes without the token)
    if (rc != -1 && R_FAILED(rc)) { // refused from the first byte: the copy already there in the way. It goes (the game keeps its worlds on the SD card, not with it), and again
        status("Taking the old copy off first...\n");
        AM_DeleteTitle(MEDIATYPE_SD, GAME_TITLE_ID);
        rc = request(url, NULL, "application/octet-stream", true, &r); // (a fresh link: they don't last)
        if (R_SUCCEEDED(rc) && r.location[0]) { strcpy(location, r.location); freeReply(&r); return installFrom(location, b->size); }
        freeReply(&r);
    }
    return rc;
}

// L: the end of the game's own log (sdmc:/3ds/gtnh3ds/log.txt), to see how far it got
static void showLog(void) {
    clearTop();
    FILE* f = fopen("sdmc:/3ds/gtnh3ds/log.txt", "rb");
    if (!f) { printf("No game log yet (sdmc:/3ds/gtnh3ds/log.txt).\n"); controls("B: back"); waitKey(KEY_B); return; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    const long from = size > 1100 ? size - 1100 : 0;
    fseek(f, from, SEEK_SET);
    static char text[1200];
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    const char* start = text;
    if (from > 0) { const char* nl = strchr(text, '\n'); if (nl) start = nl + 1; }
    printf("\x1b[33mGame log (%ld bytes), last lines:\x1b[0m\n%s", size, start);
    controls("B: back");
    waitKey(KEY_B);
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
    gfxSetDoubleBuffering(GFX_TOP, false); // (the consoles draw straight into what's shown)
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    u32* socBuf = memalign(0x1000, 0x100000);
    socInit(socBuf, 0x100000);
    curl_global_init(CURL_GLOBAL_ALL);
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
        controls("A: install    X: just download (for FBI)\nY: play without installing\nL: the game's log\nSELECT: sign out    START: quit");
        const u32 k = waitKey(KEY_A | KEY_X | KEY_Y | KEY_L | KEY_START | KEY_SELECT);
        if (k & KEY_L) { showLog(); continue; }
        keepOnly = (k & KEY_X) != 0;
        if (k & KEY_START) break;
        if (k & KEY_SELECT) { forgetToken(); continue; }
        if (k & KEY_Y) { jump = true; break; }
        const Result rc = install(&b);
        if (R_SUCCEEDED(rc) && keepOnly) {
            controls("B: back    START: quit");
            if (waitKey(KEY_B | KEY_START) & KEY_START) break;
        } else if (R_SUCCEEDED(rc)) {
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
    curl_global_cleanup();
    socExit();
    free(socBuf);
    gfxExit();
    return 0;
}
