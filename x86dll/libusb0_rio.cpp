// Copyright (c) 2026 Skitzelles - part of Game Vault's arcade loader, GPL-3.0.
// libusb0.dll for Raw Thrills / Specular "Zeus" games (Batman, sdaemon.exe): a stand-in for libusb-win32 0.1 that
// shows one USB device, the cabinet's RIO I/O board (vendor 0x0C70, product 0x0780, bulk in 0x81 / out 0x02,
// 64-byte packets), and plays the board from the Xbox pad (gvio.dll's GvPadRead, the loader's).
// Board packets (both ways): byte 0 the type, bytes 1-2 zero, the data from byte 3. From the board:
//   type 1, status: data[1..2] a word, data[3], data[4] flag bits, data[5..6], data[8..19] counters, data[20] bits
//   type 2, inputs: data[0..3] and data[5..7] two 4-bit input groups each (16 groups), data[11..16] four 12-bit
//           analog channels (high nibbles in data[11] / data[12], low bytes in data[13..16]), data[17] two nibbles
// Learned from the program itself (its packet handlers); the loader logs what the game sends ("program says").
#include <windows.h>
#include <stdio.h>
#include <string.h>

extern "C" {
struct usb_endpoint_descriptor {
    unsigned char bLength, bDescriptorType, bEndpointAddress, bmAttributes;
    unsigned short wMaxPacketSize;
    unsigned char bInterval, bRefresh, bSynchAddress;
    unsigned char* extra;
    int extralen;
};
struct usb_interface_descriptor {
    unsigned char bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints, bInterfaceClass,
        bInterfaceSubClass, bInterfaceProtocol, iInterface;
    usb_endpoint_descriptor* endpoint;
    unsigned char* extra;
    int extralen;
};
struct usb_interface {
    usb_interface_descriptor* altsetting;
    int num_altsetting;
};
struct usb_config_descriptor {
    unsigned char bLength, bDescriptorType;
    unsigned short wTotalLength;
    unsigned char bNumInterfaces, bConfigurationValue, iConfiguration, bmAttributes, MaxPower;
    usb_interface* interface_;
    unsigned char* extra;
    int extralen;
};
#pragma pack(push, 1)
struct usb_device_descriptor {
    unsigned char bLength, bDescriptorType;
    unsigned short bcdUSB;
    unsigned char bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    unsigned short idVendor, idProduct, bcdDevice;
    unsigned char iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
#pragma pack(pop)
struct usb_bus;
struct usb_device {
    usb_device *next, *prev;
    char filename[512];
    usb_bus* bus;
    usb_device_descriptor descriptor;
    usb_config_descriptor* config;
    void* dev;
    unsigned char devnum, num_children;
    usb_device** children;
};
struct usb_bus {
    usb_bus *next, *prev;
    char dirname[512];
    usb_device* devices;
    unsigned long location;
    usb_device* root_dev;
};
struct usb_dev_handle {
    usb_device* d;
    int open;
};
}
static_assert(offsetof(usb_bus, devices) == 0x208, "usb_bus layout");
static_assert(offsetof(usb_device, descriptor) + 8 == 0x214, "usb_device layout");

static usb_endpoint_descriptor g_ep[2];
static usb_interface_descriptor g_alt;
static usb_interface g_if;
static usb_config_descriptor g_cfg;
static usb_device g_dev;
static usb_bus g_bus;
static usb_dev_handle g_handle;

struct GvPad {
    unsigned short buttons;
    unsigned char lt, rt;
    short lx, ly, rx, ry;
};
typedef DWORD(WINAPI* PadRead)(GvPad*);
static PadRead g_pad;
typedef DWORD(WINAPI* KeypadRead)(DWORD);   // gvio.dll GvKeypad(1): the loader's keypad (keypad.cpp)
static KeypadRead g_keypadRead;

static void Say(const char* fmt, ...) {
    char b[512];
    va_list a;
    va_start(a, fmt);
    _vsnprintf(b, sizeof b - 1, fmt, a);
    va_end(a);
    b[sizeof b - 1] = 0;
    OutputDebugStringA(b);
}
static int g_debug = -1;
static bool Debug() {
    if (g_debug < 0) {
        char v[8] = "";
        g_debug = GetEnvironmentVariableA("ARCADE_RIO_LOG", v, sizeof v) > 0 ? atoi(v) : 0;
    }
    return g_debug > 0;
}

static void Setup() {
    static bool done = false;
    if (done) return;
    done = true;
    g_ep[0] = {7, 5, 0x81, 2, 64, 0, 0, 0, nullptr, 0};
    g_ep[1] = {7, 5, 0x02, 2, 64, 0, 0, 0, nullptr, 0};
    g_alt = {9, 4, 0, 0, 2, 0xFF, 0, 0, 0, g_ep, nullptr, 0};
    g_if = {&g_alt, 1};
    g_cfg = {9, 2, 32, 1, 1, 0, 0x80, 50, &g_if, nullptr, 0};
    memset(&g_dev, 0, sizeof g_dev);
    strcpy(g_dev.filename, "\\\\.\\libusb0-0001--0x0c70-0x0780");
    g_dev.bus = &g_bus;
    g_dev.descriptor = {18, 1, 0x0110, 0xFF, 0, 0, 64, 0x0C70, 0x0780, 0x0100, 1, 2, 3, 1};
    g_dev.config = &g_cfg;
    g_dev.devnum = 1;
    memset(&g_bus, 0, sizeof g_bus);
    strcpy(g_bus.dirname, "bus-0");
    g_bus.devices = &g_dev;
    HMODULE io = LoadLibraryA("gvio.dll");
    g_pad = io ? (PadRead)GetProcAddress(io, "GvPadRead") : nullptr;
    g_keypadRead = io ? (KeypadRead)GetProcAddress(io, "GvKeypad") : nullptr;
    Say("RIO board (libusb0 stand-in): one board, USB 0C70:0780%s", g_pad ? ", played from the pad" : ", NO pad");
}

// the pad -> the board's inputs. Which group/bit the game reads as what is set by the table below (found with the
// game's own I/O test screen); analog 0 the wheel, 1 the gas, 2 the brake
static unsigned g_tick;
static bool g_cmdGas;   // (test: "g" in rio_cmd.txt = gas pressed)
static unsigned char g_keypad = 0xFF;   // Batman: data[17], keypad key number high nibble (15 = none)
static bool IsBatman() {   // Batman's sdaemon.exe (its link time; Cars 2 uses the same board with other pins)
    static const bool yes = [] {
        const BYTE* m = (const BYTE*)GetModuleHandleA(nullptr);
        return *(const DWORD*)(m + *(const LONG*)(m + 0x3C) + 8) == 0x54920000u;
    }();
    return yes;
}
static void FillInputs(unsigned char* p) {
    GvPad g = {};
    if (g_pad) g_pad(&g);
    unsigned char* d = p + 3;
    unsigned b = g.buttons;
    // 16 groups of 4 bits: groups 0..7 = data[0..3] (high nibble first), groups 8..13 = data[5..7]
    unsigned short groups[16] = {};
    char raw[8] = "";
    if (GetEnvironmentVariableA("ARCADE_RIO_RAW", raw, sizeof raw) > 0) {
        // test mode: the pad's 16 buttons straight into groups 0..3 (to see on the I/O test screen which is which)
        groups[0] = b & 0xF, groups[1] = b >> 4 & 0xF, groups[2] = b >> 8 & 0xF, groups[3] = b >> 12 & 0xF;
    }
    char cm[8] = "";
    if (GetEnvironmentVariableA("ARCADE_RIO_CMD", cm, sizeof cm) > 0) {
        // test: LocalState\rio_cmd.txt holds "group.bit" items (e.g. "3.0 5.0 5.0"): each pressed 300 ms, 300 ms apart
        static char queue[512];
        static int qpos = 0, qlen = 0;
        static DWORD lastPoll = 0, phaseAt = 0;
        static int curK = -1, curB = 0;
        static bool down = false;
        static int holdMs = 300;
        DWORD now = GetTickCount();
        if (qpos >= qlen && !down && now - lastPoll > 300) {
            lastPoll = now;
            char dir[400] = "";
            if (GetEnvironmentVariableA("ARCADE_LOCAL", dir, sizeof dir) > 0) {
                strcat_s(dir, "\\rio_cmd.txt");
                HANDLE h = CreateFileA(dir, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    DWORD n = 0;
                    ReadFile(h, queue, sizeof queue - 1, &n, nullptr);
                    CloseHandle(h);
                    DeleteFileA(dir);
                    queue[n] = 0, qlen = (int)n, qpos = 0;
                    Say("RIO cmd: %s", queue);
                }
            }
        }
        if (!down && qpos < qlen && now - phaseAt > 300) {
            while (qpos < qlen && (queue[qpos] < '0' || queue[qpos] > '9') && queue[qpos] != 'g' && queue[qpos] != 'p') qpos++;
            if (qpos < qlen && queue[qpos] == 'p') {   // "p<n>": keypad key n (0-9, 10 '*', 11 '#')
                curK = 100 + atoi(queue + ++qpos), holdMs = 300;
                while (qpos < qlen && queue[qpos] >= '0' && queue[qpos] <= '9') qpos++;
                if (qpos < qlen && queue[qpos] == ':') holdMs = atoi(queue + ++qpos);
                while (qpos < qlen && queue[qpos] >= '0' && queue[qpos] <= '9') qpos++;
                down = true, phaseAt = now;
            }
            else if (qpos < qlen && queue[qpos] == 'g') {
                qpos++, curK = 99, holdMs = 300;
                if (qpos < qlen && queue[qpos] == ':') holdMs = atoi(queue + ++qpos);
                while (qpos < qlen && queue[qpos] >= '0' && queue[qpos] <= '9') qpos++;
                down = true, phaseAt = now;
            }
            else if (qpos < qlen) {
                curK = atoi(queue + qpos), curB = 0;
                while (qpos < qlen && queue[qpos] >= '0' && queue[qpos] <= '9') qpos++;
                if (qpos < qlen && queue[qpos] == '.') curB = atoi(queue + ++qpos);
                while (qpos < qlen && queue[qpos] >= '0' && queue[qpos] <= '9') qpos++;
                holdMs = 300;
                if (qpos < qlen && queue[qpos] == ':') holdMs = atoi(queue + ++qpos);
                while (qpos < qlen && queue[qpos] >= '0' && queue[qpos] <= '9') qpos++;
                down = true, phaseAt = now;
            }
        } else if (down && now - phaseAt > (DWORD)holdMs) {
            down = false, phaseAt = now;
        }
        g_cmdGas = down && curK == 99;
        g_keypad = (unsigned char)((down && curK >= 100 && curK <= 111 ? curK - 100 : 15) << 4 | 0x0F);
        unsigned char k[13] = {};
        if (down && curK >= 0 && curK < 13) k[curK] = (unsigned char)(1 << (curB & 3));
        d[0] = (unsigned char)(k[0] << 4 | k[1]); d[1] = (unsigned char)(k[2] << 4);
        d[2] = (unsigned char)(k[3] << 4 | k[4]); d[3] = (unsigned char)(k[5] << 4 | k[6]);
        d[5] = (unsigned char)(k[7] << 4 | k[8]); d[6] = (unsigned char)(k[9] << 4 | k[10]); d[7] = (unsigned char)(k[11] << 4 | k[12]);
        groups[0] = 0xFFFF;
    }
    char sw[8] = "";
    if (groups[0] != 0xFFFF && GetEnvironmentVariableA("ARCADE_RIO_SWEEP", sw, sizeof sw) > 0) {
        // test: one input at a time, 8 s each after 30 s, in the game's own pin order k0..k12 (4 bits each)
        static DWORD t0 = GetTickCount();
        static int last = -1;
        DWORD ms = GetTickCount() - t0;
        int step = ms < 30000 ? -1 : int((ms - 30000) / 8000);
        if (step >= 52) step = -1;
        if (step != last) { last = step; if (step >= 0) Say("RIO sweep: pin k%d bit %d", step / 4, step % 4); else Say("RIO sweep: none"); }
        unsigned char k[13] = {};
        if (step >= 0) k[step / 4] = (unsigned char)(1 << (step % 4));
        d[0] = (unsigned char)(k[0] << 4 | k[1]); d[1] = (unsigned char)(k[2] << 4);
        d[2] = (unsigned char)(k[3] << 4 | k[4]); d[3] = (unsigned char)(k[5] << 4 | k[6]);
        d[5] = (unsigned char)(k[7] << 4 | k[8]); d[6] = (unsigned char)(k[9] << 4 | k[10]); d[7] = (unsigned char)(k[11] << 4 | k[12]);
        groups[0] = 0xFFFF;   // (marker: skip the normal fill below)
    }
    if (groups[0] != 0xFFFF && IsBatman() && !raw[0]) {
        // Batman (2014): the board's pins as the game reads them (found on the Series X, 12-14, with the game's
        // operator menu and in play): k0/k1 the wheel's two red buttons (fire; select in menus), k2 the bat button
        // (view; skips movies), k3 Test, k4 Service, k5 Volume up, k6 Volume down (menu up/down)
        // the dashboard keypad (missile disarm codes): the board sends ONE key number in data[17]'s high nibble,
        // 0-9 the digits, 10 '*', 11 '#', 15 none (the game's own idle value; read at 0x12fae30, table 0x198e340).
        // The loader's keypad (keypad.cpp) gives it: tap View for the on-screen keypad, or hold View + a button.
        // (An older loader without GvKeypad: hold View: A 1, B 2, X 3, Y 4, D-pad up 5 / right 6 / down 7 / left 8,
        // LB 9, RB 0, L3 *, R3 #.)
        int key = 15;
        if (g_keypadRead) {
            key = (int)g_keypadRead(1) & 15;   // (the pad's buttons already come without the keypad's)
        } else if (b & 0x20) {
            static const struct { unsigned short bit; unsigned char key; } kKeys[] = {
                {0x1000, 1}, {0x2000, 2}, {0x4000, 3}, {0x8000, 4}, {0x01, 5}, {0x08, 6},
                {0x02, 7}, {0x04, 8}, {0x100, 9}, {0x200, 0}, {0x40, 10}, {0x80, 11}};
            for (auto& m : kKeys)
                if (b & m.bit) { key = m.key; break; }
            b = 0;
        }
        unsigned char k[13] = {};
        if (b & (0x1000 | 0x10)) k[0] = 1;   // A, Menu: fire / select / start
        if (b & (0x200 | 0x4000)) k[1] = 1;  // RB, X: the other fire button
        if (b & 0x2000) k[1] = 1;            // B: (boost has no pin of its own found yet: fires too)
        if (b & 0x8000) k[2] = 1;            // Y: view / skip
        if (b & 0x40) k[3] = 1;              // L3: Test (operator menu)
        if (b & 0x80) k[4] = 1;              // R3: Service
        if (b & 0x01) k[5] = 1;              // D-pad up: Volume up (menu up)
        if (b & 0x02) k[6] = 1;              // D-pad down: Volume down (menu down)
        d[0] = (unsigned char)(k[0] << 4 | k[1]); d[1] = (unsigned char)(k[2] << 4);
        d[2] = (unsigned char)(k[3] << 4 | k[4]); d[3] = (unsigned char)(k[5] << 4 | k[6]);
        d[5] = d[6] = d[7] = 0;
        g_keypad = (unsigned char)(key << 4 | 0x0F);
        groups[0] = 0xFFFF;
    }
    if (groups[0] != 0xFFFF) {
    d[0] = (unsigned char)(groups[0] << 4 | groups[1]);
    d[1] = (unsigned char)(groups[2] << 4 | groups[3]);
    d[2] = (unsigned char)(groups[4] << 4 | groups[5]);
    d[3] = (unsigned char)(groups[6] << 4 | groups[7]);
    d[5] = (unsigned char)(groups[8] << 4 | groups[9]);
    d[6] = (unsigned char)(groups[10] << 4 | groups[11]);
    d[7] = (unsigned char)(groups[12] << 4 | groups[13]);
    }
    int a[4];
    // the units the game's calibration is in: Batman (2014) 0..255 in the 12-bit fields (defaults 10..245, centre
    // 126..129; a 12-bit centre read as far past full right); Cars 2 (2013) full 12-bit (its settings: wheel 279..3702)
    static const int shift = [] {
        const BYTE* m = (const BYTE*)GetModuleHandleA(nullptr);
        DWORD stamp = *(const DWORD*)(m + *(const LONG*)(m + 0x3C) + 8);
        return stamp == 0x54920000u ? 8 : 4;   // Batman's sdaemon.exe: 8-bit
    }();
    a[0] = (g.lx + 32768) >> shift;             // wheel, centred
    a[1] = shift == 8 ? g.rt : g.rt * 4095 / 255;   // gas
    if (g_cmdGas) a[1] = shift == 8 ? 255 : 4095;
    a[2] = shift == 8 ? g.lt : g.lt * 4095 / 255;   // brake
    a[3] = 0;
    for (int k = 0; k < 4; k++) a[k] = a[k] < 0 ? 0 : a[k] > 4095 ? 4095 : a[k];
    d[11] = (unsigned char)((a[0] >> 8) << 4 | (a[1] >> 8));
    d[12] = (unsigned char)((a[2] >> 8) << 4 | (a[3] >> 8));
    d[13] = (unsigned char)a[0];
    d[14] = (unsigned char)a[1];
    d[15] = (unsigned char)a[2];
    d[16] = (unsigned char)a[3];
    d[17] = IsBatman() ? g_keypad : 0;
}
static void FillStatus(unsigned char* p) {
    unsigned char* d = p + 3;
    d[1] = 0x01, d[2] = 0x00;   // board version 1
    d[3] = 0;
    d[4] = 0;
    d[5] = 0, d[6] = 0;
}

extern "C" {
__declspec(dllexport) void usb_init(void) { Setup(); }
__declspec(dllexport) int usb_find_busses(void) { Setup(); return 1; }
__declspec(dllexport) int usb_find_devices(void) { Setup(); return 1; }
__declspec(dllexport) usb_bus* usb_get_busses(void) { Setup(); return &g_bus; }
__declspec(dllexport) usb_dev_handle* usb_open(usb_device* d) {
    Setup();
    if (d != &g_dev) return nullptr;
    g_handle.d = d, g_handle.open = 1;
    Say("RIO board: opened by the game");
    return &g_handle;
}
__declspec(dllexport) int usb_close(usb_dev_handle* h) { if (h) h->open = 0; return 0; }
__declspec(dllexport) int usb_set_configuration(usb_dev_handle*, int) { return 0; }
__declspec(dllexport) int usb_claim_interface(usb_dev_handle*, int) { return 0; }
__declspec(dllexport) int usb_release_interface(usb_dev_handle*, int) { return 0; }
__declspec(dllexport) int usb_set_altinterface(usb_dev_handle*, int) { return 0; }
__declspec(dllexport) int usb_clear_halt(usb_dev_handle*, unsigned) { return 0; }
__declspec(dllexport) int usb_reset(usb_dev_handle*) { return 0; }
__declspec(dllexport) int usb_resetep(usb_dev_handle*, unsigned) { return 0; }
__declspec(dllexport) int usb_set_debug(int) { return 0; }
__declspec(dllexport) usb_device* usb_device(usb_dev_handle* h) { return h ? h->d : nullptr; }
__declspec(dllexport) char* usb_strerror(void) { return (char*)"no error"; }

static int g_writes, g_reads;
__declspec(dllexport) int usb_bulk_write(usb_dev_handle* h, int ep, char* bytes, int size, int) {
    if (!h || !bytes) return -22;
    if (g_writes < 24 || Debug()) {
        char hex[200] = "";
        int n = size < 40 ? size : 40;
        for (int k = 0; k < n; k++) sprintf(hex + 3 * k, "%02x ", (unsigned char)bytes[k]);
        Say("RIO board: game sends %d bytes to %02x: %s", size, ep, hex);
    }
    g_writes++;
    return size;
}
__declspec(dllexport) int usb_interrupt_write(usb_dev_handle* h, int ep, char* bytes, int size, int t) {
    return usb_bulk_write(h, ep, bytes, size, t);
}
__declspec(dllexport) int usb_bulk_read(usb_dev_handle* h, int ep, char* bytes, int size, int) {
    if (!h || !bytes || size < 24) return -22;
    Sleep(4);   // the board answers about 250 times a second
    unsigned char p[64] = {};
    if (g_reads % 50 == 0) p[0] = 1, FillStatus(p);
    else p[0] = 2, FillInputs(p);
    int n = size < 64 ? size : 64;
    memcpy(bytes, p, n);
    if (g_reads < 4) Say("RIO board: read %d (type %d)", g_reads, p[0]);
    g_reads++;
    g_tick++;
    return n;
}
__declspec(dllexport) int usb_interrupt_read(usb_dev_handle* h, int ep, char* bytes, int size, int t) {
    return usb_bulk_read(h, ep, bytes, size, t);
}
__declspec(dllexport) int usb_control_msg(usb_dev_handle*, int, int, int, int, char*, int size, int) { return size; }
__declspec(dllexport) int usb_get_string(usb_dev_handle*, int, int, char* buf, size_t len) {
    if (buf && len) buf[0] = 0;
    return 0;
}
__declspec(dllexport) int usb_get_string_simple(usb_dev_handle*, int idx, char* buf, size_t len) {
    const char* s = idx == 1 ? "Raw Thrills" : idx == 2 ? "RIO" : "0001";
    if (!buf || !len) return -22;
    strncpy(buf, s, len - 1);
    buf[len - 1] = 0;
    return (int)strlen(buf);
}
__declspec(dllexport) int usb_get_descriptor(usb_dev_handle*, unsigned char, unsigned char, void*, int) { return -22; }
__declspec(dllexport) int usb_get_descriptor_by_endpoint(usb_dev_handle*, int, unsigned char, unsigned char, void*, int) {
    return -22;
}
__declspec(dllexport) const void* usb_get_version(void) {
    static int v[8] = {0, 1, 12, 2, 0, 1, 12, 2};
    return v;
}
__declspec(dllexport) int usb_bulk_setup_async(usb_dev_handle*, void** c, unsigned char) { if (c) *c = nullptr; return -22; }
__declspec(dllexport) int usb_interrupt_setup_async(usb_dev_handle*, void** c, unsigned char) { if (c) *c = nullptr; return -22; }
__declspec(dllexport) int usb_isochronous_setup_async(usb_dev_handle*, void** c, unsigned char, int) { if (c) *c = nullptr; return -22; }
__declspec(dllexport) int usb_submit_async(void*, char*, int) { return -22; }
__declspec(dllexport) int usb_reap_async(void*, int) { return -22; }
__declspec(dllexport) int usb_reap_async_nocancel(void*, int) { return -22; }
__declspec(dllexport) int usb_cancel_async(void*) { return 0; }
__declspec(dllexport) int usb_free_async(void**) { return 0; }
__declspec(dllexport) int usb_reset_ex(usb_dev_handle*, unsigned) { return 0; }
__declspec(dllexport) int usb_install_service_np(void) { return 0; }
__declspec(dllexport) int usb_uninstall_service_np(void) { return 0; }
__declspec(dllexport) int usb_install_driver_np(const char*) { return 0; }
__declspec(dllexport) int usb_touch_inf_file_np(const char*) { return 0; }
__declspec(dllexport) int usb_install_needs_restart_np(void) { return 0; }
__declspec(dllexport) int usb_install_npA(HWND, LPCSTR, DWORD, INT) { return 0; }
__declspec(dllexport) int usb_install_npW(HWND, LPCWSTR, DWORD, INT) { return 0; }
__declspec(dllexport) void CALLBACK usb_install_service_np_rundll(HWND, HINSTANCE, LPSTR, int) {}
__declspec(dllexport) void CALLBACK usb_uninstall_service_np_rundll(HWND, HINSTANCE, LPSTR, int) {}
__declspec(dllexport) void CALLBACK usb_install_driver_np_rundll(HWND, HINSTANCE, LPSTR, int) {}
__declspec(dllexport) void CALLBACK usb_touch_inf_file_np_rundll(HWND, HINSTANCE, LPSTR, int) {}
__declspec(dllexport) void CALLBACK usb_install_np_rundll(HWND, HINSTANCE, LPSTR, int) {}
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
