/* SPDX-License-Identifier: GPL-2.0-or-later */
/* NES LAN frontend for a statically linked libretro FCEUmm core. */
#define _POSIX_C_SOURCE 200809L
#include "libretro.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define W 256u
#define H 240u
#define PORT 9092
static int fd = -1;
static volatile sig_atomic_t stopped;
static bool want_video, have_video, rgb565 = false, fast_present = true;
static size_t video_size;
#define PALETTE_WORDS 768u
static unsigned char video[1 + W * H * 2];
#define VIDEO_MIN_NS 33333334u
static unsigned char audio[3 + 4096];
static unsigned audio_count;
static uint16_t buttons;
static unsigned char input[2];
static size_t input_used;
static const char* sysdir = ".";

static void stop(int sig) { (void)sig; stopped = 1; }
static uint64_t mono_ns(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) { perror("clock"); exit(1); }
    return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}
static void sleep_until(uint64_t until) {
    while (!stopped) {
        uint64_t now = mono_ns();
        if (now >= until) return;
        uint64_t delay = until - now;
        struct timespec t = {delay / 1000000000u, delay % 1000000000u};
        if (nanosleep(&t, NULL) == 0 || errno != EINTR) return;
    }
}
static void be32(unsigned char *p, uint32_t n) {
    p[0] = n >> 24; p[1] = n >> 16; p[2] = n >> 8; p[3] = n;
}
static bool send_all(const void *data, size_t len) {
    const unsigned char *p = data;
    while (len && !stopped) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n < 0) perror("send to NES viewer");
            stopped = 1; return false;
        }
        p += n; len -= n;
    }
    return len == 0;
}
static bool connect_viewer(void) {
    struct sockaddr_in addr = {0};
    struct timeval timeout = {3, 0};
    int one = 1;
    const char *host = getenv("NES_LAN_HOST");
    if (!host) host = "192.168.1.2";
    addr.sin_family = AF_INET; addr.sin_port = htons(PORT);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid IPv4 viewer address: %s\n", host); return false;
    }
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect to NES viewer (TCP 9092)"); return false;
    }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    return true;
}

/* The optional upstream blit hook only suppresses color conversion, not NES emulation. */
bool neslan_video_enabled(void) { return want_video; }
bool neslan_fast_present(void) { return fast_present; }

/* Pixel indices and per-scanline emphasis go untouched to the viewer.
 * The palette is RGB565 in native uint32_t slots inside this core build. */
void neslan_indexed(const uint8_t *idx, const uint8_t *emph, const uint32_t *pal,
                    bool raw, bool nsf) {
    unsigned char *dst = video + 1;
    if (!idx || !emph) return;
    if (rgb565) {
        video[0] = 'F';
        for (unsigned y = 0; y < H; y++) {
            unsigned e = nsf ? 0 : emph[y * W] & 7;
            const uint32_t *row_palette = pal + ((e || raw) ? 256 + e * 64 : 0);
            unsigned mask = (e || raw) ? 63 : 255;
            for (unsigned x = 0; x < W; x++) {
                uint32_t v = row_palette[*idx++ & mask];
                *dst++ = v; *dst++ = v >> 8;
            }
        }
        video_size = 1 + W * H * 2;
        have_video = true;
        return;
    }
    video[0] = 'I';
    for (unsigned i = 0; i < PALETTE_WORDS; i++) {
        uint32_t v = pal[i];
        *dst++ = v; *dst++ = v >> 8;
    }
    for (unsigned y = 0; y < H; y++)
        *dst++ = (nsf ? 0 : emph[y * W] & 7) | (raw ? 8 : 0);
    memcpy(dst, idx, W * H);
    video_size = 1 + PALETTE_WORDS * 2 + H + W * H;
    have_video = true;
}
static void video_unused(const void *data, unsigned w, unsigned h, size_t pitch) {
    (void)data; (void)w; (void)h; (void)pitch;
}
static void audio_one(int16_t l, int16_t r) {
    uint16_t mono = (uint16_t)(((int32_t)l + r) / 2);
    if (audio_count >= (sizeof(audio)-3)/2) return;
    audio[3 + audio_count*2] = mono;
    audio[4 + audio_count*2] = mono >> 8;
    audio_count++;
}
static size_t audio_batch(const int16_t *data, size_t frames) {
    for (size_t i = 0; i < frames; i++) audio_one(data[2*i], data[2*i+1]);
    return frames;
}
static void audio_send(void) {
    if (!audio_count) return;
    audio[0] = 'A'; audio[1] = audio_count >> 8; audio[2] = audio_count;
    send_all(audio, 3 + audio_count*2);
    audio_count = 0;
}
static void input_poll(void) {
    for (unsigned i=0; i<128 && !stopped; i++) {
        ssize_t n = recv(fd, input + input_used, 2 - input_used, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n <= 0) { stopped = 1; buttons = 0; return; }
        input_used += (size_t)n;
        if (input_used != 2) continue;
        input_used = 0;
        if (input[0] < 16 && input[1] <= 1) {
            if (input[1]) buttons |= (uint16_t)(1u << input[0]);
            else buttons &= (uint16_t)~(1u << input[0]);
        } else if (input[0] == 255) buttons = 0;
    }
}
static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port || device != RETRO_DEVICE_JOYPAD || index) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)buttons;
    return id < 16 ? (buttons >> id) & 1 : 0;
}
static void log_cb(enum retro_log_level level, const char *fmt, ...) {
    if (level < RETRO_LOG_INFO) return;
    va_list ap;
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
static bool environment(unsigned cmd, void *data) {
    switch(cmd) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
        enum retro_pixel_format v = *(const enum retro_pixel_format *)data;
        return v == RETRO_PIXEL_FORMAT_RGB565;
    }
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = log_cb; return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = sysdir; return true;
    case RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE:
        *(unsigned *)data = 32000; return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool *)data = true; return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool *)data = false; return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *v = data;
        v->value = NULL;
        if (!strcmp(v->key, "fceumm_region")) v->value = "Auto";
        else if (!strcmp(v->key, "fceumm_sndrate_hint")) v->value = "32KHz";
        return v->value != NULL;
    }
    default: return false;
    }
}

