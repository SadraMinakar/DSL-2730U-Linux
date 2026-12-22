/* DoomGeneric: RGB565 frames and sound events out, two-byte key events back over one LAN TCP connection. */
#include "doomgeneric.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#if DOOMGENERIC_RESX != 320 || DOOMGENERIC_RESY != 200
#error This viewer expects 320x200 pixels.
#endif
#define PORT 9090
#define FRAME_INTERVAL_US 50000
static int peer = -1;
static int pending_press = -1;
static uint64_t started_us, next_frame_us;
extern unsigned char *I_VideoBuffer;
static unsigned char palette_lo[256], palette_hi[256];
static unsigned char frame[320 * 200 * 2];

void DL_PaletteEntry(int index, unsigned r, unsigned g, unsigned b)
{
    unsigned packed = ((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3);
    palette_lo[index] = (unsigned char)packed;
    palette_hi[index] = (unsigned char)(packed >> 8);
}


static uint64_t monotonic_us(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) < 0) {
        perror("clock_gettime");
        exit(1);
    }
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void write_all(const void *data, size_t size)
{
    const unsigned char *p = data;
    while (size) {
        ssize_t n = send(peer, p, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { perror("send to viewer"); exit(1); }
        if (!n) { fputs("Viewer disconnected.\n", stderr); exit(1); }
        p += n;
        size -= (size_t)n;
    }
}

void DG_Init(void)
{
    struct sockaddr_in dest;
    struct timeval timeout = {3, 0};
    int yes = 1;
    peer = socket(AF_INET, SOCK_STREAM, 0);
    if (peer < 0) { perror("socket"); exit(1); }
    memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    dest.sin_port = htons(PORT);
    if (inet_pton(AF_INET, "192.168.1.2", &dest.sin_addr) != 1) exit(1);
    setsockopt(peer, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    if (connect(peer, (struct sockaddr *)&dest, sizeof(dest)) < 0) {
        perror("connect to viewer at 192.168.1.2:9090");
        exit(1);
    }
    write_all("DLK2", 4);
    started_us = monotonic_us();
    printf("Connected to Doom viewer; streaming RGB565 up to 20 fps with PC-side sound effects.\n");
    fflush(stdout);
}

void DG_SetWindowTitle(const char *title) { (void)title; }
uint32_t DG_GetTicksMs(void) { return (uint32_t)((monotonic_us() - started_us) / 1000); }

void DG_SleepMs(uint32_t ms)
{
    struct timespec remain;
    remain.tv_sec = ms / 1000;
    remain.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&remain, &remain) < 0 && errno == EINTR) {}
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    unsigned char b;
    ssize_t n;
    for (;;) {
        n = recv(peer, &b, 1, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (n < 0) { perror("receive key"); exit(1); }
        if (n == 0) { puts("Viewer disconnected."); exit(0); }
        if (pending_press < 0) {
            if (b > 1) { fputs("Invalid key event from viewer.\n", stderr); exit(1); }
            pending_press = b;
        } else {
            *pressed = pending_press;
            *key = b;
            pending_press = -1;
            return 1;
        }
    }
}

void DG_DrawFrame(void)
{
    uint64_t now = monotonic_us();
    if (now < next_frame_us) return;
    if (!next_frame_us || now - next_frame_us > FRAME_INTERVAL_US)
        next_frame_us = now;
    next_frame_us += FRAME_INTERVAL_US;
    /* Pack visible pixels directly from Doom's indexed framebuffer. */
    for (unsigned i = 0; i < 320u * 200u; ++i) {
        unsigned index = I_VideoBuffer[i];
        frame[2 * i] = palette_lo[index];
        frame[2 * i + 1] = palette_hi[index];
    }
    write_all("F", 1);
    write_all(frame, sizeof(frame));
}

#define CHANNELS 32
static uint64_t end_us[CHANNELS];
static int volume[CHANNELS], separation[CHANNELS];
static boolean prefix;
static snddevice_t devices[] = {SNDDEVICE_SB};

static boolean sfx_init(boolean use_prefix)
{
    prefix = use_prefix;
    return true;
}

static void sfx_name(sfxinfo_t *sfx, char name[9])
{
    if (sfx->link) sfx = sfx->link;
    snprintf(name, 9, prefix ? "DS%.6s" : "%.8s", sfx->name);
}

static int sfx_lump(sfxinfo_t *sfx)
{
    char name[9];
    sfx_name(sfx, name);
    return W_CheckNumForName(name);
}

static boolean sfx_playing(int ch)
{
    return ch >= 0 && ch < CHANNELS && monotonic_us() < end_us[ch];
}

static void sfx_stop(int ch)
{
    if (ch >= 0 && ch < CHANNELS && end_us[ch]) {
        unsigned char msg[] = {'X', (unsigned char)ch};
        end_us[ch] = 0;
        write_all(msg, sizeof(msg));
    }
}

static void sfx_params(int ch, int vol, int sep)
{
    if (sfx_playing(ch) && (volume[ch] != vol || separation[ch] != sep)) {
        unsigned char msg[] = {'U', (unsigned char)ch, (unsigned char)vol, (unsigned char)sep};
        volume[ch] = vol;
        separation[ch] = sep;
        write_all(msg, sizeof(msg));
    }
}

static int sfx_start(sfxinfo_t *sfx, int ch, int vol, int sep)
{
    const unsigned char *p;
    unsigned len, rate, count;
    int lump = sfx_lump(sfx);
    char name[9];
    unsigned char msg[12] = {'S'};
    if (ch < 0 || ch >= CHANNELS || lump < 0) return -1;
    len = W_LumpLength(lump);
    if (len < 8) return -1;
    p = W_CacheLumpNum(lump, PU_STATIC);
    rate = (unsigned)p[2] | ((unsigned)p[3] << 8);
    count = (unsigned)p[4] | ((unsigned)p[5] << 8) | ((unsigned)p[6] << 16) | ((unsigned)p[7] << 24);
    if (p[0] != 3 || p[1] != 0 || rate < 4000 || count > len - 8 || count <= 48) {
        W_ReleaseLumpNum(lump);
        return -1;
    }
    W_ReleaseLumpNum(lump);
    sfx_name(sfx, name);
    msg[1] = (unsigned char)ch;
    msg[2] = (unsigned char)vol;
    msg[3] = (unsigned char)sep;
    memcpy(msg + 4, name, strlen(name));
    volume[ch] = vol;
    separation[ch] = sep;
    end_us[ch] = monotonic_us() + (uint64_t)(count - 32) * 1000000 / rate;
    write_all(msg, sizeof(msg));
    return ch;
}

static void sfx_noop(void) {}

sound_module_t DL_sound_module = {
    devices, sizeof(devices) / sizeof(devices[0]), sfx_init, sfx_noop,
    sfx_lump, sfx_noop, sfx_params, sfx_start, sfx_stop, sfx_playing, NULL
};

/* The PC owns the soundtrack; no audio samples or synthesis on the router. */
static char song_name[9];
static boolean song_active;

void DL_MusicName(const char *name)
{
    memset(song_name, 0, sizeof(song_name));
    snprintf(song_name, sizeof(song_name), "%.8s", name);
}

static boolean music_init(void) { return true; }
static void music_stop(void) { song_active = false; write_all("T", 1); }
static void music_pause(void) { if (song_active) write_all("P", 1); }
static void music_resume(void) { if (song_active) write_all("R", 1); }
static boolean music_active(void) { return song_active; }
static void *music_register(void *data, int len) { return len >= 4 ? data : NULL; }
static void music_unregister(void *handle) { (void)handle; }
static void music_volume(int volume)
{
    unsigned char msg[] = {'V', (unsigned char)volume};
    write_all(msg, sizeof(msg));
}
static void music_play(void *handle, boolean loop)
{
    unsigned char msg[10] = {'M', loop != 0};
    if (!handle || !song_name[0]) return;
    memcpy(msg + 2, song_name, 8);
    write_all(msg, sizeof(msg));
    song_active = true;
}
music_module_t DL_music_module = {
    NULL, 0, music_init, music_stop, music_volume, music_pause, music_resume,
    music_register, music_unregister, music_play, music_stop, music_active, NULL
};

int main(int argc, char **argv)
{
    int i, rgb565 = 0;
    for (i = 1; i + 1 < argc; ++i)
        if (!strcmp(argv[i], "-gfxmode")) { rgb565 = !strcmp(argv[i + 1], "rgb565"); break; }
    if (!rgb565) { fputs("Start this build with -gfxmode rgb565.\n", stderr); return 2; }
    doomgeneric_Create(argc, argv);
    for (;;) doomgeneric_Tick();
}
