"""Install the LAN window backend into the pinned ClassiCube source tree."""
import sys
from pathlib import Path

root = Path(sys.argv[1])
base = (Path(__file__).resolve().parent / 'classicube-lan-window.inc').read_text()
source = root / 'src/Window_Terminal.c'
old = source.read_text()
common = old[old.index('void Window_PreInit(void)'):old.index('static void AppendByteFast(')]
common = common[:common.rfind('/*####')]
common = common.replace('DisplayInfo.ScaleX = 0.5f;', '/* SetDimensions selects a compact UI scale. */').replace('DisplayInfo.ScaleY = 0.5f;', '')
a = common.index('\t//ioctl(')
b = common.index('\tPlatform_Flags', a)
common = common[:a] + '\tSetDimensions();\n\tConnectViewer();\n' + common[b:]
common = common.replace('UnhookTerminal();', 'if (peer >= 0) { close(peer); peer = -1; } Mem_Free(frame); frame = NULL;')
a = common.index('\tif (pendingResize)')
b = common.index('\tif (pendingClose)', a)
common = common[:a] + '\t(void)delta;\n\tif (!pendingClose) ReadInput();\n' + common[b:]
common = common.replace('\n\tProcessConsoleEvents(delta);', '')
common = common.replace('static void SetMousePosition(int x, int y) {\n\tmouseX = x;\n\tmouseY = y;\n\tPointer_SetPosition(0, x, y);\n}\n', '')
common = common.replace("DefaultUpdateRawMouse();", "/* Mouse deltas arrive from the LAN peer. */")
common += '''
void Window_DrawFramebuffer(Rect2D r, struct Bitmap* bmp) {
    cc_uint64 now = Stopwatch_Measure();
    unsigned i;
    (void)r;
    if (bmp->width != width || bmp->height != height) return;
    if (last_frame) {
        cc_uint64 elapsed = Stopwatch_ElapsedMicroseconds(last_frame, now);
        if (elapsed + frame_credit < frame_interval_us) return;
        /* Keep fractional phase without bursting after a slow frame. */
        frame_credit = (unsigned)((elapsed + frame_credit) % frame_interval_us);
    }
    last_frame = now;
    frame[0] = Input.RawMode ? 1 : 0;
    for (i = 0; i < (unsigned)(width * height); i++) {
        BitmapCol c = bmp->scan0[i];
        unsigned rgb = ((BitmapCol_R(c) & 0xf8u) << 8) |
                       ((BitmapCol_G(c) & 0xfcu) << 3) | (BitmapCol_B(c) >> 3);
        frame[1 + i * 2] = (unsigned char)rgb;
        frame[2 + i * 2] = (unsigned char)(rgb >> 8);
    }
    Send(frame, 1 + (size_t)width * height * 2);
}
#endif
'''
(source.parent / 'Window_Terminal_LAN.inc').write_text(base + '\n' + common)
if '#include "Window_Terminal_LAN.inc"' not in old:
    source.write_text('#ifdef CC_LAN_PORT\n#include "Window_Terminal_LAN.inc"\n#else\n' + old + '\n#endif\n')
# Use a small deterministic flat map without relying on external game assets or a map download.
server = root / 'src/Server.c'
s = server.read_text()
needle = '\tRandom_SeedFromCurrentTime(&rnd);'
assert s.count(needle) == 1
if 'gen = &FlatgrassGen; /* LAN prototype */' not in s:
    s = s.replace(needle, '#ifdef CC_LAN_PORT\n\thorSize = 32; verSize = 24;\n\tgen = &FlatgrassGen; /* LAN prototype */\n#endif\n' + needle)
    server.write_text(s)


# Keep this build in single-player and use the existing HTTP stubs.
http = root / 'src/Http_Worker.c'
s = http.read_text()
s = s.replace('#elif !defined CC_BUILD_NETWORKING\n', '#elif !defined CC_BUILD_NETWORKING || defined CC_LAN_PORT\n', 1)
http.write_text(s)
main = root / 'src/main_impl.h'
s = main.read_text()
needle = 'static int ProcessProgramArgs(int argc, char** argv) {\n'
if '/* LAN prototype: single-player only. */' not in s:
    assert s.count(needle) == 1
    s = s.replace(needle, needle + '''#ifdef CC_LAN_PORT
    /* LAN prototype: single-player only. */
    Options_Get(LOPT_USERNAME, &Game_Username, DEFAULT_USERNAME);
    return ARG_RESULT_RUN_GAME;
#endif
''')
    main.write_text(s)

core = root / 'src/Core.h'
s = core.read_text()
updated = s.replace('#ifdef __BIG_ENDIAN__\n\t#define CC_BIG_ENDIAN', '#if defined(__BIG_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)\n\t#define CC_BIG_ENDIAN', 1)
if updated != s:
    core.write_text(updated)

# musl MIPS O32 stores these fields in 64-bit slots. Read and cast them
# before formatting, rather than taking a pointer to the big-endian high word.
plat = root / 'src/posix/Plat_Linux.inc'
s = plat.read_text()
skip = '#elif defined __mips__ && defined CC_LAN_PORT\n\t(void)str; (void)ctx;\n'
needle = '#elif defined __mips__\n\tmcontext_t* r = &((ucontext_t*)ctx)->uc_mcontext;'
marker = """#elif defined __mips__ && defined CC_LAN_PORT
    mcontext_t* r = &((ucontext_t*)ctx)->uc_mcontext;
    cc_uint32 pc = (cc_uint32)r->pc;
    cc_uint32 ra = (cc_uint32)r->gregs[31];
    cc_uint32 sp = (cc_uint32)r->gregs[29];
    String_Format3(str, "MIPS crash pc=%x ra=%x sp=%x" _NL, &pc, &ra, &sp);
"""
if marker not in s:
    s = s.replace(skip, '', 1)
    assert s.count(needle) == 1, 'Unexpected upstream MIPS crash formatter'
    plat.write_text(s.replace(needle, marker + needle, 1))

# This OpenWrt static MIPS toolchain does not resolve GCC's optional unwinder.
logger = root / 'src/Logger.c'
s = logger.read_text()
needle = '#elif defined CC_BUILD_POSIX\n/* musl etc - rely on unwind from GCC instead */'
marker = '''#elif defined CC_LAN_PORT && defined __mips__
void Logger_Backtrace(cc_string* trace, void* ctx) {
    (void)ctx;
    String_AppendConst(trace, "-- stack trace unavailable on OpenWrt MIPS --");
}
'''
if marker not in s:
    assert s.count(needle) == 1, 'Unexpected upstream GCC backtrace fallback'
    logger.write_text(s.replace(needle, marker + needle, 1))

# Static musl MIPS's dlsym trampoline can jump to a missing __dlsym.
# Thread labels are optional; creating the thread itself still uses pthread_create.
posix = root / 'src/Platform_Posix.c'
s = posix.read_text()
needle = '#if defined CC_BUILD_LINUX\n\tstatic int (*FP_pthread_setname_np)'
marker = '''#if defined CC_BUILD_LINUX && defined CC_LAN_PORT && defined __mips__
    (void)name; /* No dlsym(RTLD_NEXT) in this static MIPS build. */
#elif defined CC_BUILD_LINUX
\tstatic int (*FP_pthread_setname_np)'''
if marker not in s:
    assert s.count(needle) == 1, 'Unexpected upstream pthread name lookup'
    posix.write_text(s.replace(needle, marker, 1))
