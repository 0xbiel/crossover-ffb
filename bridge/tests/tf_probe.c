/* Windows probe that drives Logitech's TRUEFORCE SDK the way a game does, through the
 * dinput8 bridge and the TRUEFORCE shim. Run under Wine with `crossover-ffb tunnel-capture`
 * standing in for the app; nothing reaches a physical wheel.
    tf_probe.exe <folder with trueforce_sdk_x64.dll and cfb_trueforce_x64.dll>
 * It loads the SDK, attaches the shim as the dinput8 bridge does, then calls the SDK. */
typedef unsigned int U32;
typedef unsigned short U16;
typedef unsigned long long U64;
typedef void *PTR;
typedef int HR;
typedef struct { U32 a; U16 b, c; unsigned char d[8]; } GUID;
#define IMPORT __declspec(dllimport)
IMPORT PTR LoadLibraryW(const U16 *);
IMPORT PTR GetProcAddress(PTR, const char *);
IMPORT PTR GetModuleHandleW(const U16 *);
IMPORT PTR GetStdHandle(U32);
IMPORT int WriteFile(PTR, const void *, U32, U32 *, PTR);
IMPORT void Sleep(U32);
IMPORT void ExitProcess(U32);
IMPORT U16 *GetCommandLineW(void);

static void say(const char *s) {
    U32 n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle((U32)-11), s, n, &w, 0);
}
static void sayhex(const char *label, U64 v) {
    char b[80];
    U32 n = 0;
    while (label[n] && n < 50) { b[n] = label[n]; n++; }
    b[n++] = '0', b[n++] = 'x';
    for (int i = 15; i >= 0; i--) b[n++] = "0123456789abcdef"[(v >> (i * 4)) & 15];
    b[n++] = '\n', b[n] = 0;
    say(b);
}
static U16 *argument(void) { /* first argument after the program name */
    U16 *s = GetCommandLineW();
    int quoted = *s == '"';
    s += quoted;
    while (*s && (quoted ? *s != '"' : *s != ' ')) s++;
    if (*s == '"') s++;
    while (*s == ' ') s++;
    return *s ? s : 0;
}

static const GUID iidDirectInput8A = {0xbf798030, 0x483a, 0x4da2, {0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0}};
static const GUID virtualWheel = {0x43464231, 0x0923, 0x4001, {0x80, 0x01, 0x43, 0x46, 0x42, 0, 0, 1}};
typedef struct { PTR *v; } COM;

void probe_main(void) {
    U16 *folder = argument();
    if (!folder) { say("usage: tf_probe.exe <folder with trueforce_sdk_x64.dll and cfb_trueforce_x64.dll>\n"); ExitProcess(2); }
    U16 dinputName[] = {'d', 'i', 'n', 'p', 'u', 't', '8', '.', 'd', 'l', 'l', 0};
    PTR dinput = LoadLibraryW(dinputName);
    HR (*create)(PTR, U32, const GUID *, void **, PTR) = dinput ? GetProcAddress(dinput, "DirectInput8Create") : 0;
    COM *di = 0, *device = 0;
    HR hr = create ? create(GetModuleHandleW(0), 0x800, &iidDirectInput8A, (void **)&di, 0) : -1;
    sayhex("DirectInput8Create       ", (U32)hr);
    if (hr || !di) ExitProcess(1);
    hr = ((HR(*)(COM *, const GUID *, COM **, PTR))di->v[3])(di, &virtualWheel, &device, 0);
    sayhex("CreateDevice(virtual)    ", (U32)hr);
    if (hr || !device) ExitProcess(1);

    U16 sdkPath[600], shimPath[600];
    U32 n = 0;
    while (folder[n] && n < 500) { sdkPath[n] = shimPath[n] = folder[n]; n++; }
    if (n && folder[n - 1] != '\\') sdkPath[n] = shimPath[n] = '\\', n++;
    static const char sdkLeaf[] = "trueforce_sdk_x64.dll", shimLeaf[] = "cfb_trueforce_x64.dll";
    for (U32 i = 0; i < sizeof(sdkLeaf); i++) sdkPath[n + i] = (U16)sdkLeaf[i];
    for (U32 i = 0; i < sizeof(shimLeaf); i++) shimPath[n + i] = (U16)shimLeaf[i];
    PTR sdk = LoadLibraryW(sdkPath), shim = LoadLibraryW(shimPath);
    sayhex("LoadLibrary(SDK)         ", (U64)sdk);
    U32 (*attach)(PTR) = shim ? GetProcAddress(shim, "cfb_attach_sdk") : 0;
    if (!sdk || !attach) ExitProcess(1);
    sayhex("cfb_attach_sdk           ", attach(sdk));
    void (*open)(void) = GetProcAddress(sdk, "dllOpen");
    void (*close)(void) = GetProcAddress(sdk, "dllClose");
    int (*wheelOpen)(COM *, U64 *) = GetProcAddress(sdk, "logiWheelOpenByDirectInputA");
    int (*wheelClose)(U64) = GetProcAddress(sdk, "logiWheelClose");
    int (*hasControl)(U64, U32 *) = GetProcAddress(sdk, "logiWheelSdkHasControl");
    int (*peak)(U64, double *) = GetProcAddress(sdk, "logiTrueForceGetMaxPeakTorqueKF");
    int (*rate)(U64, double *) = GetProcAddress(sdk, "logiTrueForceGetHapticRate");
    sayhex("exports resolved         ", (U64)(!!open + !!close + !!wheelOpen + !!wheelClose + !!hasControl + !!peak + !!rate));
    if (!open || !wheelOpen) ExitProcess(1);

    open();
    say("dllOpen                  done\n");
    U64 handle = 0;
    int rc = wheelOpen(device, &handle);
    sayhex("logiWheelOpenByDirectInput", (U32)rc);
    sayhex("  wheel handle           ", handle);
    Sleep(1500); /* let the SDK's haptic thread run its start-up traffic */
    U32 control = 0;
    double value = 0;
    if (hasControl) { rc = hasControl(handle, &control); sayhex("logiWheelSdkHasControl   ", (U64)(U32)rc << 32 | control); }
    if (peak) { rc = peak(handle, &value); sayhex("MaxPeakTorqueKF x1000    ", (U64)(U32)rc << 32 | (U32)(value * 1000)); }
    if (rate) { rc = rate(handle, &value); sayhex("HapticRate               ", (U64)(U32)rc << 32 | (U32)value); }
    Sleep(1500);
    if (wheelClose) { rc = wheelClose(handle); sayhex("logiWheelClose           ", (U32)rc); }
    if (close) close();
    say("dllClose                 done\n");
    ExitProcess(0);
}
int _fltused = 1; /* MSVC ABI marker for floating point without a CRT */
