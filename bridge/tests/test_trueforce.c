/* Offline tests for the TRUEFORCE shim's virtual G923 (trueforce_core.h). Fake events,
 * clock and an in-memory tunnel stand in for Wine and the app. */
#define CFB_TEST 1
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../trueforce.c"

typedef struct { int set, closed; } FakeEvent;
static unsigned char tunnel[HID_SIZE] __attribute__((aligned(8)));
static int tunnelMapped;
static U64 nowMs = 1700000000000ull;
static U32 lastError;
static int events;

PTR test_event_new(void) { events++; return calloc(1, sizeof(FakeEvent)); }
void test_event_set(PTR e) { ((FakeEvent *)e)->set = 1; }
void test_event_reset(PTR e) { ((FakeEvent *)e)->set = 0; }
void test_event_close(PTR e) { ((FakeEvent *)e)->closed = 1; events--; }
U64 test_unix_ms(void) { return nowMs; }
void test_set_error(U32 e) { lastError = e; }
volatile unsigned char *test_tunnel(void) { return tunnelMapped ? tunnel : 0; }
void test_log(const char *m, U32 v, const GUID *g) { (void)m, (void)v, (void)g; }

static void put32(U32 off, U32 v) { memcpy(tunnel + off, &v, 4); }
static void put64(U32 off, U64 v) { memcpy(tunnel + off, &v, 8); }
static U32 get32(U32 off) { U32 v; memcpy(&v, tunnel + off, 4); return v; }
static void app_up(void) {
    tunnelMapped = 1;
    put32(0, HID_MAGIC), put32(4, HID_VERSION), put32(8, HID_SIZE);
    put64(HID_APP_HEARTBEAT, nowMs), put32(HID_APP_FLAGS, HID_APP_PRESENT), put32(HID_APP_VIDPID, 0xc266046d);
}
/* The app side of the tunnel: queue an input report for one collection. */
static void app_input(int collection, const unsigned char *report, U32 length) {
    U32 ring = HID_IN_RING + (U32)collection * HID_IN_STRIDE, head = get32(ring);
    U32 slot = ring + 8 + (head % HID_IN_SLOTS) * HID_SLOT;
    put32(slot, length), put32(slot + 4, (U32)collection);
    memcpy(tunnel + slot + 8, report, length);
    put32(ring, head + 1);
}
static U16 *wide(const char *s) {
    static U16 w[600];
    U32 i = 0;
    for (; s[i]; i++)
        w[i] = (U16)(unsigned char)s[i];
    w[i] = 0;
    return w;
}

static void test_paths(void) {
    for (int c = 0; c < HID_COLLECTIONS; c++) {
        assert(tf_collection_of(wide(tfCollections[c].path), 1) == c);
        assert(tf_collection_of(tfCollections[c].path, 0) == c);
    }
    /* Wine's own path for the joystick, as the dinput8 bridge forwards it. */
    assert(tf_collection_of(wide("\\\\?\\HID#VID_046D&PID_C266&MI_00#8&2b0d0a2b&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}"), 1) == HID_JOYSTICK);
    assert(tf_collection_of(wide("\\\\?\\hid#vid_046d&pid_c266#whatever"), 1) == HID_JOYSTICK);
    assert(tf_collection_of(wide("\\\\?\\hid#vid_046d&pid_c24f&mi_02#x"), 1) == -1); /* G29 has no TRUEFORCE */
    assert(tf_collection_of(wide("C:\\Program Files\\Logi\\log.txt"), 1) == -1);
    assert(tf_collection_of(0, 1) == -1);
    puts("PASS paths: own enumeration, Wine paths, other devices and files");
}

static void test_absent_app(void) {
    memset(tunnel, 0, sizeof(tunnel));
    tunnelMapped = 0;
    PTR set = tf_SetupDiGetClassDevsW(&tfHidGuid, 0, 0, 0x12);
    InterfaceData iface = {sizeof(iface)};
    assert(set != INVALID_HANDLE && !tf_SetupDiEnumDeviceInterfaces(set, 0, &tfHidGuid, 0, &iface) && lastError == TF_ERROR_NO_MORE_ITEMS);
    assert(tf_SetupDiDestroyDeviceInfoList(set));
    assert(tf_open(HID_TRUEFORCE) == INVALID_HANDLE);
    app_up();
    nowMs += HID_STALE_MS + 1; /* a stale heartbeat counts as absent */
    set = tf_SetupDiGetClassDevsW(&tfHidGuid, 0, 0, 0x12);
    assert(!tf_SetupDiEnumDeviceInterfaces(set, 0, &tfHidGuid, 0, &iface));
    tf_SetupDiDestroyDeviceInfoList(set);
    put32(HID_APP_FLAGS, 0), put64(HID_APP_HEARTBEAT, nowMs); /* alive but no wheel */
    assert(tf_open(HID_JOYSTICK) == INVALID_HANDLE);
    puts("PASS absent app: no interfaces or handles while the app is down, stale or without a wheel");
}

