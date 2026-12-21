// legopad 0.12: GoldHEN plugin, a pretend Toy Pad for LEGO Dimensions (CUSA01176 01.24). The PC app picks the toys.
// The game talks to the pad through 20 libSceUsbd calls, each one through its own 16-byte jump entry in the game. Once the game's
// USB threads run and no real pad is there, 18 of these entries are pointed at the functions below (nothing at load, the library
// itself is never touched). The game looks for a new pad every 5 s, so the pretend one is found like one that was just plugged in.
// Files in /data/legopad: pad.txt (from the app: which toy is where), tags/*.bin (the toys, 180 bytes each), state.txt (to the app:
// lights, what is on), log.txt, start.txt (safety net). By PondStalker.

#include <Common.h>
#include <orbis/Usbd.h>

typedef int32_t s32;
typedef int64_t s64;
#define attr_module_hidden __attribute__((weak)) __attribute__((visibility("hidden")))
#define attr_public __attribute__((visibility("default")))
attr_public const char *g_pluginName = "legopad";
attr_public const char *g_pluginDesc = "Pretend Toy Pad for LEGO Dimensions";
attr_public const char *g_pluginAuth = "PondStalker";
attr_public uint32_t g_pluginVersion = 0x00000012;

static int g_fd = -1;
static uint64_t g_t0, g_base;

static void notify(const char *text) {
    OrbisNotificationRequest r;
    memset(&r, 0, sizeof r);
    r.type = NotificationRequest;
    r.useIconImageUri = 1;
    r.targetId = -1;
    strncpy(r.message, text, sizeof r.message - 1);
    strcpy(r.iconUri, "cxml://psnotification/tex_icon_system");
    sceKernelSendNotificationRequest(0, &r, sizeof r, 0);
}
static int readable(uint64_t a, int len) {
    void *s = 0, *e = 0;
    int32_t p = 0;
    if (!a || sceKernelQueryMemoryProtection((void *)a, &s, &e, &p) != 0) return 0;
    if (!(p & 1)) return 0;
    return (uint64_t)e >= a + len;
}

//TEST-BEGIN
#define DIR "/data/legopad/"
#ifndef GAPI
#define GAPI   // calling convention of the game (the PC test sets it)
#endif
// short lock; sleeps while waiting (threads of different priority use it)
static void lk(volatile char *l) { while (__atomic_test_and_set(l, __ATOMIC_ACQUIRE)) sceKernelUsleep(50); }
static void ulk(volatile char *l) { __atomic_clear(l, __ATOMIC_RELEASE); }

// ---------- log: kept in memory, written by the worker (the game's threads never wait for the disk) ----------
static char g_lb[32768];
static int g_ln, g_lost;
static volatile char g_llock, g_lock;
static void log_flush(void) {
    static char out[32768];
    lk(&g_llock);
    int n = g_ln;
    if (n) memcpy(out, g_lb, n);
    g_ln = 0;
    ulk(&g_llock);
    if (n && g_fd >= 0) sceKernelWrite(g_fd, out, n);
    if (g_lost) { g_lost = 0; if (g_fd >= 0) sceKernelWrite(g_fd, "(lines lost)\n", 13); }
}
static void logw(const char *fmt, ...) {
    char line[400];
    uint64_t us = sceKernelGetProcessTime() - g_t0;
    int n = snprintf(line, sizeof line, "%6lu.%03lu ", (unsigned long)(us / 1000000), (unsigned long)((us / 1000) % 1000));
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    lk(&g_llock);
    if (g_ln + n <= (int)sizeof g_lb) { memcpy(g_lb + g_ln, line, n); g_ln += n; } else g_lost++;
    ulk(&g_llock);
}
static void hexs(char *out, const uint8_t *p, int len) {
    static const char H[] = "0123456789abcdef";
    int o = 0;
    for (int i = 0; i < len; i++) { out[o++] = H[p[i] >> 4]; out[o++] = H[p[i] & 15]; out[o++] = ' '; }
    out[o] = 0;
}
static int put_file(const char *path, const void *p, int n, int keep) {      // keep: on disk before it takes the old one's place
    char tmp[200];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = sceKernelOpen(tmp, 0x0001 | 0x0200 | 0x0400, 0777), w = -1;
    if (fd >= 0) { w = (int)sceKernelWrite(fd, p, n); if (keep) sceKernelFsync(fd); sceKernelClose(fd); }
    return w == n && sceKernelRename(tmp, path) == 0;
}
static int get_file(const char *path, void *p, int max) {
    int fd = sceKernelOpen(path, 0, 0), n = -1;
    if (fd >= 0) { n = (int)sceKernelRead(fd, p, max); sceKernelClose(fd); }
    return n;
}

