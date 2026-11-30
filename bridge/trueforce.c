/* Original MIT-licensed TRUEFORCE shim. When a game loads Logitech's signed TRUEFORCE SDK,
 * the dinput8 bridge loads this DLL from the same folder and calls cfb_attach_sdk. Only the
 * SDK module's HID, SetupAPI and file imports are redirected, to virtual G923 interfaces
 * whose reports the native app carries to the wheel over /tmp/crossover-ffb-<uid>/hid-v1.bin.
 * No Wine module is modified. */
typedef unsigned int U32;
typedef unsigned short U16;
typedef unsigned long long U64;
typedef __UINTPTR_TYPE__ UPTR;
typedef void *PTR;
#ifdef __i386__
#define STDCALL __attribute__((stdcall))
#else
#define STDCALL
#endif
#define INVALID_HANDLE ((PTR)(~(UPTR)0))
typedef struct {
    U32 a;
    U16 b, c;
    unsigned char d[8];
} GUID;
_Static_assert(sizeof(GUID) == 16 && sizeof(PTR) == sizeof(UPTR), "Win32/Win64 ABI");
#include "hid_tunnel.h"

#ifdef CFB_TEST
PTR test_event_new(void);
void test_event_set(PTR);
void test_event_reset(PTR);
void test_event_close(PTR);
U64 test_unix_ms(void);
void test_set_error(U32);
volatile unsigned char *test_tunnel(void);
void test_log(const char *, U32, const GUID *);
static void tf_lock(void) {}
static void tf_unlock(void) {}
#define tf_event_new test_event_new
#define tf_event_set test_event_set
#define tf_event_reset test_event_reset
#define tf_event_close test_event_close
#define tf_unix_ms test_unix_ms
#define tf_set_error test_set_error
#define tf_tunnel test_tunnel
#define tf_log test_log
#include "trueforce_core.h"
#else

#define IMPORT __declspec(dllimport)
IMPORT U32 STDCALL GetModuleFileNameW(PTR, U16 *, U32);
IMPORT PTR STDCALL GetProcAddress(PTR, const char *);
IMPORT int STDCALL VirtualProtect(PTR, UPTR, U32, U32 *);
IMPORT PTR STDCALL CreateEventW(PTR, int, int, const U16 *);
IMPORT int STDCALL SetEvent(PTR);
IMPORT int STDCALL ResetEvent(PTR);
IMPORT int STDCALL CloseHandle(PTR);
IMPORT PTR STDCALL CreateFileW(const U16 *, U32, U32, PTR, U32, U32, PTR);
IMPORT int STDCALL WriteFile(PTR, const void *, U32, U32 *, PTR);
IMPORT int STDCALL GetFileSizeEx(PTR, long long *);
IMPORT void STDCALL SetLastError(U32);
IMPORT void STDCALL AcquireSRWLockExclusive(UPTR *);
IMPORT void STDCALL ReleaseSRWLockExclusive(UPTR *);
IMPORT PTR STDCALL CreateThread(PTR, UPTR, U32(STDCALL *)(PTR), PTR, U32, U32 *);
IMPORT void STDCALL Sleep(U32);
IMPORT void STDCALL GetSystemTimeAsFileTime(U64 *);
IMPORT U64 STDCALL GetTickCount64(void);
IMPORT PTR STDCALL CreateFileMappingW(PTR, PTR, U32, U32, U32, const U16 *);
IMPORT PTR STDCALL MapViewOfFile(PTR, U32, U32, U32, UPTR);
IMPORT U32 STDCALL GetCurrentProcessId(void);
IMPORT int STDCALL DisableThreadLibraryCalls(PTR);