int main(int argc, char **argv) {
    struct retro_game_info game = {0};
    struct retro_system_av_info av = {0};
    unsigned char header[12] = {'N','E','S','2'};
    uint64_t frame_ns, next, report_at, next_video = 0;
    unsigned emulated = 0, video_step = 4, video_phase = 0;
    const char *step = getenv("NES_LAN_VIDEO_STEP");
    const char *format = getenv("NES_LAN_FORMAT");
    const char *fast = getenv("NES_LAN_FAST_PRESENT");
    if (fast && !strcmp(fast, "0")) fast_present = false;
    if (format) {
        if (!strcmp(format, "indexed")) rgb565 = false;
        else if (!strcmp(format, "rgb565")) rgb565 = true;
        else {
            fputs("NES_LAN_FORMAT must be rgb565 or indexed\n", stderr);
            return 2;
        }
    }
    if (rgb565) header[3] = '1';
    if (step) {
        if (step[0] == '\0' || step[1] != '\0' ||
            (step[0] != '0' && (step[0] < '2' || step[0] > '4'))) {
            fputs("NES_LAN_VIDEO_STEP must be 2, 3, 4, or 0 (no video)\n", stderr);
            return 2;
        }
        video_step = (unsigned)(step[0] - '0');
    }
    if (argc != 2) { fprintf(stderr, "Usage: %s /tmp/game.nes\n", argv[0]); return 2; }
    if (access(argv[1], R_OK) != 0) { perror(argv[1]); return 2; }
    signal(SIGINT, stop); signal(SIGTERM, stop);
    if (retro_api_version() != RETRO_API_VERSION) { fputs("Unexpected libretro ABI\n", stderr); return 1; }
    retro_set_environment(environment);
    retro_set_video_refresh(video_unused);
    retro_set_audio_sample(audio_one);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(input_poll);
    retro_set_input_state(input_state);
    retro_init();
    game.path = argv[1];
    if (!retro_load_game(&game)) { fputs("FCEUmm could not load the ROM\n", stderr); retro_deinit(); return 1; }
    retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
    retro_get_system_av_info(&av);
    if (av.geometry.base_width != W || av.geometry.base_height != H ||
        !(av.timing.fps > 40 && av.timing.fps < 75) ||
        !(av.timing.sample_rate >= 8000 && av.timing.sample_rate <= 96000)) {
        fputs("Unsupported core video or audio timing\n", stderr);
        retro_unload_game(); retro_deinit(); return 1;
    }
    if (!connect_viewer()) { retro_unload_game(); retro_deinit(); return 1; }
    be32(header + 4, (unsigned)(av.timing.sample_rate + .5));
    be32(header + 8, (unsigned)(av.timing.fps * 1000 + .5));
    send_all(header, sizeof(header));
    printf("NES core target %.2f FPS, %s up to 30 FPS, video interval %u (0 = off), PCM %.0f Hz\n",
           av.timing.fps, rgb565 ? "RGB565" : "indexed", video_step, av.timing.sample_rate);
    fflush(stdout);
    frame_ns = (uint64_t)(1e9 / av.timing.fps + .5);
    next = report_at = mono_ns();
    while (!stopped) {
        uint64_t now;
        want_video = video_step && video_phase == 0;
        if (video_step && ++video_phase == video_step) video_phase = 0;
        have_video = false;
        input_poll();
        if (stopped) break;
        retro_run(); emulated++;
        audio_send();
        if (have_video && !stopped) {
            /* Pace transmission, not retro_run. At NTSC ~60.10 Hz, the
             * default every-other-frame interval is already almost 1/30 s. */
            sleep_until(next_video);
            next_video = mono_ns() + VIDEO_MIN_NS;
            send_all(video, video_size);
        }
        now = mono_ns();
        if (now - report_at >= 1000000000u) {
            unsigned char stats[5] = {'S'};
            be32(stats + 1, (uint32_t)((uint64_t)emulated * 1000000000000ULL / (now - report_at)));
            send_all(stats, sizeof(stats));
            report_at = now; emulated = 0;
        }
        next += frame_ns;
        if (now > next && now - next > frame_ns * 2) next = now;
        sleep_until(next);
    }
    close(fd);
    retro_unload_game(); retro_deinit();
    return 0;
}
