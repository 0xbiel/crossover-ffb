/* Virtual G923 HID interfaces for Logitech's TRUEFORCE SDK. Only the SDK module's own
 * imports reach this code (see trueforce.c), so other HID users in the game are untouched.
 * The includer provides: tf_event_new/set/reset/close, tf_lock/tf_unlock, tf_unix_ms,
 * tf_set_error, tf_tunnel (mapped hid-v1.bin or 0), tf_log. Win32 structure layouts are
 * public SetupAPI/HID interface facts; no implementation copied. */
#include "hid_tunnel.h"

typedef struct { UPTR internal, internalHigh; U32 offset, offsetHigh; PTR event; } Overlapped;
typedef struct { U32 size; GUID classGuid; U32 flags; UPTR reserved; } InterfaceData;
typedef struct { U32 size; GUID classGuid; U32 devInst; UPTR reserved; } DevInfoData;
typedef struct { GUID fmtid; U32 pid; } PropertyKey;
typedef struct { U32 size; U16 vendor, product, version; } HidAttributes;
typedef struct {
    U16 usage, usagePage, inputLength, outputLength, featureLength, reserved[17];
    U16 linkNodes, inButtons, inValues, inIndices, outButtons, outValues, outIndices, featButtons, featValues, featIndices;
} HidCaps;
_Static_assert(sizeof(HidCaps) == 64 && sizeof(HidAttributes) == 12, "HID ABI");
_Static_assert(sizeof(InterfaceData) == (sizeof(UPTR) == 8 ? 32 : 28) && sizeof(DevInfoData) == sizeof(InterfaceData) &&
                   sizeof(Overlapped) == (sizeof(UPTR) == 8 ? 32 : 20),
               "SetupAPI ABI");

#define TF_STATUS_SUCCESS 0u
#define TF_STATUS_PENDING 0x103u
#define TF_STATUS_CANCELLED 0xC0000120u
#define TF_STATUS_NOT_CONNECTED 0xC000009Du
#define TF_ERROR_INVALID_HANDLE 6u
#define TF_ERROR_INVALID_PARAMETER 87u
#define TF_ERROR_INSUFFICIENT_BUFFER 122u
#define TF_ERROR_NO_MORE_ITEMS 259u
#define TF_ERROR_IO_PENDING 997u
#define TF_ERROR_DEVICE_NOT_CONNECTED 1167u
#define TF_ERROR_NOT_FOUND 1168u
#define TF_ERROR_INVALID_USER_BUFFER 1784u
#define TF_ERROR_NO_SUCH_INTERFACE 0xE000020Bu
#define TF_HIDP_SUCCESS 0x00110000u
#define TF_HIDP_INVALID_PREPARSED 0xC0110001u

static const GUID tfHidGuid = {0x4d1e55b2, 0xf16f, 0x11cf, {0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};
static const GUID tfHidClass = {0x745a17a0, 0x74d3, 0x11d0, {0xb6, 0xfe, 0x00, 0xa0, 0xc9, 0x0f, 0x57, 0xda}};
/* One physical wheel: every interface shares this container. */
static const GUID tfContainer = {0x43464231, 0x0923, 0x4001, {0x80, 0x02, 0x43, 0x46, 0x42, 0, 0, 1}};
static const GUID tfDevPropertySet = {0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}};
static const GUID tfDevInstanceSet = {0x78c34fc8, 0x104a, 0x4aca, {0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57}};

/* Report lengths as Windows reports them: the report ID byte included, 0 when unused.
 * From the G923 PlayStation/PC descriptors (046d:c266, firmware 0x3800). */