static UPTR lockWord;
static void tf_lock(void) { AcquireSRWLockExclusive(&lockWord); }
static void tf_unlock(void) { ReleaseSRWLockExclusive(&lockWord); }
static PTR tf_event_new(void) { return CreateEventW(0, 1, 0, 0); }
static void tf_event_set(PTR e) { SetEvent(e); }
static void tf_event_reset(PTR e) { ResetEvent(e); }
static void tf_event_close(PTR e) { CloseHandle(e); }
static void tf_set_error(U32 e) { SetLastError(e); }
static U64 tf_unix_ms(void) {
    U64 clock = 0;
    GetSystemTimeAsFileTime(&clock);
    return clock >= 116444736000000000ull ? (clock - 116444736000000000ull) / 10000 : 0;
}

/* ---- observe log next to the game's .exe ---- */
static U32 text(char *b, U32 n, const char *s) {
    while (*s && n < 500)
        b[n++] = *s++;
    return n;
}
static U32 hex(char *b, U32 n, U64 v, int digits) {
    for (int i = digits - 1; i >= 0; i--)
        b[n++] = "0123456789abcdef"[(v >> (i * 4)) & 15];
    return n;
}
static void tf_log(const char *method, U32 value, const GUID *guid) {
    U16 path[768];
    U32 length = GetModuleFileNameW(0, path, 700);
    if (!length || length >= 700)
        return;
    while (length && path[length - 1] != '\\' && path[length - 1] != '/')
        length--;
    const char *leaf = "crossover-ffb-observe.log";
    for (U32 i = 0;; i++) {
        path[length + i] = (U16)leaf[i];
        if (!leaf[i])
            break;
    }
    PTR file = CreateFileW(path, 4 | 0x80, 3, 0, 4, 0x80, 0); /* append, open always */
    if (file == INVALID_HANDLE)
        return;
    long long size = 0;
    if (!GetFileSizeEx(file, &size) || size > 4 * 1024 * 1024) {
        CloseHandle(file);
        return;
    }
    char b[512];
    U32 n = text(b, 0, "cfb-trueforce-v1 pid=");
    n = hex(b, n, GetCurrentProcessId(), 8);
    n = text(b, n, " ms=");
    n = hex(b, n, GetTickCount64(), 16);
    n = text(b, n, " method=");
    n = text(b, n, method);
    n = text(b, n, " value=0x");
    n = hex(b, n, value, 8);
    if (guid) {
        n = text(b, n, " guid=");
        n = hex(b, n, guid->a, 8);
        b[n++] = '-';
        n = hex(b, n, guid->b, 4);
        b[n++] = '-';
        n = hex(b, n, guid->c, 4);
        b[n++] = '-';
        for (int i = 0; i < 8; i++)
            n = hex(b, n, guid->d[i], 2);
    }
    n = text(b, n, "\r\n");
    U32 written = 0;
    WriteFile(file, b, n, &written, 0);
    CloseHandle(file);
}

