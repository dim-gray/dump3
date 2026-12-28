/* dump3: menu that puts dev_hdd0 ISOs into the folders webMAN MOD lists. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <malloc.h>
#include <unistd.h>
#include <ppu-types.h>
#include <sys/process.h>
#include <sys/file.h>
#include <lv2/sysfs.h>
#include <sysutil/sysutil.h>
#include <sysutil/video.h>
#include <sysmodule/sysmodule.h>
#include <rsx/rsx.h>
#include <io/pad.h>
#include <net/net.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "font.h"

SYS_PROCESS_PARAM(1001, 0x100000);

#define BLACK 0x000000
#define WHITE 0xFFFFFF
#define GREEN 0x00FF00
#define RED   0xFF0000
#define MAXISO 1000

typedef struct { char *path; u64 size; const char *type; int copied; } Iso;
static Iso list[MAXISO];
static int count, moved;
static volatile int quit;

static gcmContextData *ctx;
static u32 *fb[2], *back;
static int W, H, S, cur;
/* ---- disc type detection ---- */
static int readat(s32 fd, u64 off, void *buf, u64 len) {
    u64 pos, got = 0;
    if (sysLv2FsLSeek64(fd, off, SEEK_SET, &pos)) return 0;
    if (sysLv2FsRead(fd, buf, len, &got)) return 0;
    return got == len;
}
static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

/* returns record of a root directory entry, or NULL */
static u8 *rootfind(u8 *dir, u32 len, const char *name) {
    u32 i = 0, n = strlen(name);
    while (i + 34 < len) {
        u8 *r = dir + i;
        if (!r[0]) { i = (i / 2048 + 1) * 2048; continue; }
        if (r[32] >= n && !strncasecmp((char *)r + 33, name, n) &&
            (r[32] == n || r[33 + n] == ';')) return r;
        i += r[0];
    }
    return NULL;
}
static const char *detect(const char *path) {
    static u8 pvd[2048], dir[32768], cnf[2048];
    const char *out = NULL;
    s32 fd; u8 *r; u32 len;
    if (sysLv2FsOpen(path, SYS_O_RDONLY, &fd, 0, NULL, 0)) return NULL;
    if (readat(fd, 0x800, pvd, 16) && !memcmp(pvd, "PlayStation3", 12)) out = "PS3ISO";
    else if (readat(fd, 0x8000, pvd, 2048)) {
        if (!memcmp(pvd + 1, "BEA01", 5)) out = "BDISO";
        else if (!memcmp(pvd + 1, "CD001", 5)) {
            if (!memcmp(pvd + 8, "PSP GAME", 8)) out = "PSPISO";
            else {
                len = le32(pvd + 166);
                if (len > sizeof(dir)) len = sizeof(dir);
                len &= ~2047u;
                if (readat(fd, (u64)le32(pvd + 158) * 2048, dir, len)) {
                    if ((r = rootfind(dir, len, "SYSTEM.CNF"))) {
                        memset(cnf, 0, sizeof(cnf));
                        if (readat(fd, (u64)le32(r + 2) * 2048, cnf, 2047))
                            out = strstr((char *)cnf, "BOOT2") ? "PS2ISO" : "PSXISO";
                    } else if (rootfind(dir, len, "VIDEO_TS")) out = "DVDISO";
                    else if (rootfind(dir, len, "BDMV")) out = "BDISO";
                }
            }
        }
    }
    sysLv2FsClose(fd);
    return out;
}


/* ---- screen ---- */
static void screen_init(void) {
    videoState st; videoResolution res; videoConfiguration cfg;
    void *host = memalign(1024 * 1024, 1024 * 1024);
    int i;
    rsxInit(&ctx, 0x10000, 1024 * 1024, host);
    videoGetState(0, 0, &st);
    videoGetResolution(st.displayMode.resolution, &res);
    W = res.width; H = res.height; S = H >= 1000 ? 3 : H >= 700 ? 2 : 1;
    memset(&cfg, 0, sizeof(cfg));
    cfg.resolution = st.displayMode.resolution;
    cfg.format = VIDEO_BUFFER_FORMAT_XRGB;
    cfg.pitch = W * 4;
    cfg.aspect = st.displayMode.aspect;
    videoConfigure(0, &cfg, NULL, 0);
    gcmSetFlipMode(GCM_FLIP_VSYNC);
    for (i = 0; i < 2; i++) {
        u32 off;
        fb[i] = rsxMemalign(64, W * H * 4);
        memset(fb[i], 0, W * H * 4);
        rsxAddressToOffset(fb[i], &off);
        gcmSetDisplayBuffer(i, off, W * 4, W, H);
    }
    back = malloc(W * H * 4);
    gcmResetFlipStatus();
}
static void show(void) {
    memcpy(fb[cur], back, W * H * 4);
    gcmSetFlip(ctx, cur);
    rsxFlushBuffer(ctx);
    gcmSetWaitFlip(ctx);
    while (gcmGetFlipStatus() != 0) usleep(200);
    gcmResetFlipStatus();
    cur ^= 1;
    sysUtilCheckCallback();
}
static void box(int x, int y, int w, int h, u32 c) {
    int i, j;
    for (j = y; j < y + h && j < H; j++)
        for (i = x; i < x + w && i < W; i++) back[j * W + i] = c;
}
/* draws at most max characters */
static void text(int x, int y, const char *s, u32 c, int max) {
    int r, b;
    for (; *s && max > 0; s++) {
        unsigned char ch = *s;
        if ((ch & 0xC0) == 0x80) continue;
        if (ch < 32 || ch > 126) ch = '?';
        for (r = 0; r < 16; r++)
            for (b = 0; b < 8; b++)
                if (font[ch - 32][r] & (128 >> b)) box(x + b * S, y + r * S, S, S, c);
        x += 8 * S; max--;
    }
}
static void events(u64 status, u64 param, void *data) {
    if (status == SYSUTIL_EXIT_GAME) quit = 1;
}