static const struct {
    U16 page, usage, in, out;
    const char *path, *instance;
} tfCollections[HID_COLLECTIONS] = {
    {0x0001, 0x0004, 13, 17, "\\\\?\\hid#vid_046d&pid_c266&mi_00#7&cfb923&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}", "HID\\VID_046D&PID_C266&MI_00\\7&CFB923&0&0000"},
    {0xff00, 0x0001, 7, 7, "\\\\?\\hid#vid_046d&pid_c266&mi_01&col01#7&cfb923&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}", "HID\\VID_046D&PID_C266&MI_01&COL01\\7&CFB923&0&0000"},
    {0xff00, 0x0002, 20, 20, "\\\\?\\hid#vid_046d&pid_c266&mi_01&col02#7&cfb923&0&0001#{4d1e55b2-f16f-11cf-88cb-001111000030}", "HID\\VID_046D&PID_C266&MI_01&COL02\\7&CFB923&0&0001"},
    {0xfffd, 0xfd01, 64, 64, "\\\\?\\hid#vid_046d&pid_c266&mi_02#7&cfb923&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}", "HID\\VID_046D&PID_C266&MI_02\\7&CFB923&0&0000"},
};

static int tf_same(const GUID *a, const GUID *b) {
    const unsigned char *x = (const void *)a, *y = (const void *)b;
    for (int i = 0; i < 16; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}
static unsigned tf_lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Any path naming the G923 maps to a collection: our own enumeration, and the Wine HID
 * path the dinput8 bridge forwards for DIPROP_GUIDANDPATH. -1 for other devices. */
static int tf_collection_of(const void *path, int wide) {
    if (!path)
        return -1;
    char s[521];
    U32 n = 0;
    for (unsigned c; n < 520 && (c = wide ? ((const U16 *)path)[n] : ((const unsigned char *)path)[n]) != 0; n++)
        s[n] = c < 128 ? (char)tf_lower(c) : '?';
    s[n] = 0;
    int found = 0, mi = 0, col = 0;
    static const char key[] = "vid_046d&pid_c266";
    for (U32 i = 0; i < n; i++) {
        U32 k = 0;
        while (key[k] && s[i + k] == key[k])
            k++;
        found |= !key[k];
        if (i + 4 < n && s[i] == 'm' && s[i + 1] == 'i' && s[i + 2] == '_' && s[i + 3] == '0' && s[i + 4] >= '0' && s[i + 4] <= '9')
            mi = s[i + 4] - '0' + 1;
        if (i + 4 < n && s[i] == 'c' && s[i + 1] == 'o' && s[i + 2] == 'l' && s[i + 3] == '0' && s[i + 4] >= '1' && s[i + 4] <= '9')
            col = s[i + 4] - '0';
    }
    if (!found)
        return -1;
    if (mi == 3)
        return HID_TRUEFORCE;
    if (mi == 2)
        return col == 1 ? HID_HIDPP_SHORT : HID_HIDPP_LONG;
    return HID_JOYSTICK;
}

/* ---- tunnel ---- */
static U32 tf_ld(volatile unsigned char *p) { return __atomic_load_n((volatile U32 *)p, __ATOMIC_ACQUIRE); }
static void tf_st(volatile unsigned char *p, U32 v) { __atomic_store_n((volatile U32 *)p, v, __ATOMIC_RELEASE); }
static U64 tf_ld64(volatile unsigned char *p) { return __atomic_load_n((volatile U64 *)p, __ATOMIC_ACQUIRE); }

/* The wheel is offered only while the app is alive and has it. */
static volatile unsigned char *tf_live(void) {
    volatile unsigned char *t = tf_tunnel();
    if (!t || tf_ld(t) != HID_MAGIC || tf_ld(t + 4) != HID_VERSION)
        return 0;
    U64 now = tf_unix_ms(), beat = tf_ld64(t + HID_APP_HEARTBEAT);
    if (!(tf_ld(t + HID_APP_FLAGS) & HID_APP_PRESENT) || beat + HID_STALE_MS < now || beat > now + 2000)
        return 0;
    return t;
}
static int tf_send(int collection, const unsigned char *report, U32 length) {
    volatile unsigned char *t = tf_live();
    if (!t)
        return 0;
    volatile unsigned char *ring = t + HID_OUT_RING;
    U32 head = tf_ld(ring), tail = tf_ld(ring + 4);
    if (head - tail >= HID_OUT_SLOTS)
        return 0;
    volatile unsigned char *slot = ring + 8 + (head % HID_OUT_SLOTS) * HID_SLOT;
    tf_st(slot, length);
    tf_st(slot + 4, (U32)collection);
    for (U32 i = 0; i < HID_REPORT_MAX; i++)
        slot[8 + i] = i < length ? report[i] : 0;
    tf_st(ring, head + 1);
    return 1;
}
/* Pops one input report; returns its length or 0. */
static U32 tf_receive(int collection, unsigned char *out) {
    volatile unsigned char *t = tf_tunnel();
    if (!t || tf_ld(t) != HID_MAGIC)
        return 0;
    volatile unsigned char *ring = t + HID_IN_RING + (U32)collection * HID_IN_STRIDE;
    U32 head = tf_ld(ring), tail = tf_ld(ring + 4);
    if (head == tail)
        return 0;
    if (head - tail > HID_IN_SLOTS) { /* overrun: skip to the newest report */
        tail = head - 1;
    }
    volatile unsigned char *slot = ring + 8 + (tail % HID_IN_SLOTS) * HID_SLOT;
    U32 length = tf_ld(slot);
    if (length > HID_REPORT_MAX)
        length = HID_REPORT_MAX;
    for (U32 i = 0; i < length; i++)
        out[i] = slot[8 + i];
    tf_st(ring + 4, tail + 1);
    return length;
}

/* ---- SetupAPI device information sets ---- */
#define TF_SET_MAGIC 0x53424643u /* "CFBS" */
#define TF_SETS 32
typedef struct { U32 magic, used, count; unsigned char members[HID_COLLECTIONS]; } DevSet;
static DevSet tfSets[TF_SETS];

static DevSet *tf_set(PTR handle) {
    DevSet *s = handle;
    return s >= tfSets && s < tfSets + TF_SETS && s->magic == TF_SET_MAGIC && s->used ? s : 0;
}
static PTR tf_new_set(int present) {
    tf_lock();
    DevSet *s = 0;
    for (int i = 0; i < TF_SETS && !s; i++)
        if (!tfSets[i].used)
            s = &tfSets[i];
    if (s) {
        s->magic = TF_SET_MAGIC, s->used = 1, s->count = 0;
        for (int c = 0; present && c < HID_COLLECTIONS; c++)
            s->members[s->count++] = (unsigned char)c;
    }
    tf_unlock();
    if (!s)
        tf_set_error(8); /* ERROR_NOT_ENOUGH_MEMORY */
    return s ? (PTR)s : INVALID_HANDLE;
}
static void tf_fill_interface(InterfaceData *d, int collection) {
    d->classGuid = tfHidGuid, d->flags = 1 /* SPINT_ACTIVE */, d->reserved = (UPTR)collection + 1;
}
static void tf_fill_devinfo(DevInfoData *d, int collection) {
    d->classGuid = tfHidClass, d->devInst = (U32)collection + 1, d->reserved = (UPTR)collection + 1;
}

static PTR STDCALL tf_SetupDiGetClassDevsW(const GUID *guid, const U16 *enumerator, PTR window, U32 flags) {
    (void)enumerator, (void)window;
    int hid = guid && tf_same(guid, &tfHidGuid) && (flags & 0x10 /* DIGCF_DEVICEINTERFACE */);
    tf_log("SetupDiGetClassDevs", flags | (hid ? 0x80000000u : 0), guid);
    return tf_new_set(hid && tf_live());
}
static PTR STDCALL tf_SetupDiCreateDeviceInfoList(const GUID *classGuid, PTR window) {
    (void)classGuid, (void)window;
    return tf_new_set(0);
}
static int STDCALL tf_SetupDiDestroyDeviceInfoList(PTR handle) {
    DevSet *s = tf_set(handle);
    if (!s) {
        tf_set_error(TF_ERROR_INVALID_HANDLE);
        return 0;
    }
    tf_lock();
    s->used = 0, s->magic = 0;
    tf_unlock();
    return 1;
}
static int STDCALL tf_SetupDiOpenDeviceInterfaceW(PTR handle, const U16 *path, U32 flags, InterfaceData *out) {
    (void)flags;
    DevSet *s = tf_set(handle);
    int c = tf_collection_of(path, 1);
    tf_log("SetupDiOpenDeviceInterface", (U32)c, 0);
    if (!s || c < 0 || !tf_live()) {
        tf_set_error(s ? TF_ERROR_NO_SUCH_INTERFACE : TF_ERROR_INVALID_HANDLE);
        return 0;
    }
    tf_lock();
    U32 i = 0;
    while (i < s->count && s->members[i] != c)
        i++;
    if (i == s->count && s->count < HID_COLLECTIONS)
        s->members[s->count++] = (unsigned char)c;
    tf_unlock();
    if (out) {
        if (out->size != sizeof(InterfaceData)) {
            tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
            return 0;
        }
        tf_fill_interface(out, c);
    }
    return 1;
}
static int STDCALL tf_SetupDiEnumDeviceInterfaces(PTR handle, DevInfoData *device, const GUID *guid, U32 index, InterfaceData *out) {
    DevSet *s = tf_set(handle);
    if (!s || !out) {
        tf_set_error(s ? TF_ERROR_INVALID_PARAMETER : TF_ERROR_INVALID_HANDLE);
        return 0;
    }
    if (out->size != sizeof(InterfaceData)) {
        tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
        return 0;
    }
    /* With a device given, enumerate only that device's interface. */
    int only = device ? (int)device->devInst - 1 : -1;
    U32 seen = 0;
    for (U32 i = 0; i < s->count; i++) {
        if ((guid && !tf_same(guid, &tfHidGuid)) || (only >= 0 && s->members[i] != only))
            continue;
        if (seen++ == index) {
            tf_fill_interface(out, s->members[i]);
            return 1;
        }
    }
    tf_set_error(TF_ERROR_NO_MORE_ITEMS);
    return 0;
}
static int STDCALL tf_SetupDiEnumDeviceInfo(PTR handle, U32 index, DevInfoData *out) {
    DevSet *s = tf_set(handle);
    if (!s || !out) {
        tf_set_error(s ? TF_ERROR_INVALID_PARAMETER : TF_ERROR_INVALID_HANDLE);
        return 0;
    }
    if (out->size != sizeof(DevInfoData)) {
        tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
        return 0;
    }
    if (index >= s->count) {
        tf_set_error(TF_ERROR_NO_MORE_ITEMS);
        return 0;
    }
    tf_fill_devinfo(out, s->members[index]);
    return 1;
}
static int STDCALL tf_SetupDiGetDeviceInterfaceDetailW(PTR handle, InterfaceData *iface, void *detail, U32 size, U32 *required, DevInfoData *device) {
    DevSet *s = tf_set(handle);
    int c = iface ? (int)iface->reserved - 1 : -1;
    if (!s || c < 0 || c >= HID_COLLECTIONS) {
        tf_set_error(s ? TF_ERROR_INVALID_PARAMETER : TF_ERROR_INVALID_HANDLE);
        return 0;
    }
    const char *path = tfCollections[c].path;
    U32 n = 0;
    while (path[n])
        n++;
    /* DevicePath starts after the U32 cbSize; cbSize itself is the padded struct size. */
    U32 need = 4 + (n + 1) * 2, headerSize = sizeof(UPTR) == 8 ? 8 : 6;
    if (required)
        *required = need;
    if (!detail || size < need) {
        tf_set_error(detail ? TF_ERROR_INSUFFICIENT_BUFFER : TF_ERROR_INSUFFICIENT_BUFFER);
        if (device && device->size == sizeof(DevInfoData))
            tf_fill_devinfo(device, c);
        return 0;
    }
    if (*(U32 *)detail != headerSize) {
        tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
        return 0;
    }
    U16 *out = (U16 *)((unsigned char *)detail + 4);
    for (U32 i = 0; i <= n; i++)
        out[i] = (U16)(unsigned char)path[i];
    if (device) {
        if (device->size != sizeof(DevInfoData)) {
            tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
            return 0;
        }
        tf_fill_devinfo(device, c);
    }
    return 1;
}
/* DEVPKEY_Device_ContainerId groups the interfaces into one wheel; InstanceId names them. */
static int STDCALL tf_SetupDiGetDevicePropertyW(PTR handle, DevInfoData *device, const PropertyKey *key, U32 *type, void *buffer, U32 size, U32 *required, U32 flags) {
    (void)flags;
    DevSet *s = tf_set(handle);
    int c = device ? (int)device->devInst - 1 : -1;
    if (!s || !key || c < 0 || c >= HID_COLLECTIONS) {
        tf_set_error(s ? TF_ERROR_INVALID_PARAMETER : TF_ERROR_INVALID_HANDLE);
        return 0;
    }
    tf_log("SetupDiGetDeviceProperty", key->pid | ((U32)c << 24), &key->fmtid);
    if (tf_same(&key->fmtid, &tfDevPropertySet) && key->pid == 2) {
        if (type)
            *type = 0x0D; /* DEVPROP_TYPE_GUID */
        if (required)
            *required = 16;
        if (!buffer || size < 16) {
            tf_set_error(TF_ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        *(GUID *)buffer = tfContainer;
        return 1;
    }
    if (tf_same(&key->fmtid, &tfDevInstanceSet) && key->pid == 256) {
        const char *id = tfCollections[c].instance;
        U32 n = 0;
        while (id[n])
            n++;
        if (type)
            *type = 0x12; /* DEVPROP_TYPE_STRING */
        if (required)
            *required = (n + 1) * 2;
        if (!buffer || size < (n + 1) * 2) {
            tf_set_error(TF_ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        for (U32 i = 0; i <= n; i++)
            ((U16 *)buffer)[i] = (U16)(unsigned char)id[i];
        return 1;
    }
    tf_set_error(TF_ERROR_NOT_FOUND);
    return 0;
}

/* ---- virtual device handles and overlapped I/O ---- */
#define TF_HANDLES 16
#define TF_PENDING 4
typedef struct { Overlapped *ov; unsigned char *buffer; U32 length; } PendingRead;
typedef struct { PTR handle; int collection; PendingRead pending[TF_PENDING]; } VirtualHandle;
static VirtualHandle tfHandles[TF_HANDLES];
static U32 tfOpenHandles;

static VirtualHandle *tf_handle(PTR handle) {
    if (!handle || handle == INVALID_HANDLE)
        return 0;
    for (int i = 0; i < TF_HANDLES; i++)
        if (tfHandles[i].handle == handle)
            return &tfHandles[i];
    return 0;
}
/* The handle is a manual-reset event, so Wine's own waits and GetOverlappedResult work. */
static PTR tf_open(int collection) {
    if (!tf_live()) {
        tf_set_error(2); /* ERROR_FILE_NOT_FOUND, as for an absent device */
        return INVALID_HANDLE;
    }
    PTR event = tf_event_new();
    if (!event)
        return INVALID_HANDLE;
    tf_lock();
    VirtualHandle *v = 0;
    for (int i = 0; i < TF_HANDLES && !v; i++)
        if (!tfHandles[i].handle)
            v = &tfHandles[i];
    if (v) {
        v->handle = event, v->collection = collection;
        for (int k = 0; k < TF_PENDING; k++)
            v->pending[k].ov = 0;
        tfOpenHandles++;
    }
    tf_unlock();
    if (!v) {
        tf_event_close(event);
        tf_set_error(4); /* ERROR_TOO_MANY_OPEN_FILES */
        return INVALID_HANDLE;
    }
    tf_log("OpenVirtual", (U32)collection, 0);
    return event;
}
static void tf_complete(PTR handle, Overlapped *ov, U32 status, U32 bytes) {
    ov->internalHigh = bytes;
    __atomic_store_n(&ov->internal, (UPTR)status, __ATOMIC_RELEASE);
    tf_event_set(ov->event ? ov->event : handle);
}
static U32 tf_fill(int collection, const unsigned char *report, U32 length, unsigned char *buffer, U32 size) {
    U32 n = tfCollections[collection].in;
    if (n > size)
        n = size;
    for (U32 i = 0; i < n; i++)
        buffer[i] = i < length ? report[i] : 0;
    return n;
}
static int tf_read(VirtualHandle *v, unsigned char *buffer, U32 size, U32 *read, Overlapped *ov) {
    if (size < tfCollections[v->collection].in) {
        tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
        return 0;
    }
    if (!ov) { /* the SDK reads overlapped; a synchronous read just reports what is queued */
        unsigned char report[HID_REPORT_MAX];
        U32 length = tf_receive(v->collection, report);
        if (read)
            *read = length ? tf_fill(v->collection, report, length, buffer, size) : 0;
        return 1;
    }
    tf_event_reset(ov->event ? ov->event : v->handle);
    unsigned char report[HID_REPORT_MAX];
    tf_lock();
    U32 length = tf_receive(v->collection, report);
    if (length) {
        tf_unlock();
        U32 n = tf_fill(v->collection, report, length, buffer, size);
        if (read)
            *read = n;
        tf_complete(v->handle, ov, TF_STATUS_SUCCESS, n);
        return 1;
    }
    int k = 0;
    while (k < TF_PENDING && v->pending[k].ov)
        k++;
    if (k == TF_PENDING) {
        tf_unlock();
        tf_set_error(1450); /* ERROR_NO_SYSTEM_RESOURCES */
        return 0;
    }
    __atomic_store_n(&ov->internal, (UPTR)TF_STATUS_PENDING, __ATOMIC_RELEASE);
    ov->internalHigh = 0;
    v->pending[k] = (PendingRead){ov, buffer, size};
    tf_unlock();
    tf_set_error(TF_ERROR_IO_PENDING);
    return 0;
}
static int tf_write(VirtualHandle *v, const unsigned char *buffer, U32 size, U32 *written, Overlapped *ov) {
    if (!buffer || !size || size > HID_REPORT_MAX) {
        tf_set_error(TF_ERROR_INVALID_USER_BUFFER);
        return 0;
    }
    tf_lock();
    int sent = tf_send(v->collection, buffer, size);
    tf_unlock();
    if (!sent) {
        tf_set_error(TF_ERROR_DEVICE_NOT_CONNECTED);
        if (ov)
            tf_complete(v->handle, ov, TF_STATUS_NOT_CONNECTED, 0);
        return 0;
    }
    if (written)
        *written = size;
    if (ov)
        tf_complete(v->handle, ov, TF_STATUS_SUCCESS, size);
    return 1;
}
/* Completes queued reads; runs on the shim's pump thread about every millisecond. */
static void tf_pump(void) {
    int live = tf_live() != 0;
    unsigned char report[HID_REPORT_MAX];
    tf_lock();
    for (int i = 0; i < TF_HANDLES; i++) {
        VirtualHandle *v = &tfHandles[i];
        if (!v->handle)
            continue;
        for (int k = 0; k < TF_PENDING; k++) {
            PendingRead *p = &v->pending[k];
            if (!p->ov)
                continue;
            if (!live) {
                tf_complete(v->handle, p->ov, TF_STATUS_NOT_CONNECTED, 0);
                p->ov = 0;
                continue;
            }
            U32 length = tf_receive(v->collection, report);
            if (!length)
                break; /* reads complete in the order they were queued */
            tf_complete(v->handle, p->ov, TF_STATUS_SUCCESS, tf_fill(v->collection, report, length, p->buffer, p->length));
            p->ov = 0;
        }
        /* Keep queued reads in order after completions. */
        for (int k = 0, w = 0; k < TF_PENDING; k++)
            if (v->pending[k].ov) {
                PendingRead keep = v->pending[k];
                v->pending[k].ov = 0;
                v->pending[w++] = keep;
            }
    }
    tf_unlock();
}
static int tf_cancel(VirtualHandle *v, Overlapped *only) {
    int any = 0;
    tf_lock();
    for (int k = 0; k < TF_PENDING; k++) {
        Overlapped *ov = v->pending[k].ov;
        if (ov && (!only || ov == only)) {
            tf_complete(v->handle, ov, TF_STATUS_CANCELLED, 0);
            v->pending[k].ov = 0;
            any = 1;
        }
    }
    tf_unlock();
    if (!any && only)
        tf_set_error(TF_ERROR_NOT_FOUND);
    return any || !only;
}
static void tf_close(VirtualHandle *v) {
    tf_cancel(v, 0);
    tf_lock();
    PTR event = v->handle;
    v->handle = 0;
    tfOpenHandles--;
    tf_unlock();
    tf_log("CloseVirtual", (U32)v->collection, 0);
    tf_event_close(event);
}

/* ---- HID.DLL ---- */
static unsigned char tfPreparsed[HID_COLLECTIONS][16];
static void STDCALL tf_HidD_GetHidGuid(GUID *out) {
    if (out)
        *out = tfHidGuid;
}
static unsigned char STDCALL tf_HidD_GetAttributes(PTR handle, HidAttributes *out) {
    VirtualHandle *v = tf_handle(handle);
    if (!v || !out)
        return 0;
    out->size = sizeof(*out), out->vendor = 0x046d, out->product = 0xc266, out->version = 0x3800;
    return 1;
}
static unsigned char STDCALL tf_HidD_GetPreparsedData(PTR handle, PTR *out) {
    VirtualHandle *v = tf_handle(handle);
    if (!v || !out)
        return 0;
    *out = tfPreparsed[v->collection];
    return 1;
}
static unsigned char STDCALL tf_HidD_FreePreparsedData(PTR data) {
    unsigned char *p = data;
    return p >= &tfPreparsed[0][0] && p < (unsigned char *)tfPreparsed + sizeof(tfPreparsed);
}
static U32 STDCALL tf_HidP_GetCaps(PTR data, HidCaps *out) {
    unsigned char *p = data;
    if (!out || p < &tfPreparsed[0][0] || p >= (unsigned char *)tfPreparsed + sizeof(tfPreparsed) || (U32)(p - &tfPreparsed[0][0]) % 16)
        return TF_HIDP_INVALID_PREPARSED;
    int c = (int)((p - &tfPreparsed[0][0]) / 16);
    unsigned char *z = (void *)out;
    for (U32 i = 0; i < sizeof(*out); i++)
        z[i] = 0;
    out->usage = tfCollections[c].usage, out->usagePage = tfCollections[c].page;
    out->inputLength = tfCollections[c].in, out->outputLength = tfCollections[c].out;
    out->linkNodes = 1;
    if (c == HID_JOYSTICK) {
        out->inButtons = 2, out->inValues = 9, out->inIndices = 37, out->outValues = 1, out->outIndices = 1;
    } else {
        out->inValues = 1, out->inIndices = 1, out->outValues = 1, out->outIndices = 1;
    }
    return TF_HIDP_SUCCESS;
}
