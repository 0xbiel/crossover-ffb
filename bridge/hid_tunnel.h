#ifndef CFB_HID_TUNNEL_H
#define CFB_HID_TUNNEL_H
/* HID tunnel between the TRUEFORCE shim (cfb_trueforce_x64.dll, inside Wine) and the
 * native app, in /tmp/crossover-ffb-<uid>/hid-v1.bin. The Logitech SDK's HID reports
 * travel here instead of through Wine's HID stack; the app alone writes the wheel.
 * Layout documented in SHARED-MEMORY.md. Little-endian, fixed size. */
#define HID_SIZE 65536u
#define HID_MAGIC 0x48424643u /* "CFBH" */
#define HID_VERSION 1u

#define HID_APP_HEARTBEAT 16u /* u64 Unix ms, app */
#define HID_APP_FLAGS 24u     /* u32, app: bit 0 wheel present */
#define HID_APP_VIDPID 28u    /* u32, app: 0xc266046d */
#define HID_DLL_HEARTBEAT 32u /* u64 Unix ms, shim */
#define HID_DLL_PID 40u       /* u32, shim */
#define HID_DLL_FLAGS 44u     /* u32, shim: bit 0 a virtual device is open */

#define HID_APP_PRESENT 1u
#define HID_DLL_OPEN 1u
#define HID_STALE_MS 1000u

/* Rings: u32 head (producer), u32 tail (consumer), then slots of
 * u32 length, u32 collection, u8 report[64] (report ID first, as on Windows). */
#define HID_SLOT 72u
#define HID_REPORT_MAX 64u
#define HID_OUT_RING 256u   /* shim -> app, every collection */
#define HID_OUT_SLOTS 256u
#define HID_IN_RING 20480u  /* app -> shim, one ring per collection */
#define HID_IN_SLOTS 128u
#define HID_IN_STRIDE (8u + HID_IN_SLOTS * HID_SLOT)

/* Virtual collections, in the order Windows enumerates the G923's interfaces. */
enum { HID_JOYSTICK, HID_HIDPP_SHORT, HID_HIDPP_LONG, HID_TRUEFORCE, HID_COLLECTIONS };

_Static_assert(HID_OUT_RING + 8u + HID_OUT_SLOTS * HID_SLOT <= HID_IN_RING, "tunnel out ring");
_Static_assert(HID_IN_RING + HID_COLLECTIONS * HID_IN_STRIDE <= HID_SIZE, "tunnel in rings");
#endif