/* ---- tunnel mapping, retried at most every 500 ms until the app creates it ---- */
/* The app's installer rewrites the digits after "CFBUID=" with the Mac user's uid. */
static volatile char uidSlot[24] = "CFBUID=0";
static volatile unsigned char *tunnelView;
static U64 tunnelRetryAt;
static volatile unsigned char *tf_tunnel(void) {
    volatile unsigned char *view = __atomic_load_n(&tunnelView, __ATOMIC_ACQUIRE);
    if (view)
        return view;
    U64 now = GetTickCount64();
    if (now < __atomic_load_n(&tunnelRetryAt, __ATOMIC_RELAXED))
        return 0;
    __atomic_store_n(&tunnelRetryAt, now + 500, __ATOMIC_RELAXED);
    static const char head[] = "Z:\\tmp\\crossover-ffb-", tail[] = "\\hid-v1.bin";
    U16 path[128];
    U32 n = 0;
    for (U32 i = 0; head[i]; i++)
        path[n++] = (U16)head[i];
    for (U32 i = 7; i < 17 && uidSlot[i] >= '0' && uidSlot[i] <= '9'; i++)
        path[n++] = (U16)uidSlot[i];
    for (U32 i = 0; i < sizeof(tail); i++)
        path[n++] = (U16)tail[i];
    PTR f = CreateFileW(path, 0xC0000000u, 7, 0, 3, 0x80, 0);
    if (f == INVALID_HANDLE)
        return 0;
    long long size = 0;
    PTR mapping = GetFileSizeEx(f, &size) && size == HID_SIZE ? CreateFileMappingW(f, 0, 4, 0, HID_SIZE, 0) : 0;
    CloseHandle(f);
    if (!mapping)
        return 0;
    view = MapViewOfFile(mapping, 6, 0, 0, HID_SIZE);
    CloseHandle(mapping); /* the view keeps the section alive */
    if (view) {
        volatile unsigned char *expected = 0;
        if (!__atomic_compare_exchange_n(&tunnelView, &expected, view, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            view = expected;
        else
            tf_log("Tunnel_MAPPED", HID_SIZE, 0);
    }
    return view;
}

#include "trueforce_core.h"

/* ---- redirected KERNEL32 imports: virtual handles here, everything else passes through ---- */
typedef PTR(STDCALL *CreateFileWFn)(const U16 *, U32, U32, PTR, U32, U32, PTR);
typedef PTR(STDCALL *CreateFileAFn)(const char *, U32, U32, PTR, U32, U32, PTR);
typedef int(STDCALL *ReadWriteFn)(PTR, void *, U32, U32 *, Overlapped *);
typedef int(STDCALL *CancelIoFn)(PTR);
typedef int(STDCALL *CancelIoExFn)(PTR, Overlapped *);
typedef int(STDCALL *CloseHandleFn)(PTR);
typedef PTR(STDCALL *GetProcAddressFn)(PTR, const char *);
static CreateFileWFn realCreateFileW;
static CreateFileAFn realCreateFileA;
static ReadWriteFn realReadFile, realWriteFile;
static CancelIoFn realCancelIo;
static CancelIoExFn realCancelIoEx;
static CloseHandleFn realCloseHandle;
static GetProcAddressFn realGetProcAddress;

static U32 STDCALL pump_thread(PTR unused) {
    (void)unused;
    U32 pid = GetCurrentProcessId();
    for (;;) {
        tf_pump();
        volatile unsigned char *t = tf_tunnel();
        if (t && tf_ld(t) == HID_MAGIC) {
            tf_st(t + HID_DLL_PID, pid);
            tf_st(t + HID_DLL_FLAGS, tfOpenHandles ? HID_DLL_OPEN : 0);
            __atomic_store_n((volatile U64 *)(t + HID_DLL_HEARTBEAT), tf_unix_ms(), __ATOMIC_RELEASE);
        }
        Sleep(1);
    }
}
static void start_pump(void) {
    static int started;
    if (!__atomic_exchange_n(&started, 1, __ATOMIC_ACQ_REL)) {
        PTR thread = CreateThread(0, 0, pump_thread, 0, 0, 0);
        if (thread)
            CloseHandle(thread);
    }
}
static PTR open_virtual(int collection) {
    PTR h = tf_open(collection);
    if (h != INVALID_HANDLE)
        start_pump();
    return h;
}
static PTR STDCALL hook_CreateFileW(const U16 *path, U32 access, U32 share, PTR security, U32 disposition, U32 flags, PTR templ) {
    int c = tf_collection_of(path, 1);
    return c >= 0 ? open_virtual(c) : realCreateFileW(path, access, share, security, disposition, flags, templ);
}
static PTR STDCALL hook_CreateFileA(const char *path, U32 access, U32 share, PTR security, U32 disposition, U32 flags, PTR templ) {
    int c = tf_collection_of(path, 0);
    return c >= 0 ? open_virtual(c) : realCreateFileA(path, access, share, security, disposition, flags, templ);
}
static int STDCALL hook_ReadFile(PTR h, void *buffer, U32 size, U32 *read, Overlapped *ov) {
    VirtualHandle *v = tf_handle(h);
    return v ? tf_read(v, buffer, size, read, ov) : realReadFile(h, buffer, size, read, ov);
}
static int STDCALL hook_WriteFile(PTR h, void *buffer, U32 size, U32 *written, Overlapped *ov) {
    VirtualHandle *v = tf_handle(h);
    return v ? tf_write(v, buffer, size, written, ov) : realWriteFile(h, buffer, size, written, ov);
}
static int STDCALL hook_CancelIo(PTR h) {
    VirtualHandle *v = tf_handle(h);
    return v ? tf_cancel(v, 0) : realCancelIo(h);
}
static int STDCALL hook_CancelIoEx(PTR h, Overlapped *ov) {
    VirtualHandle *v = tf_handle(h);
    return v ? tf_cancel(v, ov) : realCancelIoEx(h, ov);
}
static int STDCALL hook_CloseHandle(PTR h) {
    VirtualHandle *v = tf_handle(h);
    if (!v)
        return realCloseHandle(h);
    tf_close(v);
    return 1;
}

/* ---- import redirection ---- */
static PTR STDCALL hook_GetProcAddress(PTR module, const char *name);
static const struct {
    const char *module, *name;
    PTR hook;
    PTR *original;
} hooks[] = {
    {"hid.dll", "HidD_GetHidGuid", (PTR)tf_HidD_GetHidGuid, 0},
    {"hid.dll", "HidD_GetAttributes", (PTR)tf_HidD_GetAttributes, 0},
    {"hid.dll", "HidD_GetPreparsedData", (PTR)tf_HidD_GetPreparsedData, 0},
    {"hid.dll", "HidD_FreePreparsedData", (PTR)tf_HidD_FreePreparsedData, 0},
    {"hid.dll", "HidP_GetCaps", (PTR)tf_HidP_GetCaps, 0},
    {"setupapi.dll", "SetupDiGetClassDevsW", (PTR)tf_SetupDiGetClassDevsW, 0},
    {"setupapi.dll", "SetupDiCreateDeviceInfoList", (PTR)tf_SetupDiCreateDeviceInfoList, 0},
    {"setupapi.dll", "SetupDiDestroyDeviceInfoList", (PTR)tf_SetupDiDestroyDeviceInfoList, 0},
    {"setupapi.dll", "SetupDiOpenDeviceInterfaceW", (PTR)tf_SetupDiOpenDeviceInterfaceW, 0},
    {"setupapi.dll", "SetupDiEnumDeviceInterfaces", (PTR)tf_SetupDiEnumDeviceInterfaces, 0},
    {"setupapi.dll", "SetupDiEnumDeviceInfo", (PTR)tf_SetupDiEnumDeviceInfo, 0},
    {"setupapi.dll", "SetupDiGetDeviceInterfaceDetailW", (PTR)tf_SetupDiGetDeviceInterfaceDetailW, 0},
    {"setupapi.dll", "SetupDiGetDevicePropertyW", (PTR)tf_SetupDiGetDevicePropertyW, 0},
    {"kernel32.dll", "CreateFileW", (PTR)hook_CreateFileW, (PTR *)&realCreateFileW},
    {"kernel32.dll", "CreateFileA", (PTR)hook_CreateFileA, (PTR *)&realCreateFileA},
    {"kernel32.dll", "ReadFile", (PTR)hook_ReadFile, (PTR *)&realReadFile},
    {"kernel32.dll", "WriteFile", (PTR)hook_WriteFile, (PTR *)&realWriteFile},
    {"kernel32.dll", "CancelIo", (PTR)hook_CancelIo, (PTR *)&realCancelIo},
    {"kernel32.dll", "CancelIoEx", (PTR)hook_CancelIoEx, (PTR *)&realCancelIoEx},
    {"kernel32.dll", "CloseHandle", (PTR)hook_CloseHandle, (PTR *)&realCloseHandle},
    {"kernel32.dll", "GetProcAddress", (PTR)hook_GetProcAddress, (PTR *)&realGetProcAddress},
};
#define HOOKS (sizeof(hooks) / sizeof(*hooks))

static int same_name(const char *a, const char *b) {
    while (*a && tf_lower((unsigned char)*a) == tf_lower((unsigned char)*b))
        a++, b++;
    return tf_lower((unsigned char)*a) == tf_lower((unsigned char)*b);
}
/* Functions the SDK looks up at run time get the same redirection. */
static PTR STDCALL hook_GetProcAddress(PTR module, const char *name) {
    if ((UPTR)name > 0xffff) {
        for (U32 i = 0; i < HOOKS; i++)
            if (hooks[i].hook != (PTR)hook_GetProcAddress && same_name(hooks[i].name, name))
                return hooks[i].hook;
        if ((name[0] == 'H' && name[1] == 'i' && name[2] == 'd') || (name[0] == 'S' && name[1] == 'e' && name[2] == 't') ||
            (name[0] == 'C' && name[1] == 'M' && name[2] == '_'))
            tf_log("GetProcAddress_UNHANDLED", (U32)(unsigned char)name[3] << 24 | (U32)(unsigned char)name[4] << 16, 0);
    }
    return realGetProcAddress(module, name);
}

/* Rewrites the SDK module's import address table for the functions above. */
static U32 redirect_imports(unsigned char *base) {
    U32 patched = 0;
    U32 nt = *(U32 *)(base + 0x3c);
    if (*(U32 *)(base + nt) != 0x4550) /* "PE\0\0" */
        return 0;
    unsigned char *optional = base + nt + 24;
    U32 directories = sizeof(PTR) == 8 ? 112 : 96;
    U32 rva = *(U32 *)(optional + directories + 8), size = *(U32 *)(optional + directories + 12);
    if (!rva || !size)
        return 0;
    for (U32 *d = (U32 *)(base + rva); d[3]; d += 5) {
        const char *module = (const char *)(base + d[3]);
        UPTR *names = (UPTR *)(base + (d[0] ? d[0] : d[4]));
        PTR *slots = (PTR *)(base + d[4]);
        for (U32 i = 0; names[i]; i++) {
            if (names[i] >> (sizeof(UPTR) * 8 - 1))
                continue; /* by ordinal */
            const char *name = (const char *)(base + (U32)names[i] + 2);
            for (U32 h = 0; h < HOOKS; h++) {
                if (!same_name(hooks[h].module, module) || !same_name(hooks[h].name, name))
                    continue;
                if (hooks[h].original)
                    *hooks[h].original = slots[i];
                U32 old = 0;
                if (VirtualProtect(&slots[i], sizeof(PTR), 0x04 /* PAGE_READWRITE */, &old)) {
                    slots[i] = hooks[h].hook;
                    VirtualProtect(&slots[i], sizeof(PTR), old, &old);
                    patched++;
                }
            }
        }
    }
    return patched;
}

/* Called by the dinput8 bridge right after the game loads Logitech's signed SDK (games check
 * its signature, so the SDK itself stays registered). Redirects that module's imports once. */
__declspec(dllexport) U32 cfb_attach_sdk(PTR sdk) {
    static PTR attached;
    if (!sdk || __atomic_exchange_n(&attached, sdk, __ATOMIC_ACQ_REL) == sdk)
        return 0;
    U32 patched = redirect_imports(sdk);
    tf_log("SDK_IMPORTS_REDIRECTED", patched, 0);
    return patched;
}

int STDCALL DllMain(PTR h, U32 reason, PTR reserved) {
    (void)reserved;
    if (reason == 1) {
        DisableThreadLibraryCalls(h);
    }
    return 1;
}

/* Freestanding aggregate initialization support, no CRT. */
void *memset(void *p, int value, unsigned long long n) {
    volatile unsigned char *q = p;
    while (n--)
        *q++ = (unsigned char)value;
    return p;
}
#endif