/* ---- search ---- */
static const char *folders[] = {"PS3ISO", "PSXISO", "PSPISO", "BDISO", "DVDISO"};
static int in_games(const char *p) {
    char pre[64]; int i;
    for (i = 0; i < 5; i++) {
        sprintf(pre, "/dev_hdd0/%s/", folders[i]);
        if (!strncmp(p, pre, strlen(pre))) return 1;
    }
    return 0;
}
static void scan(const char *path, int depth) {
    s32 fd; u64 got; sysFSDirent e; char sub[1100];
    if (depth > 16 || sysLv2FsOpenDir(path, &fd)) return;
    while (!sysLv2FsReadDir(fd, &e, &got) && got) {
        size_t n = strlen(e.d_name);
        if (!strcmp(e.d_name, ".") || !strcmp(e.d_name, "..")) continue;
        if (snprintf(sub, sizeof(sub), "%s/%s", path, e.d_name) >= (int)sizeof(sub)) continue;
        if (e.d_type == 1) scan(sub, depth + 1);
        else if (n > 4 && !strcasecmp(e.d_name + n - 4, ".iso") && count < MAXISO) {
            sysFSStat st;
            Iso *it = &list[count++];
            it->path = strdup(sub);
            it->size = sysLv2FsStat(sub, &st) ? 0 : st.st_size;
            it->type = detect(sub);
            it->copied = in_games(sub);
        }
    }
    sysLv2FsCloseDir(fd);
}
static const char *base(const char *p) { return strrchr(p, '/') + 1; }
static void sizestr(u64 b, char *out) {
    if (b < 1048576) sprintf(out, "%llu KB", (unsigned long long)(b / 1024));
    else sprintf(out, "%llu MB", (unsigned long long)(b / 1048576));
}
static const char *status(const Iso *it, u32 *c) {
    *c = RED;
    if (it->copied) { *c = GREEN; return "COPIED"; }
    if (!it->type) return "UNKNOWN";
    if (!strcmp(it->type, "PS2ISO")) return "PS2: CFW";
    return "NOT COPIED";
}

/* X: move into the games folder, returns a message */
static const char *add(Iso *it, u32 *c) {
    char folder[64], dest[1100]; sysFSStat st; FILE *log;
    *c = RED;
    if (it->copied) { *c = GREEN; return "Already copied."; }
    if (!it->type) return "Unknown disc type, left where it is.";
    if (!strcmp(it->type, "PS2ISO")) return "PS2 ISOs need custom firmware, not HEN.";
    sprintf(folder, "/dev_hdd0/%s", it->type);
    sysLv2FsMkdir(folder, 0777);
    snprintf(dest, sizeof(dest), "%s/%s", folder, base(it->path));
    if (!sysLv2FsStat(dest, &st)) return "That name is already in the games folder.";
    if (sysLv2FsRename(it->path, dest)) return "FAILED to move the file.";
    if ((log = fopen("/dev_hdd0/dump3_log.txt", "a"))) {
        fprintf(log, "moved: %s -> %s\n", it->path, dest); fclose(log);
    }
    free(it->path);
    it->path = strdup(dest);
    it->copied = 1; moved++;
    *c = GREEN;
    return "Done. It is now in the games list.";
}

