/* Native TRUEFORCE: games find Logitech's SDK through HKLM\Software\Classes\CLSID\
 * {e8dfb59f-...}, check that it is signed by Logitech, then LoadLibrary it. So the real SDK
 * stays registered, and when the game loads it this bridge loads cfb_trueforce_x64.dll from
 * the same folder and calls cfb_attach_sdk, which points the SDK's HID traffic at the app.
 * The game executable's LoadLibrary imports are wrapped for that (the game links dinput8
 * directly, so this runs in DllMain before its start-up checks); the registry lookup is only
 * logged. Results and behaviour of every wrapped call are otherwise unchanged. */
IMPORT PTR STDCALL GetModuleHandleW(const U16 *);
IMPORT int STDCALL VirtualProtect(PTR, UPTR, U32, U32 *);
IMPORT PTR STDCALL LoadLibraryW(const U16 *);
IMPORT PTR STDCALL GetProcAddress(PTR, const char *);

static int attach_contains(const void *s, int wide, const char *needle) {
    if (!s)
        return 0;
    for (U32 i = 0; i < 520; i++) {
        unsigned c = wide ? ((const U16 *)s)[i] : ((const unsigned char *)s)[i];
        if (!c)
            return 0;
        U32 k = 0;
        for (;; k++) {
            unsigned d = wide ? ((const U16 *)s)[i + k] : ((const unsigned char *)s)[i + k];
            if (d >= 'A' && d <= 'Z')
                d += 32;
            if (!needle[k] || d != (unsigned char)needle[k])
                break;
        }
        if (!needle[k])
            return 1;
    }
    return 0;
}
/* Logs "<label>:<name>" with the name reduced to printable ASCII. */
static void attach_note(const char *label, const void *s, int wide, U32 value) {
    char b[200];
    U32 n = 0;
    while (label[n] && n < 40) {
        b[n] = label[n];
        n++;
    }
    b[n++] = ':';
    for (U32 i = 0; n < 190 && s; i++) {
        unsigned c = wide ? ((const U16 *)s)[i] : ((const unsigned char *)s)[i];
        if (!c)
            break;
        b[n++] = c > 0x20 && c < 0x7f ? (char)c : '_';
    }
    b[n] = 0;
    event(b, value, 0);
}

/* Loads the shim next to the SDK the game just loaded and hands it the module. */
static void attach_shim(const void *sdkPath, int wide, PTR sdk) {
    U16 path[600];
    U32 n = 0, slash = 0;
    for (unsigned c; n < 520 && (c = wide ? ((const U16 *)sdkPath)[n] : ((const unsigned char *)sdkPath)[n]) != 0; n++) {
        path[n] = (U16)c;
        if (c == '\\' || c == '/')
            slash = n + 1;
    }
    static const char leaf[] = "cfb_trueforce_x64.dll";
    for (U32 i = 0; i < sizeof(leaf); i++)
        path[slash + i] = (U16)leaf[i];
    PTR shim = LoadLibraryW(path);
    U32 (*attach)(PTR) = shim ? (U32(*)(PTR))GetProcAddress(shim, "cfb_attach_sdk") : 0;
    event("TRUEFORCE_ATTACH", attach ? attach(sdk) : 0xffffffffu, 0);
}

typedef long(STDCALL *RegOpenKeyExWFn)(PTR, const U16 *, U32, U32, PTR *);
typedef PTR(STDCALL *LoadLibraryWFn)(const U16 *);
typedef PTR(STDCALL *LoadLibraryExWFn)(const U16 *, PTR, U32);
typedef PTR(STDCALL *LoadLibraryAFn)(const char *);
typedef PTR(STDCALL *LoadLibraryExAFn)(const char *, PTR, U32);
static RegOpenKeyExWFn realRegOpenKeyExW;
static LoadLibraryWFn realLoadLibraryW;
static LoadLibraryExWFn realLoadLibraryExW;
static LoadLibraryAFn realLoadLibraryA;
static LoadLibraryExAFn realLoadLibraryExA;

