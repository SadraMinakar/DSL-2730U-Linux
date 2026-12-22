#include "Core.h"
#if CC_WIN_BACKEND == CC_WIN_BACKEND_TERMINAL
#include "_WindowBase.h"
#include "String_.h"
#include "Bitmap.h"
#include "Errors.h"
#include "ExtMath.h"
#include "Generator.h"
#include "World.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define PORT 9091
static int peer = -1;
static cc_bool pendingClose;
static int width = 320, height = 180;
static unsigned frame_interval_us = 40000;
static unsigned char* frame;
static unsigned char input[5];
static unsigned input_len;
static cc_uint64 last_frame;
static unsigned frame_credit;

static void Send(const void* data, size_t count) {
    const unsigned char* p = data;
    while (count) {
        ssize_t n = send(peer, p, count, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { perror("ClassiCube viewer send"); exit(1); }
        p += n; count -= n;
    }
}

static void ConnectViewer(void) {
    struct sockaddr_in addr = {0};
    struct timeval timeout = {3, 0};
    int one = 1;
    const char* host = getenv("CC_LAN_HOST");
    if (!host) host = "192.168.1.2";
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    peer = socket(AF_INET, SOCK_STREAM, 0);
    if (peer < 0 || inet_pton(AF_INET, host, &addr.sin_addr) != 1 ||
        connect(peer, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect to ClassiCube viewer (TCP 9091)"); exit(1);
    }
    setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(peer, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    unsigned char header[] = {'C', 'C', 'L', '2', width >> 8, width & 255, height >> 8, height & 255};
    Send(header, sizeof(header));
    printf("ClassiCube LAN: %dx%d RGB565, up to %u FPS\n", width, height, 1000000 / frame_interval_us);
    fflush(stdout);
}

static int MapKey(unsigned key) {
    switch (key) {
    case 1: return CCKEY_ESCAPE;
    case 2: return CCKEY_ENTER;
    case 3: return CCKEY_LSHIFT;
    case 4: return CCKEY_LCTRL;
    case 5: return CCKEY_BACKSPACE;
    case 6: return CCMOUSE_L;
    case 7: return CCMOUSE_R;
    case 8: return CCMOUSE_M;
    case 9: return CCKEY_TAB;
    case 32: return CCKEY_SPACE;
    default:
        return ((key >= 'A' && key <= 'Z') ||
                (key >= '0' && key <= '9')) ? (int)key : 0;
    }
}

static int Signed16(const unsigned char* p) {
    int n = (p[0] << 8) | p[1];
    return n >= 32768 ? n - 65536 : n;
}

static void GenerateWorld(unsigned w, unsigned h, unsigned l) {
    RNGState rng;
    int seed;
    /* Reject overlapping generation or replacement during loading/menus. */
    if (!Input.RawMode || !World.Loaded || !World.Blocks) return;
    if (w < 16 || w > 128 || l < 16 || l > 128 || h < 16 || h > 64 ||
        w * h * l > 262144) return;
    Input_Clear();
    Random_SeedFromCurrentTime(&rng);
    seed = Random_Next(&rng, 2147483647);
    printf("Generating flat world: %ux%ux%u\n", w, h, l);
    fflush(stdout);
    Gen_Start(&FlatgrassGen, seed, w, h, l);
}

static void ReadInput(void) {
    unsigned i;
    for (i = 0; i < 128; i++) {
        ssize_t n = recv(peer, input + input_len, sizeof(input) - input_len, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n <= 0) { pendingClose = true; Input_Clear(); return; }
        input_len += n;
        if (input_len != sizeof(input)) continue;
        input_len = 0;
        int a = Signed16(input + 1), b = Signed16(input + 3);
        if (input[0] == 'K' && (b == 0 || b == 1)) {
            int key = MapKey(a);
            if (key) Input_Set(key, b);
        } else if (input[0] == 'D' && Input.RawMode) {
            Event_RaiseRawMove(&PointerEvents.RawMoved, a, b);
        } else if (input[0] == 'A' && !Input.RawMode) {
            if (a >= 0 && b >= 0 && a < width && b < height) Pointer_SetPosition(0, a, b);
        } else if (input[0] == 'G' && input[4] == 0) {
            GenerateWorld(input[1], input[2], input[3]);
        } else if (input[0] == 'C') {
            Input_Clear();
        }
    }
}

static void SetDimensions(void) {
    const char* mode = getenv("CC_LAN_RES");
    if (mode && !strcmp(mode, "160x120")) { width = 160; height = 120; }
    else if (mode && !strcmp(mode, "426x240")) { width = 426; height = 240; }
    else if (mode && !strcmp(mode, "640x480")) { width = 640; height = 480; frame_interval_us = 83334; }
    else if (mode && strcmp(mode, "320x180")) {
        fprintf(stderr, "CC_LAN_RES must be 160x120, 320x180, 426x240, or 640x480\n");
        exit(2);
    }
    frame = Mem_Alloc((size_t)width * height * 2 + 1, 1, "LAN framebuffer");
    DisplayInfo.Width = Window_Main.Width = width;
    DisplayInfo.Height = Window_Main.Height = height;
    /* Widget offsets, button sizes and bitmap fonts use this display scale. */
    DisplayInfo.ScaleX = DisplayInfo.ScaleY = height <= 120 ? 0.30f :
        (height <= 180 ? 0.43f : (height <= 240 ? 0.57f : 0.90f));
}