/* ---- menu ---- */
static void draw(int sel, int top, int rows, int info, const char *msg, u32 mc) {
    int cw = 8 * S, lh = 20 * S, x = W / 20, y = H / 20, w = W - 2 * x;
    int cols = w / cw, i;
    char buf[128], sz[32]; u32 c;
    box(0, 0, W, H, BLACK);
    box(x, y, w, lh, GREEN);
    sprintf(buf, " dump3   %d ISO(s)", count);
    text(x, y + 2 * S, buf, BLACK, cols);
    if (info && count) {
        Iso *it = &list[sel];
        int ty = y + 2 * lh, len = strlen(it->path), off, line = cols - 2;
        const char *s = status(it, &c);
        text(x, ty, "NAME", GREEN, cols); ty += lh;
        text(x, ty, base(it->path), WHITE, cols); ty += 2 * lh;
        text(x, ty, "PATH", GREEN, cols); ty += lh;
        for (off = 0; off < len && off < line * 4; off += line, ty += lh) text(x, ty, it->path + off, WHITE, line);
        ty += lh;
        sizestr(it->size, sz);
        snprintf(buf, sizeof(buf), "SIZE    %s (%llu bytes)", sz, (unsigned long long)it->size);
        text(x, ty, buf, WHITE, cols); ty += lh;
        snprintf(buf, sizeof(buf), "TYPE    %s", it->type ? it->type : "unknown");
        text(x, ty, buf, WHITE, cols); ty += lh;
        text(x, ty, "STATUS", WHITE, cols); text(x + 8 * cw, ty, s, c, cols);
    } else if (!count) {
        text(x, y + 2 * lh, "No ISO files found on dev_hdd0.", RED, cols);
    } else {
        for (i = 0; i < rows && top + i < count; i++) {
            Iso *it = &list[top + i];
            int ry = y + (i + 2) * lh, on = top + i == sel;
            const char *s = status(it, &c);
            if (on) box(x, ry, w, lh, WHITE);
            sizestr(it->size, sz);
            text(x + cw, ry + 2 * S, base(it->path), on ? BLACK : WHITE, cols - 24);
            text(x + (cols - 22) * cw, ry + 2 * S, sz, on ? BLACK : WHITE, 10);
            if (on) box(x + (cols - 11) * cw, ry, 11 * cw, lh, BLACK);
            text(x + (cols - 11) * cw, ry + 2 * S, s, c, 10);
        }
    }
    text(x, H - y - 2 * lh, msg, mc, cols);
    box(x, H - y - lh, w, lh, GREEN);
    text(x, H - y - lh + 2 * S, info ? " X copy   O back" : " X select   TRIANGLE info   O leave", BLACK, cols);
}
static void refresh_webman(void) {
    struct sockaddr_in a; int s;
    const char *req = "GET /refresh.ps3 HTTP/1.0\r\n\r\n";
    sysModuleLoad(SYSMODULE_NET);
    netInitialize();
    if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0) return;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(80);
    a.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (!connect(s, (struct sockaddr *)&a, sizeof(a)) && send(s, req, strlen(req), 0) > 0) sleep(3);
    close(s);
}
int main(void) {
    padInfo pi; padData pd;
    int sel = 0, top = 0, rows, info = 0, dirty = 2, held = 0, i;
    int up = 0, down = 0, x = 0, o = 0, tri = 0, left = 0, right = 0;
    const char *msg = ""; u32 mc = WHITE;
    sysModuleLoad(SYSMODULE_SYSUTIL);
    sysModuleLoad(SYSMODULE_IO);
    screen_init();
    ioPadInit(7);
    sysUtilRegisterCallback(0, events, NULL);
    box(0, 0, W, H, BLACK);
    text(W / 20, H / 20, "dump3: searching dev_hdd0...", GREEN, 60);
    show(); show();
    scan("/dev_hdd0", 0);
    rows = (H - H / 10) / (20 * S) - 4;
    while (!quit) {
        int now = 0, hit;
        ioPadGetInfo(&pi);
        for (i = 0; i < MAX_PADS; i++) {
            if (!pi.status[i]) continue;
            /* len 0 means no change since last read: keep old state */
            if (!ioPadGetData(i, &pd) && pd.len > 0) {
                up = pd.BTN_UP; down = pd.BTN_DOWN; left = pd.BTN_LEFT; right = pd.BTN_RIGHT;
                x = pd.BTN_CROSS; o = pd.BTN_CIRCLE; tri = pd.BTN_TRIANGLE;
                /* either stick, with a dead zone around the centre (128) */
                up |= pd.ANA_L_V < 64 || pd.ANA_R_V < 64;
                down |= pd.ANA_L_V > 192 || pd.ANA_R_V > 192;
                left |= pd.ANA_L_H < 64 || pd.ANA_R_H < 64;
                right |= pd.ANA_L_H > 192 || pd.ANA_R_H > 192;
            }
            break;
        }
        now = up | down << 1 | x << 2 | o << 3 | tri << 4 | left << 5 | right << 6;
        hit = now & ~held;
        /* auto repeat for up/down */
        {
            static int t;
            if (now & 3 && now == held) { if (++t > 20 && t % 4 == 0) hit = now & 3; } else t = 0;
        }
        held = now;
        if (hit) {
            if (hit & 8) { if (info) info = 0; else break; }
            if (count) {
                if (!info && hit & 1) sel = sel ? sel - 1 : count - 1;
                if (!info && hit & 2) sel = (sel + 1) % count;
                if (!info && hit & 32) sel = sel > rows ? sel - rows : 0;
                if (!info && hit & 64) sel = sel + rows < count ? sel + rows : count - 1;
                msg = "";
                if (hit & 16) info = 1;
                if (hit & 4) msg = add(&list[sel], &mc);
                if (sel < top) top = sel;
                if (sel >= top + rows) top = sel - rows + 1;
            }
            dirty = 2;
        }
        if (dirty) { draw(sel, top, rows, info, msg, mc); dirty = 0; }
        show();
    }
    if (moved) refresh_webman();
    return 0;
}