static void test_enumeration(void) {
    app_up();
    PTR set = tf_SetupDiGetClassDevsW(&tfHidGuid, 0, 0, 0x12);
    InterfaceData iface = {sizeof(iface)};
    DevInfoData device = {sizeof(device)};
    GUID containers[HID_COLLECTIONS];
    for (U32 i = 0; i < HID_COLLECTIONS; i++) {
        assert(tf_SetupDiEnumDeviceInterfaces(set, 0, &tfHidGuid, i, &iface) && tf_same(&iface.classGuid, &tfHidGuid));
        U32 required = 0;
        assert(!tf_SetupDiGetDeviceInterfaceDetailW(set, &iface, 0, 0, &required, 0) && lastError == TF_ERROR_INSUFFICIENT_BUFFER);
        unsigned char *detail = calloc(1, required);
        *(U32 *)detail = 6; /* wrong cbSize for Win64 */
        assert(!tf_SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, required, 0, 0) && lastError == TF_ERROR_INVALID_USER_BUFFER);
        *(U32 *)detail = 8;
        assert(tf_SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, required, &required, &device));
        assert(tf_collection_of(detail + 4, 1) == (int)i);
        U32 type = 0, need = 0;
        assert(tf_SetupDiGetDevicePropertyW(set, &device, &(PropertyKey){tfDevPropertySet, 2}, &type, &containers[i], 16, &need, 0));
        assert(type == 0x0D && need == 16 && tf_same(&containers[i], &tfContainer));
        U16 instance[80];
        assert(tf_SetupDiGetDevicePropertyW(set, &device, &(PropertyKey){tfDevInstanceSet, 256}, &type, instance, sizeof(instance), &need, 0) && type == 0x12);
        assert(!tf_SetupDiGetDevicePropertyW(set, &device, &(PropertyKey){tfDevPropertySet, 99}, &type, instance, sizeof(instance), &need, 0) && lastError == TF_ERROR_NOT_FOUND);
        free(detail);
    }
    assert(!tf_SetupDiEnumDeviceInterfaces(set, 0, &tfHidGuid, HID_COLLECTIONS, &iface) && lastError == TF_ERROR_NO_MORE_ITEMS);
    assert(tf_SetupDiEnumDeviceInfo(set, 3, &device) && device.devInst == 4);
    assert(!tf_SetupDiEnumDeviceInfo(set, 4, &device));
    /* With a device given, only its own interface is listed. */
    assert(tf_SetupDiEnumDeviceInterfaces(set, &device, &tfHidGuid, 0, &iface) && iface.reserved == 4);
    assert(!tf_SetupDiEnumDeviceInterfaces(set, &device, &tfHidGuid, 1, &iface));
    assert(tf_SetupDiDestroyDeviceInfoList(set) && !tf_SetupDiDestroyDeviceInfoList(set) && lastError == TF_ERROR_INVALID_HANDLE);
    /* Opening by path, as after DIPROP_GUIDANDPATH. */
    set = tf_SetupDiCreateDeviceInfoList(0, 0);
    assert(tf_SetupDiOpenDeviceInterfaceW(set, wide(tfCollections[HID_TRUEFORCE].path), 0, &iface) && iface.reserved == HID_TRUEFORCE + 1);
    assert(tf_SetupDiOpenDeviceInterfaceW(set, wide(tfCollections[HID_TRUEFORCE].path), 0, &iface)); /* no duplicate member */
    assert(tf_SetupDiEnumDeviceInfo(set, 0, &device) && !tf_SetupDiEnumDeviceInfo(set, 1, &device));
    assert(!tf_SetupDiOpenDeviceInterfaceW(set, wide("\\\\?\\hid#vid_1234&pid_5678#x"), 0, &iface) && lastError == TF_ERROR_NO_SUCH_INTERFACE);
    tf_SetupDiDestroyDeviceInfoList(set);
    for (int i = 0; i < TF_SETS; i++)
        assert(!tfSets[i].used);
    puts("PASS enumeration: four interfaces, detail sizing, container and instance IDs, open by path, set lifetime");
}

static void test_hid_caps(void) {
    app_up();
    GUID guid;
    tf_HidD_GetHidGuid(&guid);
    assert(tf_same(&guid, &tfHidGuid));
    const U16 lengths[HID_COLLECTIONS][2] = {{13, 17}, {7, 7}, {20, 20}, {64, 64}};
    for (int c = 0; c < HID_COLLECTIONS; c++) {
        PTR h = tf_open(c);
        HidAttributes attributes = {sizeof(attributes)};
        assert(tf_HidD_GetAttributes(h, &attributes) && attributes.vendor == 0x046d && attributes.product == 0xc266);
        PTR preparsed = 0;
        HidCaps caps;
        assert(tf_HidD_GetPreparsedData(h, &preparsed) && tf_HidP_GetCaps(preparsed, &caps) == TF_HIDP_SUCCESS);
        assert(caps.usagePage == tfCollections[c].page && caps.usage == tfCollections[c].usage);
        assert(caps.inputLength == lengths[c][0] && caps.outputLength == lengths[c][1] && caps.featureLength == 0);
        assert(tf_HidD_FreePreparsedData(preparsed));
        tf_close(tf_handle(h));
    }
    assert(tf_HidP_GetCaps(&guid, &(HidCaps){0}) == TF_HIDP_INVALID_PREPARSED);
    assert(!tf_HidD_GetAttributes((PTR)0x1234, &(HidAttributes){12}));
    puts("PASS HID: attributes and capabilities match the G923's Windows report lengths");
}