// ---------- the toys ----------
#define NT 7               // a real pad takes 7 toys
#define TAG 180            // NTAG213: 45 pages of 4 bytes
typedef struct {
    int pad;               // 0 = not on the pad, 1 middle, 2 left, 3 right
    uint8_t img[TAG];
    uint32_t id;           // character number (0 = vehicle or gadget)
    volatile int dirty;    // the game wrote to it
    int writes;
    char file[64], name[64];
} Toy;
static Toy g_toy[NT];      // index on the pad = place in this list + 1
static uint64_t g_off_at[NT];

static uint32_t le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void pl(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t rol(uint32_t v, int n) { return v << n | v >> (32 - n); }
static const uint32_t KEY[4] = {0xb0f6fe55, 0x410bbf62, 0xb47cb3c9, 0x7b293e97};
static void tea(uint8_t *b, const uint32_t *k, int enc) {
    uint32_t a = le(b), c = le(b + 4), s = enc ? 0 : 0xC6EF3720;
    for (int i = 0; i < 32; i++) {
        if (enc) {
            s += 0x9E3779B9;
            a += ((c << 4) + k[0]) ^ (c + s) ^ ((c >> 5) + k[1]);
            c += ((a << 4) + k[2]) ^ (a + s) ^ ((a >> 5) + k[3]);
        } else {
            c -= ((a << 4) + k[2]) ^ (a + s) ^ ((a >> 5) + k[3]);
            a -= ((c << 4) + k[0]) ^ (c + s) ^ ((c >> 5) + k[1]);
            s -= 0x9E3779B9;
        }
    }
    pl(b, a); pl(b + 4, c);
}
// a character's own key comes from its serial number
static uint32_t scramble(const uint8_t *uid, int n) {
    uint8_t b[24];
    static const uint8_t C[17] = {0xB7, 0xD5, 0xD7, 0xE6, 0xE7, 0xBA, 0x3C, 0xA8, 0xD8, 0x75, 0x47, 0x68, 0xCF, 0x23, 0xE9, 0xFE, 0xAA};
    memcpy(b, uid, 7); memcpy(b + 7, C, 17);
    b[n * 4 - 1] = 0xAA;
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = le(b + 4 * i) + rol(v, 7) + rol(v, 22) - v;
    return v;
}
static uint32_t toy_id(const uint8_t *img) {         // 0 = not a character
    uint8_t uid[7], d[8];
    uint32_t k[4];
    memcpy(uid, img, 3); memcpy(uid + 3, img + 4, 4);
    for (int i = 0; i < 4; i++) k[i] = scramble(uid, 3 + i);
    memcpy(d, img + 36 * 4, 8);
    tea(d, k, 0);
    return le(d) == le(d + 4) && le(d) && le(d) < 1000 ? le(d) : 0;
}

// ---------- reports waiting for the game ----------
#define NQ 64
static uint8_t g_q[NQ][32];
static int g_qh, g_qt;                               // under g_lock
static void push(const uint8_t *r) {
    int n = (g_qt + 1) % NQ;
    if (n == g_qh) return;                           // full: cannot happen in practice (64 waiting)
    memcpy(g_q[g_qt], r, 32);
    g_qt = n;
}
static void answer(uint8_t type, uint8_t seq, const uint8_t *p, int n) {   // 55 <len> <seq> <payload> <sum>
    uint8_t r[32];
    memset(r, 0, sizeof r);
    r[0] = type; r[1] = n + 1; r[2] = seq;
    memcpy(r + 3, p, n);
    for (int i = 0; i < n + 3; i++) r[n + 3] += r[i];
    push(r);
}
static void toy_event(int i, int off) {              // 56 0b <pad> 00 <index> <0 put on, 1 taken off> <serial> <sum>
    const Toy *t = &g_toy[i];
    uint8_t p[10] = {0, i + 1, off};
    memcpy(p + 3, t->img, 3); memcpy(p + 6, t->img + 4, 4);
    answer(0x56, t->pad, p, 10);
}

// ---------- the pad itself ----------
typedef struct { uint8_t mode, r, g, b, a[3]; } Light;   // mode 0 color, 2 fade (time, count), 3 flash (on, off, count), 5 random
static Light g_light[3];
static volatile int g_lchange, g_opens, g_cmds;
static volatile int g_awake;                             // 1 the game said hello, 2 number game done, 3 it was told which toys are there
static volatile uint64_t g_awake_at;
static uint32_t g_rng[4];
static uint32_t rng(void) {
    uint32_t *x = g_rng, e = x[0] - rol(x[1], 21);
    x[0] = x[1] ^ rol(x[2], 19);
    x[1] = x[2] + rol(x[3], 6);
    x[2] = x[3] + e;
    x[3] = e + x[0];
    return x[3];
}
static void light(int pad, uint8_t mode, const uint8_t *rgb, uint8_t a, uint8_t b, uint8_t c) {
    for (int i = 0; i < 3; i++) if (!pad || pad == i + 1) g_light[i] = (Light){mode, rgb[0], rgb[1], rgb[2], {a, b, c}};
    g_lchange++;
}
static void command(const uint8_t *d, int len) {     // a message from the game (called under g_lock)
    static int logged;
    uint8_t p[24], sum = 0;
    if (len > 32) len = 32;
    if (len < 5 || d[0] != 0x55 || d[1] < 2 || d[1] + 2 >= len) return;
    int n = d[1] - 2;                                // payload length
    for (int i = 0; i < d[1] + 2; i++) sum += d[i];
    int good = sum == d[d[1] + 2];
    uint8_t cmd = d[2], seq = d[3];
    const uint8_t *a = d + 4;
    if ((logged < 600 || (cmd & 0xf0) == 0xb0 || !good) && logged < 5000) {
        char hx[3 * 32 + 1];
        hexs(hx, d, d[1] + 3);
        logged++;
        logw("game: %s%s", hx, good ? "" : " (bad sum)");
    }
    if (!good) return;
    g_cmds++;
    memset(p, 0, sizeof p);
    const Toy *t = 0;
    switch (cmd) {
    case 0xB0:                                       // hello -> who we are
        g_qh = g_qt = 0;
        answer(0x55, seq, (const uint8_t *)"\x28\x63\x29 LEGO 2014", 13);
        g_awake = 1;
        return;
    case 0xB1:                                       // start of the number game: both sides count from the same number
        if (n < 8) return;
        memcpy(p, a, 8); tea(p, KEY, 0);
        g_rng[0] = 0xF1EA5EED; g_rng[1] = g_rng[2] = g_rng[3] = le(p);
        for (int i = 0; i < 42; i++) rng();
        memmove(p, p + 4, 4); memset(p + 4, 0, 4);
        tea(p, KEY, 1);
        answer(0x55, seq, p, 8);
        return;
    case 0xB3:                                       // next number, please
        if (n < 8) return;
        memcpy(p, a, 8); tea(p, KEY, 0);
        memmove(p + 4, p, 4); pl(p, rng());
        tea(p, KEY, 1);
        answer(0x55, seq, p, 8);
        if (g_awake == 1) { g_awake_at = sceKernelGetProcessTime(); g_awake = 2; }
        return;
    case 0xC0: if (n >= 4) light(a[0], 0, a + 1, 0, 0, 0); break;
    case 0xC2: if (n >= 6) light(a[0], 2, a + 3, a[1], a[2], 0); break;
    case 0xC3: if (n >= 7) light(a[0], 3, a + 4, a[1], a[2], a[3]); break;
    case 0xC5: if (n >= 3) { const uint8_t w[3] = {255, 255, 255}; light(a[0], 5, w, a[1], a[2], 0); } break;
    case 0xC6: for (int i = 0; i < 3 && 6 * i + 6 <= n; i++) if (a[6 * i]) light(i + 1, 2, a + 6 * i + 3, a[6 * i + 1], a[6 * i + 2], 0); break;
    case 0xC7: for (int i = 0; i < 3 && 7 * i + 7 <= n; i++) if (a[7 * i]) light(i + 1, 3, a + 7 * i + 4, a[7 * i + 1], a[7 * i + 2], a[7 * i + 3]); break;
    case 0xC8: for (int i = 0; i < 3 && 4 * i + 4 <= n; i++) if (a[4 * i]) light(i + 1, 0, a + 4 * i + 1, 0, 0, 0); break;
    case 0xD0: {                                     // which toys are there
        int k = 0;
        for (int i = 0; i < NT; i++) if (g_toy[i].pad) { p[k] = g_toy[i].pad << 4 | (i + 1); k += 2; }
        answer(0x55, seq, p, k);
        return;
    }
    case 0xD2:                                       // read 4 pages; like the real chip: after the last page comes page 0 again
        if (n < 2) return;
        if (a[0] >= 1 && a[0] <= NT && g_toy[a[0] - 1].pad) t = &g_toy[a[0] - 1];
        if (!t || a[1] >= TAG / 4) p[0] = t ? 0xF0 : 0xF2;
        else for (int i = 0; i < 4; i++) {
            int pg = (a[1] + i) % (TAG / 4);
            if (pg < 43) memcpy(p + 1 + 4 * i, t->img + 4 * pg, 4);   // 43, 44 = password: the chip never shows it
        }
        answer(0x55, seq, p, 17);
        return;
    case 0xD3:                                       // write one page
        if (n < 6) return;
        if (a[0] >= 1 && a[0] <= NT && g_toy[a[0] - 1].pad) t = &g_toy[a[0] - 1];
        if (!t) p[0] = 0xF2;
        else if (a[1] < 4 || a[1] > 39) p[0] = 0xF0; // never the serial number or the chip's settings
        else {
            Toy *w = &g_toy[a[0] - 1];
            if (memcmp(w->img + 4 * a[1], a + 2, 4) != 0) { memcpy(w->img + 4 * a[1], a + 2, 4); w->dirty = 1; w->id = toy_id(w->img); }
            w->writes++;
        }
        answer(0x55, seq, p, 1);
        return;
    case 0xD4:                                       // which character is it
        if (n < 8) return;
        memcpy(p + 1, a, 8); tea(p + 1, KEY, 0);
        if (p[1] >= 1 && p[1] <= NT && g_toy[p[1] - 1].pad) t = &g_toy[p[1] - 1];
        p[0] = !t ? 0xF2 : t->id ? 0 : 0xF9;
        pl(p + 1, t ? t->id : 0);
        tea(p + 1, KEY, 1);
        answer(0x55, seq, p, 9);
        return;
    case 0xE1: case 0xE5: break;
    default: logw("unknown command %02x", cmd); break;
    }
    answer(0x55, seq, p, 0);                         // "ok"
}

// ---------- toys from the app ----------
// pad.txt: "<1-7>=<pad>|<tag file>|<name>" for every toy on the pad, then "end". A toy keeps its number as long as the app keeps it.
typedef struct { int pad; char file[64], name[64]; } Want;
static void parse_pad(char *b, Want *w) {
    memset(w, 0, NT * sizeof *w);
    for (char *l = b, *e; l && *l; l = e) {
        e = strchr(l, '\n');
        if (e) *e++ = 0;
        char *c = strchr(l, '\r');
        if (c) *c = 0;
        if (l[0] < '1' || l[0] > '0' + NT || l[1] != '=' || l[2] < '1' || l[2] > '3' || l[3] != '|') continue;
        Want *x = &w[l[0] - '1'];
        char *f = l + 4, *m = strchr(f, '|');
        if (!m) continue;
        *m++ = 0;
        if (!*f || strlen(f) >= sizeof x->file || strchr(f, '/') || strstr(f, "..")) continue;
        x->pad = l[2] - '0';
        strcpy(x->file, f);
        strncpy(x->name, m, sizeof x->name - 1);
    }
}
static void save_toy(int i) {
    uint8_t img[TAG];
    char path[128];
    Toy *t = &g_toy[i];
    lk(&g_lock);
    int d = t->dirty;
    t->dirty = 0;
    memcpy(img, t->img, TAG);
    ulk(&g_lock);
    if (!d) return;
    snprintf(path, sizeof path, DIR "tags/%s", t->file);
    if (put_file(path, img, TAG, 1)) logw("saved %s (%s)", t->file, t->name);
    else { t->dirty = 1; logw("could NOT save %s", t->file); }
}
#define OFF_US 300000      // a spot stays empty this long before the next toy goes on it
static void pad_step(uint64_t now) {                 // worker, every 0.1 s
    static char last[2048], buf[2048];
    static Want want[NT];
    static int have, bad[NT];
    int n = get_file(DIR "pad.txt", buf, sizeof buf - 1);
    if (n >= 0) {
        buf[n] = 0;
        if (strstr(buf, "\nend") && strcmp(buf, last) != 0) { strcpy(last, buf); parse_pad(buf, want); have = 1; memset(bad, 0, sizeof bad); }
    }
    if (g_awake == 2 && now - g_awake_at >= OFF_US) {  // new connection: the game doesn't ask, the pad tells it what is there
        int k = 0;
        lk(&g_lock);
        if (g_awake == 2) { for (int i = 0; i < NT; i++) if (g_toy[i].pad) { toy_event(i, 0); k++; } g_awake = 3; }
        ulk(&g_lock);
        logw("connected, %d toys on the pad", k);
    }
    if (!have) return;
    for (int i = 0; i < NT; i++) {
        Toy *t = &g_toy[i];
        if (t->pad && (t->pad != want[i].pad || strcmp(t->file, want[i].file) != 0)) {      // take it off
            save_toy(i);
            if (t->dirty) continue;
            lk(&g_lock);
            if (g_awake == 3) toy_event(i, 1);
            t->pad = 0;
            ulk(&g_lock);
            g_off_at[i] = now;
            g_lchange++;
            logw("off: %d %s", i + 1, t->name);
        }
        if (!t->pad && want[i].pad && !bad[i] && (!g_off_at[i] || now - g_off_at[i] >= OFF_US)) {   // put it on
            uint8_t img[TAG + 1];
            char path[128];
            snprintf(path, sizeof path, DIR "tags/%s", want[i].file);
            if (get_file(path, img, sizeof img) != TAG) { bad[i] = 1; logw("no tag %s", want[i].file); continue; }
            lk(&g_lock);
            memcpy(t->img, img, TAG);
            t->id = toy_id(img);
            t->dirty = t->writes = 0;
            strcpy(t->file, want[i].file);
            strcpy(t->name, want[i].name);
            t->pad = want[i].pad;
            if (g_awake == 3) toy_event(i, 0);
            ulk(&g_lock);
            g_lchange++;
            logw("on: %d pad %d %s (character %u)", i + 1, t->pad, t->name, t->id);
        }
    }
    for (int i = 0; i < NT; i++) if (g_toy[i].dirty) save_toy(i);
}
static void state_step(uint64_t now) {               // lights and toys for the app
    static int seen = -1, opens = -1;
    static uint64_t at;
    if ((g_lchange == seen && g_opens == opens && now - at < 5000000) || now - at < 100000) return;
    seen = g_lchange; opens = g_opens; at = now;
    char s[1500];
    int n = snprintf(s, sizeof s, "ver=0.12\nopen=%d\nawake=%d\ncmds=%d\n", g_opens, g_awake, g_cmds);
    for (int i = 0; i < 3; i++) {
        Light l = g_light[i];
        n += snprintf(s + n, sizeof s - n, "light%d=%d,%d,%d,%d,%d,%d,%d\n", i + 1, l.mode, l.r, l.g, l.b, l.a[0], l.a[1], l.a[2]);
    }
    for (int i = 0; i < NT; i++) if (g_toy[i].pad) n += snprintf(s + n, sizeof s - n, "toy%d=%d|%s|%d\n", i + 1, g_toy[i].pad, g_toy[i].file, g_toy[i].writes);
    n += snprintf(s + n, sizeof s - n, "end\n");
    put_file(DIR "state.txt", s, n, 0);
}

// ---------- pretend USB device ----------
static volatile int g_fake;
static uint64_t g_fdev[32], g_fhnd[32];
static libusb_device *g_flist[2];
#define NX 128                                       // the game takes 32 per connection and never gives them back
static struct libusb_transfer g_ft[NX];
static int g_ftn;
static struct libusb_transfer *g_in[64];             // reads the game is waiting for (under g_lock)
static int g_inh, g_int;
struct libusb_endpoint_descriptor {                  // (the SDK header only names it) 0x20 bytes
    uint8_t bLength, bDescriptorType, bEndpointAddress, bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t bInterval, bRefresh, bSynchAddress;
    const unsigned char *extra;
    int32_t extra_length;
};
static struct libusb_endpoint_descriptor g_fep[2];
static struct libusb_interface_descriptor g_fif;
static struct libusb_interface g_fifs;
static struct libusb_config_descriptor g_fcfg;
static void fake_init(void) {
    g_fep[0].bLength = 7; g_fep[0].bDescriptorType = 5; g_fep[0].bEndpointAddress = 0x81; g_fep[0].bmAttributes = 3;
    g_fep[0].wMaxPacketSize = 32; g_fep[0].bInterval = 1;
    g_fep[1] = g_fep[0]; g_fep[1].bEndpointAddress = 0x01;
    g_fif.bLength = 9; g_fif.bDescriptorType = 4; g_fif.bNumEndpoints = 2; g_fif.bInterfaceClass = 3; g_fif.endpoint = g_fep;
    g_fifs.altsetting = &g_fif; g_fifs.num_altsetting = 1;
    g_fcfg.bLength = 9; g_fcfg.bDescriptorType = 2; g_fcfg.wTotalLength = 41; g_fcfg.bNumInterfaces = 1;
    g_fcfg.bConfigurationValue = 1; g_fcfg.bmAttributes = 0x80; g_fcfg.MaxPower = 250; g_fcfg.interface = &g_fifs;
}
static GAPI int32_t f_GetDeviceList(libusb_device ***list) {
    g_flist[0] = g_fake ? (libusb_device *)g_fdev : 0;
    if (list) *list = g_flist;
    return g_fake ? 1 : 0;
}
static GAPI void f_FreeDeviceList(libusb_device **list, int32_t unref) { (void)list; (void)unref; }
static GAPI int32_t f_GetDeviceDescriptor(libusb_device *dev, struct libusb_device_descriptor *d) {
    if (!d) return 0;
    memset(d, 0, sizeof *d);
    if (dev != (libusb_device *)g_fdev) return 0;    // a device from an older list: nothing the game wants
    d->bLength = 18; d->bDescriptorType = 1; d->bcdUSB = 0x0200; d->bMaxPacketSize0 = 32;
    d->idVendor = 0x0E6F; d->idProduct = 0x0241; d->bcdDevice = 0x0200;
    d->iManufacturer = 1; d->iProduct = 2; d->iSerialNumber = 3; d->bNumConfigurations = 1;
    return 0;
}
static GAPI uint8_t f_GetBusNumber(libusb_device *dev) { (void)dev; return 1; }
static GAPI uint8_t f_GetDeviceAddress(libusb_device *dev) { (void)dev; return 0x55; }
static GAPI libusb_device_handle *f_OpenDeviceWithVidPid(uint16_t v, uint16_t p) {
    if (!g_fake || v != 0x0E6F || p != 0x0241) return 0;
    lk(&g_lock);
    g_inh = g_int = g_qh = g_qt = 0;
    g_awake = 0;
    g_opens++;
    ulk(&g_lock);
    logw("pretend pad: opened by the game (%d)", g_opens);
    return (libusb_device_handle *)g_fhnd;
}
static GAPI int32_t f_GetConfigDescriptor(libusb_device *dev, uint8_t i, struct libusb_config_descriptor **c) {
    (void)dev; (void)i;
    if (c) *c = &g_fcfg;
    return 0;
}
static GAPI void f_FreeConfigDescriptor(struct libusb_config_descriptor *c) { (void)c; }
static GAPI int32_t f_KernelDriverActive(libusb_device_handle *h, int32_t n) { (void)h; (void)n; return 1; }   // the game insists on 1
static GAPI int32_t f_ok(void) { return 0; }         // DetachKernelDriver, ClaimInterface, ResetDevice
static GAPI int32_t f_CheckConnected(libusb_device_handle *h) { (void)h; return g_fake ? 0 : -1; }
static GAPI int32_t f_GetMaxPacketSize(libusb_device *dev, uint8_t ep) { (void)dev; (void)ep; return 32; }
static GAPI struct libusb_transfer *f_AllocTransfer(int32_t iso) {
    (void)iso;
    struct libusb_transfer *t = &g_ft[(unsigned)__atomic_fetch_add(&g_ftn, 1, __ATOMIC_SEQ_CST) % NX];
    memset(t, 0, sizeof *t);
    return t;
}
static GAPI void f_FillInterruptTransfer(struct libusb_transfer *t, libusb_device_handle *h, unsigned char ep, unsigned char *buf,
                                         int32_t len, libusb_transfer_cb_fn cb, void *ud, uint32_t to) {
    if (!t) return;
    t->dev_handle = h; t->endpoint = ep; t->type = 3; t->timeout = to; t->buffer = buf; t->length = len;
    t->callback = cb; t->user_data = ud;
}
static GAPI int32_t f_SubmitTransfer(struct libusb_transfer *t) {
    if (!t) return -1;
    lk(&g_lock);
    if (t->endpoint & 0x80) {
        int n = (g_int + 1) % 64;
        if (n != g_inh) { g_in[g_int] = t; g_int = n; }
    } else if (t->buffer) {                          // a message: done right here (the game's "sent" callback does nothing)
        command(t->buffer, t->length);
        t->status = 0; t->actual_length = t->length;
    }
    ulk(&g_lock);
    return 0;
}
static GAPI int32_t f_HandleEvents(void) { sceKernelUsleep(20000); return 0; }   // the pump thread does the work
// hands waiting reports to the game. 1 = did something
static int pump(void) {
    struct libusb_transfer *t = 0;
    lk(&g_lock);
    if (g_fake && g_qh != g_qt && g_inh != g_int) {
        t = g_in[g_inh];
        g_inh = (g_inh + 1) % 64;
        memcpy(t->buffer, g_q[g_qh], 32);
        g_qh = (g_qh + 1) % NQ;
    }
    ulk(&g_lock);
    if (!t) return 0;
    t->status = 0;
    t->actual_length = t->length;
    t->callback(t);                                  // the game takes the report and asks for the next one in here
    return 1;
}

// ---------- pointing the game's jump entries at us ----------
typedef struct { const char *name; uint64_t plt, got; void *hook; } Fk;
#define NFAKE 18
static const Fk g_fk[NFAKE] = {                      // GetDeviceList last: nothing is found before everything is ours
    {"KernelDriverActive",      0x23bab80, 0x2e5ff10, (void *)f_KernelDriverActive},
    {"DetachKernelDriver",      0x23bab90, 0x2e5ff18, (void *)f_ok},
    {"ClaimInterface",          0x23baba0, 0x2e5ff20, (void *)f_ok},
    {"GetMaxPacketSize",        0x23babb0, 0x2e5ff28, (void *)f_GetMaxPacketSize},
    {"AllocTransfer",           0x23babc0, 0x2e5ff30, (void *)f_AllocTransfer},
    {"FillInterruptTransfer",   0x23babd0, 0x2e5ff38, (void *)f_FillInterruptTransfer},
    {"SubmitTransfer",          0x23babe0, 0x2e5ff40, (void *)f_SubmitTransfer},
    {"FreeConfigDescriptor",    0x23babf0, 0x2e5ff48, (void *)f_FreeConfigDescriptor},
    {"ResetDevice",             0x23bac00, 0x2e5ff50, (void *)f_ok},
    {"GetDeviceDescriptor",     0x23bac10, 0x2e5ff58, (void *)f_GetDeviceDescriptor},
    {"GetBusNumber",            0x23bac20, 0x2e5ff60, (void *)f_GetBusNumber},
    {"GetDeviceAddress",        0x23bac30, 0x2e5ff68, (void *)f_GetDeviceAddress},
    {"OpenDeviceWithVidPid",    0x23bac40, 0x2e5ff70, (void *)f_OpenDeviceWithVidPid},
    {"GetConfigDescriptor",     0x23bac50, 0x2e5ff78, (void *)f_GetConfigDescriptor},
    {"CheckConnected",          0x23bac70, 0x2e5ff88, (void *)f_CheckConnected},
    {"HandleEvents",            0x23bac80, 0x2e5ff90, (void *)f_HandleEvents},
    {"FreeDeviceList",          0x23bac60, 0x2e5ff80, (void *)f_FreeDeviceList},
    {"GetDeviceList",           0x23bab70, 0x2e5ff08, (void *)f_GetDeviceList},
};
static uint8_t g_saved[NFAKE][16];
static int g_npatch;
static void write16(uint64_t at, const uint8_t *b) { // safe while other threads run: "jump to itself" first, the first 2 bytes last
    volatile uint16_t *head = (volatile uint16_t *)at;
    *head = 0xFEEB;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy((uint8_t *)at + 2, b + 2, 14);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *head = (uint16_t)(b[0] | b[1] << 8);
}
static int entries_ok(void) {                        // look only: are all 18 exactly the jump entries we expect
    for (int i = 0; i < NFAKE; i++) {
        uint64_t at = g_base + g_fk[i].plt;
        const uint8_t *p = (const uint8_t *)at;
        if (!readable(at, 16) || p[0] != 0xFF || p[1] != 0x25 || p[6] != 0x68 || p[11] != 0xE9 ||
            at + 6 + *(const int32_t *)(p + 2) != g_base + g_fk[i].got) { logw("%s: not the entry we expect", g_fk[i].name); return 0; }
    }
    return 1;
}
static int entries_take(void) {
    uint64_t a = g_base + 0x23bab70;
    if (sceKernelMprotect((void *)a, 0x120, VM_PROT_ALL) != 0) { logw("can't change the jump entries"); return 0; }
    for (int i = 0; i < NFAKE; i++) {
        uint8_t b[16] = {0xFF, 0x25, 0, 0, 0, 0};    // jmp [rip+0] ; dq target ; nop nop
        uint64_t t = (uint64_t)g_fk[i].hook, at = g_base + g_fk[i].plt;
        memcpy(b + 6, &t, 8);
        b[14] = b[15] = 0x90;
        memcpy(g_saved[i], (const void *)at, 16);
        write16(at, b);
        g_npatch = i + 1;
    }
    return 1;
}
static void entries_back(void) { while (g_npatch > 0) { g_npatch--; write16(g_base + g_fk[g_npatch].plt, g_saved[g_npatch]); } }

// ---------- when to start ----------
// 1 = the game's USB code runs and it waits for a Toy Pad
static int game_ready(void) {
    if (!*(volatile uint64_t *)(g_base + 0x2fdfe38) || !*(volatile uint64_t *)(g_base + 0x2fdfe40)) return 0;   // its event flag, semaphore
    uint64_t o = *(volatile uint64_t *)(g_base + 0x2fb58d0);                                                  // the pad it looks for
    if (!o || !readable(o, 0x30)) return 0;
    return *(volatile uint32_t *)(o + 0x18) == 0x02410e6f;
}
static int real_pad(void) { return *(volatile uint64_t *)(g_base + 0x2fdfe28) != 0; }                        // its list of found pads
// Safety net, start.txt: 0 fine, 1 the last start isn't proven yet, 2 a 60 s start isn't proven yet. Anything but 0 at load = wait 60 s this time,
// once that start went fine for 20 s the next one is short again (never off for good)
static int g_mark;
static void mark_write(int v) {
    char c = '0' + v;
    int fd = sceKernelOpen(DIR "start.txt", 0x0001 | 0x0200 | 0x0400, 0777);
    if (fd >= 0) { sceKernelWrite(fd, &c, 1); sceKernelFsync(fd); sceKernelClose(fd); }
    g_mark = v;
}
static int mark_start(void) {                        // at load: seconds to wait
    char c = '0';
    if (get_file(DIR "start.txt", &c, 1) != 1) c = '0';
    g_mark = c >= '0' && c <= '3' ? c - '0' : 0;
    return g_mark ? 60 : 2;
}
static void mark_trying(void) { mark_write(g_mark ? 2 : 1); }       // right before taking over
//TEST-END

static void *pump_thread(void *arg) {
    (void)arg;
    for (;;) {
        int n = 0;
        while (n < 8 && pump()) n++;
        sceKernelUsleep(n ? 1000 : 2000);
    }
    return 0;
}
static void *worker(void *arg) {
    (void)arg;
    int wait = mark_start();
    if (wait > 2) logw("the last start didn't finish: waiting 60 s this time");
    uint64_t since = 0;
    for (;;) {
        uint64_t now = sceKernelGetProcessTime();
        if (!game_ready()) since = 0;
        else if (!since) { since = now; logw("the game waits for a Toy Pad"); }
        else if (now - since >= (uint64_t)wait * 1000000) break;
        log_flush();
        sceKernelUsleep(250000);
    }
    if (real_pad()) { logw("a real Toy Pad is plugged in: staying off"); log_flush(); notify("LEGO Dimensions: Using your real toy pad"); return 0; }
    if (!entries_ok()) { log_flush(); notify("LEGO Dimensions: Couldnt start, check the log"); return 0; }
    fake_init();
    logw("taking over");
    log_flush();
    mark_trying();
    if (!entries_take()) { mark_write(0); log_flush(); notify("LEGO Dimensions: Couldnt start, check the log"); return 0; }
    OrbisPthread th;
    int r = scePthreadCreate(&th, NULL, pump_thread, NULL, "legopad_pump");
    if (r != 0) { entries_back(); mark_write(0); logw("no pump thread (0x%x)", r); log_flush(); return 0; }
    uint64_t at = sceKernelGetProcessTime();
    pad_step(at);                                    // toys that are already chosen are there from the start
    g_fake = 1;
    logw("pretend pad plugged in");
    int said = 0;
    for (;;) {
        uint64_t now = sceKernelGetProcessTime();
        pad_step(now);
        state_step(now);
        log_flush();
        if (!said && g_awake == 3) { said = 1; notify("LEGO Dimensions: Fake Toy Pad Connected"); }
        if (g_mark && now - at > 20000000ULL) { logw(g_mark == 2 ? "start went fine, the next one is short again" : "start went fine"); mark_write(0); }
        sceKernelUsleep(100000);
    }
    return 0;
}

s32 attr_public plugin_load(s32 argc, const char *argv[]) {   // only checks the game and starts the worker; touches nothing
    (void)argc; (void)argv;
    g_t0 = sceKernelGetProcessTime();
    sceKernelMkdir("/data/legopad", 0777);
    sceKernelMkdir("/data/legopad/tags", 0777);
    g_fd = sceKernelOpen(DIR "log.txt", 0x0001 | 0x0200 | 0x0400, 0777);   // a new log every start
    logw("=== legopad 0.12");
    struct proc_info pi;
    memset(&pi, 0, sizeof pi);
    int r = sys_sdk_proc_info(&pi);
    char ver[8] = {0};
    memcpy(ver, pi.version, 6);
    logw("proc_info ret=%d title=%.16s version=%s base=0x%lx", r, pi.titleid, ver, (unsigned long)pi.base_address);
    static const uint8_t SIG[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50, 0x49, 0x89};   // its send function
    if (r != 0 || strncmp(pi.titleid, "CUSA01176", 9) != 0 || !readable(pi.base_address + 0x517970, 16) ||
        memcmp((const void *)(pi.base_address + 0x517970), SIG, 16) != 0 || !readable(pi.base_address + 0x2fdfe28, 0x30) ||
        !readable(pi.base_address + 0x2fb58d0, 8)) {
        logw("not LEGO Dimensions 01.24: doing nothing");
        log_flush();
        return 0;
    }
    g_base = pi.base_address;
    OrbisPthread th;
    int t = scePthreadCreate(&th, NULL, worker, NULL, "legopad");
    logw("worker thread start ret=%d", t);
    if (t != 0) log_flush();
    return 0;
}
s32 attr_public plugin_unload(s32 argc, const char *argv[]) { (void)argc; (void)argv; g_fake = 0; entries_back(); logw("=== stop"); log_flush(); return 0; }
s32 attr_module_hidden module_start(s64 argc, const void *args) { return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { return 0; }