static long STDCALL attach_RegOpenKeyExW(PTR root, const U16 *path, U32 options, U32 access, PTR *out) {
    long r = realRegOpenKeyExW(root, path, options, access, out);
    if (attach_contains(path, 1, "e8dfb59f"))
        attach_note("TRUEFORCE_SDK_LOOKUP", path, 1, (U32)r);
    return r;
}
static PTR attach_loaded(const void *name, int wide, PTR module) {
    if (attach_contains(name, wide, "trueforce_sdk")) {
        attach_note("TRUEFORCE_SDK_LOADED", name, wide, module ? 1 : 0);
        if (module)
            attach_shim(name, wide, module);
    }
    return module;
}
static PTR STDCALL attach_LoadLibraryW(const U16 *name) { return attach_loaded(name, 1, realLoadLibraryW(name)); }
static PTR STDCALL attach_LoadLibraryExW(const U16 *name, PTR file, U32 flags) { return attach_loaded(name, 1, realLoadLibraryExW(name, file, flags)); }
static PTR STDCALL attach_LoadLibraryA(const char *name) { return attach_loaded(name, 0, realLoadLibraryA(name)); }
static PTR STDCALL attach_LoadLibraryExA(const char *name, PTR file, U32 flags) { return attach_loaded(name, 0, realLoadLibraryExA(name, file, flags)); }

static int attach_same(const char *a, const char *b) {
    for (;; a++, b++) {
        unsigned x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z')
            x += 32;
        if (y >= 'A' && y <= 'Z')
            y += 32;
        if (x != y)
            return 0;
        if (!x)
            return 1;
    }
}
static void watch_trueforce_sdk(void) {
    static int done;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL))
        return;
    static const struct { const char *module, *name; PTR hook; PTR *original; } hooks[] = {
        {"advapi32.dll", "RegOpenKeyExW", (PTR)attach_RegOpenKeyExW, (PTR *)&realRegOpenKeyExW},
        {"kernel32.dll", "LoadLibraryW", (PTR)attach_LoadLibraryW, (PTR *)&realLoadLibraryW},
        {"kernel32.dll", "LoadLibraryExW", (PTR)attach_LoadLibraryExW, (PTR *)&realLoadLibraryExW},
        {"kernel32.dll", "LoadLibraryA", (PTR)attach_LoadLibraryA, (PTR *)&realLoadLibraryA},
        {"kernel32.dll", "LoadLibraryExA", (PTR)attach_LoadLibraryExA, (PTR *)&realLoadLibraryExA},
    };
    unsigned char *base = GetModuleHandleW(0);
    if (!base)
        return;
    U32 nt = *(U32 *)(base + 0x3c), patched = 0;
    if (*(U32 *)(base + nt) != 0x4550)
        return;
    unsigned char *optional = base + nt + 24;
    U32 rva = *(U32 *)(optional + (sizeof(PTR) == 8 ? 112 : 96) + 8);
    if (!rva)
        return;
    for (U32 *d = (U32 *)(base + rva); d[3]; d += 5) {
        const char *module = (const char *)(base + d[3]);
        UPTR *names = (UPTR *)(base + (d[0] ? d[0] : d[4]));
        PTR *slots = (PTR *)(base + d[4]);
        for (U32 i = 0; names[i]; i++) {
            if (names[i] >> (sizeof(UPTR) * 8 - 1))
                continue; /* by ordinal */
            const char *name = (const char *)(base + (U32)names[i] + 2);
            for (U32 h = 0; h < sizeof(hooks) / sizeof(*hooks); h++) {
                if (!attach_same(hooks[h].module, module) || !attach_same(hooks[h].name, name) || *hooks[h].original)
                    continue;
                *hooks[h].original = slots[i];
                U32 old = 0;
                if (VirtualProtect(&slots[i], sizeof(PTR), 0x04 /* PAGE_READWRITE */, &old)) {
                    slots[i] = hooks[h].hook;
                    VirtualProtect(&slots[i], sizeof(PTR), old, &old);
                    patched |= 1u << h;
                }
            }
        }
    }
    event("TRUEFORCE_WATCH", patched, 0); /* bit per wrapped import found in the game */
}