static void test_io(void) {
    app_up();
    PTR h = tf_open(HID_TRUEFORCE);
    VirtualHandle *v = tf_handle(h);
    assert(v && tfOpenHandles == 1);
    /* Writes land in the out ring with their collection, report ID first. */
    unsigned char report[64] = {0x01, 0x00, 0x7e, 0x01};
    Overlapped ov = {0};
    ov.event = test_event_new();
    U32 written = 0;
    assert(tf_write(v, report, 64, &written, &ov) && written == 64 && ov.internal == TF_STATUS_SUCCESS && ov.internalHigh == 64);
    assert(((FakeEvent *)ov.event)->set);
    assert(get32(HID_OUT_RING) == 1 && get32(HID_OUT_RING + 8) == 64 && get32(HID_OUT_RING + 12) == HID_TRUEFORCE);
    assert(tunnel[HID_OUT_RING + 16] == 0x01 && tunnel[HID_OUT_RING + 18] == 0x7e);
    /* A read with nothing queued stays pending until the app delivers. */
    unsigned char buffers[2][64];
    Overlapped first = {0}, second = {0};
    first.event = test_event_new(), second.event = test_event_new();
    assert(!tf_read(v, buffers[0], 64, 0, &first) && lastError == TF_ERROR_IO_PENDING && first.internal == TF_STATUS_PENDING);
    assert(!tf_read(v, buffers[1], 64, 0, &second) && second.internal == TF_STATUS_PENDING);
    tf_pump();
    assert(first.internal == TF_STATUS_PENDING && !((FakeEvent *)first.event)->set);
    unsigned char in1[64] = {0x01, 0xaa}, in2[64] = {0x01, 0xbb};
    app_input(HID_TRUEFORCE, in1, 64);
    app_input(HID_TRUEFORCE, in2, 64);
    tf_pump();
    assert(first.internal == TF_STATUS_SUCCESS && first.internalHigh == 64 && buffers[0][1] == 0xaa && ((FakeEvent *)first.event)->set);
    assert(second.internal == TF_STATUS_SUCCESS && buffers[1][1] == 0xbb);
    /* Queued input completes immediately. */
    app_input(HID_TRUEFORCE, in1, 64);
    U32 read = 0;
    assert(tf_read(v, buffers[0], 64, &read, &first) && read == 64 && first.internal == TF_STATUS_SUCCESS);
    /* A short report from the app is padded to the collection's input length. */
    app_input(HID_TRUEFORCE, (unsigned char[]){0x01, 0xcc}, 2);
    memset(buffers[0], 0xff, 64);
    assert(tf_read(v, buffers[0], 64, &read, &first) && read == 64 && buffers[0][1] == 0xcc && buffers[0][63] == 0);
    assert(!tf_read(v, buffers[0], 10, &read, &first) && lastError == TF_ERROR_INVALID_USER_BUFFER);
    /* Cancel completes pending reads as cancelled. */
    assert(!tf_read(v, buffers[0], 64, 0, &first));
    assert(tf_cancel(v, &first) && first.internal == TF_STATUS_CANCELLED);
    assert(!tf_cancel(v, &first) && lastError == TF_ERROR_NOT_FOUND);
    /* The app going away fails pending reads and writes like an unplugged wheel. */
    assert(!tf_read(v, buffers[0], 64, 0, &second));
    nowMs += HID_STALE_MS + 1;
    tf_pump();
    assert(second.internal == TF_STATUS_NOT_CONNECTED && ((FakeEvent *)second.event)->set);
    assert(!tf_write(v, report, 64, &written, &ov) && lastError == TF_ERROR_DEVICE_NOT_CONNECTED && ov.internal == TF_STATUS_NOT_CONNECTED);
    put64(HID_APP_HEARTBEAT, nowMs);
    /* A full out ring refuses writes instead of overwriting unsent reports. */
    put32(HID_OUT_RING, get32(HID_OUT_RING + 4) + HID_OUT_SLOTS);
    assert(!tf_write(v, report, 64, &written, 0) && lastError == TF_ERROR_DEVICE_NOT_CONNECTED);
    put32(HID_OUT_RING + 4, get32(HID_OUT_RING));
    /* Closing cancels and releases the handle. */
    assert(!tf_read(v, buffers[0], 64, 0, &first));
    tf_close(v);
    assert(first.internal == TF_STATUS_CANCELLED && !tf_handle(h) && tfOpenHandles == 0);
    test_event_close(ov.event), test_event_close(first.event), test_event_close(second.event);
    assert(events == 0);
    puts("PASS I/O: writes reach the app, overlapped reads complete in order, cancel, disconnect, full ring, close");
}

int main(void) {
    test_paths();
    test_absent_app();
    test_enumeration();
    test_hid_caps();
    test_io();
    return 0;
}
