// BatteryTray (native): one small tray icon that shows the battery level of your wireless gear.
// Pure Win32 + C++, no .NET, no GDI+. Sources:
//   1. Bluetooth devices that report a battery value to Windows (checked every 5 minutes)
//   2. Razer wireless devices: Razer's HID battery command (no Synapse needed)
//   3. YUNZII 2.4 GHz receivers: the same status query the YUNZII Driver uses
//   4. DualSense controllers over USB or Bluetooth: read from the controller's own reports
//
// Build (MinGW-w64):
//   x86_64-w64-mingw32-g++ -O2 -s -static -municode -mwindows -std=c++17 BatteryTray.cpp -o BatteryTray.exe
//     -lsetupapi -lhid -lcfgmgr32 -ldwmapi -lpsapi -lshell32 -lgdi32 -luser32 -ladvapi32 -lole32

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#undef WINVER
#define WINVER 0x0A00

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <devpropdef.h>
#include <dwmapi.h>
#include <psapi.h>
extern "C" {
#include <hidsdi.h>
#include <hidpi.h>
}

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <map>
#include <set>
#include <string>
#include <vector>

// ================================================================== basics
enum Kind { KMouse, KKeyboard, KController, KHeadset, KOther };

struct Reading
{
    std::wstring key, name;
    int pct = -1;
    bool charging = false, stale = false;
    bool keepLast = false;          // device is there but could not be read: keep the last known value
    bool guess = false;             // the level shown is the last known one, not a live reading
    FILETIME seenFt = {};           // wall clock time of the last reading
    Kind kind = KOther;
    ULONGLONG seen = 0, ttl = 0;   // GetTickCount64 based
    ULONGLONG liveAt = 0;          // when the level was last read live
};

struct RGBA { BYTE r, g, b, a; };

static RGBA LevelColor(int pct)
{
    if (pct < 0) return { 140, 140, 140, 255 };
    if (pct < 20) return { 255, 69, 58, 255 };   // iOS red
    if (pct < 50) return { 255, 204, 0, 255 };   // iOS yellow
    return { 48, 209, 88, 255 };                 // iOS green
}

static std::wstring Lower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static Kind GuessKind(const std::wstring& name)
{
    std::wstring n = Lower(name);
    auto any = [&](std::initializer_list<const wchar_t*> l) {
        for (auto w : l) if (n.find(w) != std::wstring::npos) return true;
        return false;
    };
    if (any({ L"controller", L"dualsense", L"dualshock", L"gamepad", L"xbox", L"joy-con", L"wolverine" })) return KController;
    if (any({ L"headset", L"blackshark", L"kraken", L"barracuda", L"nari", L"hammerhead", L"headphone", L"buds", L"airpods" })) return KHeadset;
    if (any({ L"keyboard", L"blackwidow", L"huntsman", L"deathstalker", L"ornata", L"pro type", L"rt75", L"yunzii" })) return KKeyboard;
    if (any({ L"mouse", L"deathadder", L"viper", L"basilisk", L"naga", L"cobra", L"orochi", L"mamba", L"lancehead", L"pro click", L"atheris" })) return KMouse;
    return KOther;
}

static std::wstring ConfigFolder()
{
    wchar_t path[MAX_PATH] = {};
    SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, path);
    std::wstring dir = std::wstring(path) + L"\\BatteryTray";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

static std::string ToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring FromUtf8(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static void WriteFileUtf8(const std::wstring& path, const std::wstring& text, bool append)
{
    HANDLE h = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           append ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    std::string u = ToUtf8(text);
    DWORD written = 0;
    WriteFile(h, u.data(), (DWORD)u.size(), &written, nullptr);
    CloseHandle(h);
}

static void Log(const std::wstring& msg)
{
    std::wstring path = ConfigFolder() + L"\\log.txt";
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 200000) DeleteFileW(path.c_str());
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t stamp[64];
    swprintf(stamp, 64, L"%04d-%02d-%02d %02d:%02d:%02d  ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    WriteFileUtf8(path, stamp + msg + L"\r\n", true);
}

static std::wstring Hex(const BYTE* b, size_t len, size_t count)
{
    std::wstring s;
    wchar_t t[4];
    for (size_t i = 0; i < len && i < count; i++) { swprintf(t, 4, L"%02X", b[i]); if (!s.empty()) s += L' '; s += t; }
    return s;
}

// ================================================================== HID enumeration
struct HidInfo
{
    std::wstring path, product;
    USHORT vid = 0, pid = 0, page = 0, usage = 0;
    int featLen = 0, inLen = 0;
    DWORD devInst = 0;
};

static HANDLE OpenHid(const std::wstring& path, DWORD flags = 0)
{
    // Mouse and keyboard collections belong to Windows, so read/write access can fail.
    // Feature reports still work on a handle opened with no access rights.
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h != INVALID_HANDLE_VALUE) return h;
    return CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
}

template <class F>
static std::vector<HidInfo> HidEnumerate(F vendorFilter)
{
    std::vector<HidInfo> list;
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return list;
    for (DWORD i = 0;; i++)
    {
        SP_DEVICE_INTERFACE_DATA did = { sizeof(did) };
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, i, &did)) break;
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &did, nullptr, 0, &req, nullptr);
        if (!req) continue;
        std::vector<BYTE> mem(req);
        auto detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)mem.data();
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA dev = { sizeof(dev) };
        if (!SetupDiGetDeviceInterfaceDetailW(set, &did, detail, req, &req, &dev)) continue;
        std::wstring path = detail->DevicePath;

        // cheap VID check from the path before opening anything
        std::wstring lp = Lower(path);
        size_t vi = lp.find(L"vid_");
        if (vi != std::wstring::npos && lp.size() >= vi + 8)
        {
            USHORT v = (USHORT)wcstoul(lp.substr(vi + 4, 4).c_str(), nullptr, 16);
            if (v && !vendorFilter(v)) continue;
        }

        HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES attr = { sizeof(attr) };
        PHIDP_PREPARSED_DATA pd = nullptr;
        if (HidD_GetAttributes(h, &attr) && vendorFilter(attr.VendorID) && HidD_GetPreparsedData(h, &pd))
        {
            HIDP_CAPS caps = {};
            HidP_GetCaps(pd, &caps);
            HidD_FreePreparsedData(pd);
            wchar_t prod[128] = {};
            HidD_GetProductString(h, prod, sizeof(prod) - sizeof(wchar_t));
            HidInfo info;
            info.path = path;
            info.product = prod;
            info.vid = attr.VendorID;
            info.pid = attr.ProductID;
            info.page = caps.UsagePage;
            info.usage = caps.Usage;
            info.featLen = caps.FeatureReportByteLength;
            info.inLen = caps.InputReportByteLength;
            info.devInst = dev.DevInst;
            list.push_back(info);
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return list;
}

// ================================================================== source 1: Bluetooth (Windows battery value)
static const DEVPROPKEY kBattery = { { 0x104EA319, 0x6EE2, 0x4701, { 0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5 } }, 2 };
static const DEVPROPKEY kFriendly = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
static const DEVPROPKEY kDesc = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 2 };
static const DEVPROPKEY kContainer = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };

static std::wstring DevString(HDEVINFO set, SP_DEVINFO_DATA& d, const DEVPROPKEY& key)
{
    wchar_t buf[256] = {};
    DEVPROPTYPE type;
    DWORD req = 0;
    if (!SetupDiGetDevicePropertyW(set, &d, &key, &type, (BYTE*)buf, sizeof(buf) - sizeof(wchar_t), &req, 0)) return L"";
    return buf;
}

static void BluetoothRead(std::vector<Reading>& out, std::wstring* diag)
{
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return;
    std::map<std::wstring, size_t> byContainer;
    for (DWORD i = 0;; i++)
    {
        SP_DEVINFO_DATA d = { sizeof(d) };
        if (!SetupDiEnumDeviceInfo(set, i, &d)) break;
        BYTE b[4] = {};
        DEVPROPTYPE type;
        DWORD req;
        if (!SetupDiGetDevicePropertyW(set, &d, &kBattery, &type, b, sizeof(b), &req, 0)) continue;
        ULONG status = 0, problem = 0;
        CONFIGRET cr = CM_Get_DevNode_Status(&status, &problem, d.DevInst, 0);
        std::wstring name = DevString(set, d, kFriendly);
        if (name.empty()) name = DevString(set, d, kDesc);
        if (name.empty()) name = L"Bluetooth device";
        if (diag)
        {
            wchar_t line[400];
            swprintf(line, 400, L"\"%ls\" battery=%d cr=%d status=%lX problem=%lu\r\n", name.c_str(), b[0], (int)cr, status, problem);
            *diag += line;
            continue;
        }
        if (b[0] > 100 || cr != CR_SUCCESS || !(status & DN_STARTED)) continue;   // not connected right now
        std::wstring container = name;
        GUID g;
        if (SetupDiGetDevicePropertyW(set, &d, &kContainer, &type, (BYTE*)&g, sizeof(g), &req, 0))
        {
            wchar_t gs[64]; StringFromGUID2(g, gs, 64); container = gs;
        }
        auto it = byContainer.find(container);
        if (it != byContainer.end())
        {
            Reading& r = out[it->second];
            if (name.size() > r.name.size() && name.rfind(L"Bluetooth", 0) != 0) r.name = name;
            continue;
        }
        Reading r;
        r.key = L"bt:" + container;
        r.name = name;
        r.pct = b[0];
        r.kind = GuessKind(name);
        r.ttl = 6 * 60 * 1000;
        byContainer[container] = out.size();
        out.push_back(r);
    }
    SetupDiDestroyDeviceInfoList(set);
}

// ================================================================== source 2: Razer
static const USHORT kRazerVid = 0x1532;
static const int kRazerLen = 91;   // report id + 90 byte Razer packet
static std::map<std::wstring, BYTE> g_razerTid;

// Sends one Razer power command (class 0x07) and returns the response.
static bool RazerQuery(HANDLE h, const std::wstring& key, BYTE cmd, BYTE resp[kRazerLen])
{
    std::vector<BYTE> tids;
    auto it = g_razerTid.find(key);
    if (it != g_razerTid.end()) tids.push_back(it->second);
    for (BYTE t : { 0x1F, 0x3F, 0xFF, 0x9F, 0x08 }) if (std::find(tids.begin(), tids.end(), t) == tids.end()) tids.push_back(t);

    for (BYTE tid : tids)
    {
        BYTE req[kRazerLen] = {};
        req[2] = tid;    // transaction id
        req[6] = 0x02;   // data size
        req[7] = 0x07;   // command class: power
        req[8] = cmd;    // 0x80 battery, 0x84 charging
        BYTE crc = 0;
        for (int i = 3; i < 89; i++) crc ^= req[i];
        req[89] = crc;
        if (!HidD_SetFeature(h, req, kRazerLen)) continue;
        for (int attempt = 0; attempt < 6; attempt++)
        {
            Sleep(60);
            memset(resp, 0, kRazerLen);
            if (!HidD_GetFeature(h, resp, kRazerLen)) break;
            BYTE status = resp[1];
            if (status == 0x01) continue;   // busy, ask again
            if (status == 0x02 && resp[7] == 0x07 && resp[8] == cmd) { g_razerTid[key] = tid; return true; }
            break;                           // wrong transaction id: try the next one
        }
    }
    return false;
}

// The same mouse shows up with one product id on its receiver and another on its cable, so a Razer device is
// keyed by its model name. When both answer, the live reading wins (the receiver reports 0 while the mouse is wired).
static void RazerRead(const std::vector<HidInfo>& all, std::vector<Reading>& out, std::wstring* diag)
{
    std::map<std::wstring, Reading> found;
    std::set<std::wstring> asked;
    for (const HidInfo& info : all)
    {
        if (info.vid != kRazerVid) continue;
        if (info.featLen != kRazerLen)
        {
            if (diag)
            {
                wchar_t line[200];
                swprintf(line, 200, L"%04X page=%04X usage=%04X feat=%d: skipped (not a 91 byte control collection)\r\n", info.pid, info.page, info.usage, info.featLen);
                *diag += line;
            }
            continue;
        }
        wchar_t pidBuf[8]; swprintf(pidBuf, 8, L"%04X", info.pid);
        if (asked.count(pidBuf)) continue;
        std::wstring name = info.product.empty() ? L"Razer device" : info.product;
        std::wstring key = L"razer:" + Lower(name);
        HANDLE h = OpenHid(info.path);
        if (h == INVALID_HANDLE_VALUE) continue;
        BYTE bat[kRazerLen], chg[kRazerLen];
        bool ok = RazerQuery(h, pidBuf, 0x80, bat);
        bool charging = ok && RazerQuery(h, pidBuf, 0x84, chg) && chg[10] == 1;
        CloseHandle(h);
        if (diag)
        {
            wchar_t line[300];
            swprintf(line, 300, L"%04X \"%ls\": %ls%ls\r\n", info.pid, info.product.c_str(), ok ? (L"answer " + Hex(bat, kRazerLen, 12)).c_str() : L"no answer",
                     charging ? L" (charging)" : L"");
            *diag += line;
            continue;
        }
        if (!ok) continue;
        asked.insert(pidBuf);
        Reading r;
        r.key = key;
        r.name = name;
        r.charging = charging;
        r.kind = GuessKind(r.name);
        r.ttl = 20 * 60 * 1000;
        int raw = bat[10];
        if (raw == 0 && !charging) { r.pct = -1; r.stale = true; }   // asleep: keep last known value
        else r.pct = (int)std::lround(raw * 100.0 / 255.0);
        auto it = found.find(key);
        bool better = it == found.end() || (it->second.stale && !r.stale) || (!it->second.charging && r.charging && !r.stale);
        if (better) found[key] = r;
    }
    for (auto& kv : found) out.push_back(kv.second);
}

// ================================================================== source 3: YUNZII 2.4 GHz receiver
// VID/PID pairs of the 2.4 GHz receivers the YUNZII Driver talks to (taken from the driver).
static const DWORD kDongles[] = {
    0x31514011, 0x31514014, 0x31514017, 0x31514021, 0x31514027, 0x3151402D, 0x31514038, 0x31515006, 0x31515007, 0x31515008,
    0x31515020, 0x31515026, 0x3151502B, 0x31515031, 0x31515037, 0x31515038, 0x3151503D, 0x3151503F, 0x31515040, 0x31515042,
    0x31515045, 0x3151504B, 0x3151504E, 0x31515050, 0x31515055, 0x31515052, 0x3151505A, 0x31515072, 0x39AB7001, 0x25AA2008,
    0x25AA4008, 0x25AA4018, 0x342DE3E0, 0x342DE3E1, 0x342DE3E2, 0x342DE3E6, 0x342DE3E7, 0x342DE3E8, 0x342DE3F5, 0x342DE3F6,
    0x342DE3F7, 0x342DE3FB, 0x342DE3FC, 0x342DE3FD, 0x374AA205, 0x374AA217, 0x374AA220, 0x374AA223, 0x374AA226, 0x374AA229,
    0x374AA234, 0x374AA237, 0x374AA251, 0x374AA263, 0x374AA268, 0x374AA311, 0x374AA314, 0x374AA319, 0x374AA322, 0x374AA329,
    0x374AA355, 0x374AA364, 0x347AA302, 0x347AA305, 0x0DB0197E, 0x39AB9019, 0x379A1804, 0x379A1807, 0x38A90002, 0x145F0376,
    0x145F038D, 0x145F03B5, 0x145F03B6, 0x38EE0000, 0x38EE0002, 0x391D1A04, 0x391D1A0E, 0x391D1A08, 0x391D1A13, 0x391D1A25,
    0x391D1A2B, 0x391D2A07, 0x391D1A34, 0x0DB08E9A, 0x391D2A05, 0x14A5C045, 0x38EE0039 };

static bool IsYunziiVendor(USHORT vid)
{
    for (DWORD d : kDongles) if ((d >> 16) == vid) return true;
    return false;
}

static bool IsYunziiDongle(const HidInfo& i)
{
    DWORD id = ((DWORD)i.vid << 16) | i.pid;
    if (std::find(std::begin(kDongles), std::end(kDongles), id) == std::end(kDongles)) return false;
    return i.page == 0xFFFF && i.usage == 2 && i.featLen >= 10;
}

// A YUNZII keyboard on its cable shows up as its own USB keyboard instead of behind the receiver. Over the cable it
// does not report a level (the YUNZII Driver shows 100% for any wired keyboard), so it is listed as charging.
static bool IsYunziiWiredKeyboard(const HidInfo& i)
{
    if (i.vid != 0x3151 && i.vid != 0x39AB) return false;
    for (DWORD d : kDongles) if (d == (((DWORD)i.vid << 16) | i.pid)) return false;
    // 3151 is shared with other brands' keyboards, so the product name has to say YUNZII ("YUNZII RT75 PRO Keyboard")
    if (i.vid == 0x3151 && Lower(i.product).find(L"yunzii") == std::wstring::npos) return false;
    return i.page == 0x0001 && i.usage == 0x0006;
}

static void YunziiRead(const std::vector<HidInfo>& all, std::vector<Reading>& out, std::wstring* diag)
{
    bool wired = false;
    for (const HidInfo& info : all) if (IsYunziiWiredKeyboard(info)) wired = true;
    if (diag) *diag += std::wstring(L"keyboard on its cable: ") + (wired ? L"yes" : L"no") + L"\r\n";
    if (wired && !diag)
    {
        Reading r;
        r.key = L"yunzii-kb";
        r.name = L"YUNZII keyboard";
        r.kind = KKeyboard;
        r.ttl = 3 * 60 * 1000;
        r.charging = true;
        r.keepLast = true;
        out.push_back(r);
    }
    for (const HidInfo& info : all)
    {
        if (!IsYunziiDongle(info)) continue;
        HANDLE h = OpenHid(info.path);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::vector<BYTE> data;
        std::vector<BYTE> req(info.featLen), resp(info.featLen);
        for (int attempt = 0; attempt < 3 && data.empty(); attempt++)
        {
            std::fill(req.begin(), req.end(), 0);
            req[1] = 0xF7;   // "receiver status" command
            if (!HidD_SetFeature(h, req.data(), info.featLen)) { Sleep(50); continue; }
            Sleep(15);
            std::fill(resp.begin(), resp.end(), 0);
            if (!HidD_GetFeature(h, resp.data(), info.featLen)) { Sleep(50); continue; }
            const BYTE* d = resp.data() + 1;
            if (diag) { *diag += L"F7 answer: " + Hex(resp.data(), resp.size(), 12) + L"\r\n"; }
            int t = d[6];
            if (t >= 1 && t <= 3 && d[1] <= 100 && d[2] <= 100) data.assign(d, d + info.featLen - 1);
            else Sleep(50);
        }
        CloseHandle(h);
        if (diag || data.empty()) continue;
        int type = data[6];
        if ((type == 1 || type == 3) && !wired)
        {
            Reading r;
            r.key = L"yunzii-kb";   // one key for the receiver and the cable
            r.name = L"YUNZII keyboard";
            r.kind = KKeyboard;
            r.ttl = 20 * 60 * 1000;
            if (data[3] == 0) r.pct = data[1]; else { r.pct = -1; r.stale = true; }
            out.push_back(r);
        }
        if (type == 2 || type == 3)
        {
            Reading r;
            r.key = L"yunzii-mouse";
            r.name = L"YUNZII mouse";
            r.kind = KMouse;
            r.ttl = 20 * 60 * 1000;
            if (data[4] == 0) r.pct = data[2]; else { r.pct = -1; r.stale = true; }
            out.push_back(r);
        }
    }
}

// Diagnostics only: what a YUNZII keyboard on its cable says. Listens to its vendor input collection for a moment
// and asks its vendor feature collection the receiver's status question.
static void YunziiWiredProbe(const std::vector<HidInfo>& all, std::wstring& diag)
{
    for (const HidInfo& info : all)
    {
        if (!IsYunziiVendor(info.vid) || IsYunziiDongle(info) || info.page < 0xFF00) continue;
        wchar_t head[200];
        swprintf(head, 200, L"%04X %04X page=%04X usage=%04X in=%d feat=%d \"%ls\":", info.vid, info.pid, info.page, info.usage, info.inLen, info.featLen, info.product.c_str());
        diag += head;
        if (info.inLen > 0)
        {
            HANDLE h = CreateFileW(info.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h != INVALID_HANDLE_VALUE)
            {
                HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                std::vector<BYTE> buf(info.inLen);
                int got = 0;
                for (int i = 0; i < 4 && got < 3; i++)
                {
                    OVERLAPPED ov = {};
                    ov.hEvent = ev;
                    ResetEvent(ev);
                    DWORD n = 0;
                    if (!ReadFile(h, buf.data(), (DWORD)buf.size(), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) break;
                    if (WaitForSingleObject(ev, 500) == WAIT_OBJECT_0) GetOverlappedResult(h, &ov, &n, FALSE);
                    else { CancelIoEx(h, &ov); GetOverlappedResult(h, &ov, &n, TRUE); n = 0; }
                    if (n > 0) { diag += L" in[" + Hex(buf.data(), n, 12) + L"]"; got++; }
                }
                if (!got) diag += L" no input";
                CloseHandle(ev);
                CloseHandle(h);
            }
            else diag += L" input not readable";
        }
        if (info.featLen >= 10)
        {
            HANDLE h = OpenHid(info.path);
            if (h != INVALID_HANDLE_VALUE)
            {
                std::vector<BYTE> req(info.featLen), resp(info.featLen);
                req[1] = 0xF7;
                bool sent = HidD_SetFeature(h, req.data(), info.featLen) != 0;
                Sleep(20);
                bool got = HidD_GetFeature(h, resp.data(), info.featLen) != 0;
                diag += std::wstring(L" F7 ") + (sent ? L"sent" : L"refused") + (got ? L", answer " + Hex(resp.data(), resp.size(), 12) : std::wstring(L", no answer"));
                CloseHandle(h);
            }
        }
        diag += L"\r\n";
    }
}

// ================================================================== source 4: DualSense
static bool IsDualSense(const HidInfo& i)
{
    return i.vid == 0x054C && (i.pid == 0x0CE6 || i.pid == 0x0DF2) && i.page == 0x0001 && i.usage == 0x0005 && i.inLen > 0;
}

// Returns the controller's status byte (low nibble = level, high nibble = charge state), or -1.
// Never changes the controller's mode: over Bluetooth the battery is only in the full reports that
// Steam turns on. In the basic mode games rely on, there is no battery data, so it returns -1.
static int DualSenseStatus(const HidInfo& info, std::wstring& how)
{
    HANDLE h = CreateFileW(info.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) { how = L"could not open (another app may have it exclusively)"; return -1; }
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::vector<BYTE> buf(info.inLen);
    int result = -1;
    how = L"no report seen";
    for (int i = 0; i < 6 && result < 0; i++)
    {
        OVERLAPPED ov = {};
        ov.hEvent = ev;
        ResetEvent(ev);
        DWORD n = 0;
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) break;
        if (WaitForSingleObject(ev, 300) == WAIT_OBJECT_0) GetOverlappedResult(h, &ov, &n, FALSE);
        else { CancelIoEx(h, &ov); GetOverlappedResult(h, &ov, &n, TRUE); n = 0; }
        if (n > 0 && buf[0] == 0x01 && info.inLen == 64) { how = L"usb"; result = buf[53]; break; }
        if (n > 0 && buf[0] == 0x31 && info.inLen >= 78) { how = L"bluetooth"; result = buf[54]; break; }
        if (n > 0 && buf[0] == 0x01) { how = L"bluetooth basic mode (no battery data until Steam enables full reports)"; break; }
    }
    CloseHandle(ev);
    CloseHandle(h);
    return result;
}

// A controller keeps its identity (its Bluetooth address) whether it is on Bluetooth or on a USB cable, so it is not
// listed twice after being plugged in to charge. Over Bluetooth the address is in the parent device's instance id
// (BTHENUM\...&A0AB51C0FFEE_C00000000), which needs nothing from the controller. Over USB it is in feature report 09,
// which is safe to read there (a USB controller always sends its full reports). Never read over Bluetooth.
static std::map<std::wstring, std::wstring> g_dsIds;

static std::wstring DualSenseId(const HidInfo& info)
{
    std::wstring lp = Lower(info.path);
    auto cached = g_dsIds.find(lp);
    if (cached != g_dsIds.end()) return cached->second;
    std::wstring id;
    DEVINST node = info.devInst;
    for (int up = 0; up < 3 && id.empty() && node; up++)
    {
        wchar_t devId[MAX_DEVICE_ID_LEN] = {};
        if (CM_Get_Device_IDW(node, devId, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) break;
        std::wstring d = Lower(devId);
        if (d.rfind(L"bthenum\\", 0) == 0)
        {
            size_t amp = d.rfind(L'&');
            if (amp != std::wstring::npos && d.size() >= amp + 13)
            {
                std::wstring mac = d.substr(amp + 1, 12);
                if (mac.find_first_not_of(L"0123456789abcdef") == std::wstring::npos && mac != L"000000000000") id = mac;
            }
        }
        DEVINST parent = 0;
        if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS) break;
        node = parent;
    }
    if (id.empty() && lp.find(L"vid_054c") != std::wstring::npos && info.featLen >= 7)
    {
        HANDLE h = OpenHid(info.path);
        if (h != INVALID_HANDLE_VALUE)
        {
            std::vector<BYTE> buf(info.featLen);
            buf[0] = 0x09;
            if (HidD_GetFeature(h, buf.data(), (ULONG)buf.size()))
            {
                wchar_t mac[16];
                swprintf(mac, 16, L"%02x%02x%02x%02x%02x%02x", buf[6], buf[5], buf[4], buf[3], buf[2], buf[1]);
                if (wcscmp(mac, L"000000000000") != 0) id = mac;
            }
            CloseHandle(h);
        }
    }
    if (id.empty()) id = lp;   // fall back to the device path
    g_dsIds[lp] = id;
    return id;
}

static void DualSenseRead(const std::vector<HidInfo>& all, std::vector<Reading>& out, std::wstring* diag)
{
    for (const HidInfo& info : all)
    {
        if (!IsDualSense(info)) continue;
        std::wstring how;
        int status = DualSenseStatus(info, how);
        std::wstring id = DualSenseId(info);
        if (diag)
        {
            wchar_t line[400];
            swprintf(line, 400, L"%04X in=%d feat=%d id=%ls: %ls status=%ls\r\n", info.pid, info.inLen, info.featLen, id.size() == 12 ? id.c_str() : L"(path)",
                     how.c_str(), status < 0 ? L"none" : Hex((BYTE*)&status, 1, 1).c_str());
            *diag += line;
            continue;
        }
        Reading r;
        r.key = L"ds:" + id;
        r.name = info.pid == 0x0DF2 ? L"DualSense Edge" : L"DualSense";
        r.kind = KController;
        r.ttl = 3 * 60 * 1000;
        if (status < 0) { r.keepLast = true; out.push_back(r); continue; }   // connected, level not available right now
        int level = status & 0x0F, state = (status >> 4) & 0x0F;
        if (state == 0x0 || state == 0x1) { r.pct = std::min(level * 10 + 5, 100); r.charging = state == 0x1; }
        else if (state == 0x2) r.pct = 100;
        else { r.keepLast = true; }
        out.push_back(r);
    }
}

// ================================================================== source 5: Razer BlackShark V2 Pro headset
// Its receiver (1532:0528) does not use the 90 byte Razer packet. Instead a "get battery" request goes out as
// feature report FF on the vendor collection FF00:0001, the receiver asks the headset, and the answer can be
// read back as feature report FF about 100 ms later. Read only: no settings are written.
static const BYTE kHsAsk[9] = { 0xFF, 0x0A, 0x00, 0xFD, 0x04, 0x12, 0xF1, 0x02, 0x05 };
static const BYTE kHsAnswer[9] = { 0xFF, 0x0F, 0x05, 0xFE, 0x12, 0x04, 0x1F, 0x08, 0x05 };   // a fresh answer starts with this

static bool IsBlackSharkReceiver(const HidInfo& i)
{
    return i.vid == kRazerVid && i.pid == 0x0528 && i.page == 0xFF00 && i.usage == 0x0001 && i.featLen == 64;
}

static void HeadsetRead(const std::vector<HidInfo>& all, std::vector<Reading>& out, std::wstring* diag)
{
    for (const HidInfo& info : all)
    {
        if (!IsBlackSharkReceiver(info)) continue;
        HANDLE h = OpenHid(info.path);
        if (h == INVALID_HANDLE_VALUE) continue;
        BYTE ask[64] = {}, answer[64] = {};
        memcpy(ask, kHsAsk, sizeof(kHsAsk));
        bool fresh = false;
        if (HidD_SetFeature(h, ask, sizeof(ask)))
        {
            for (int i = 0; i < 6 && !fresh; i++)
            {
                Sleep(100);   // the receiver needs a moment to hear back from the headset
                memset(answer, 0, sizeof(answer));
                answer[0] = 0xFF;
                fresh = HidD_GetFeature(h, answer, sizeof(answer)) && memcmp(answer, kHsAnswer, sizeof(kHsAnswer)) == 0;
            }
        }
        CloseHandle(h);
        if (diag) { *diag += L"0528 headset: " + std::wstring(fresh ? L"answer " : L"no fresh answer ") + Hex(answer, sizeof(answer), 16) + L"\r\n"; continue; }
        int millivolts = (answer[12] << 8) | answer[13];
        if (!fresh || millivolts == 0) continue;   // headset off: it moves to "Not connected"
        BYTE power = answer[11], level = answer[14];
        Reading r;
        r.key = L"razer-headset:0528";
        r.name = L"BlackShark V2 Pro";
        r.kind = KHeadset;
        r.ttl = 3 * 60 * 1000;
        if (power == 0x09) { r.charging = true; r.keepLast = true; }   // its level jumps around on the charger: keep the last one
        else if (power == 0x06) r.pct = 100;                          // charged, cable still in
        else if (level <= 100) r.pct = level;
        else r.keepLast = true;
        out.push_back(r);
    }
}

static bool WantedVendor(USHORT v) { return v == kRazerVid || v == 0x054C || IsYunziiVendor(v); }

// ================================================================== diagnostics (%APPDATA%\BatteryTray\diag.txt)
static DWORD WINAPI DiagnosticsThread(LPVOID)
{
    std::wstring s;
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t head[100];
    swprintf(head, 100, L"BatteryTray (native) diagnostics %04d-%02d-%02d %02d:%02d:%02d\r\n\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    s += head;
    s += L"== Devices with a Windows battery value\r\n";
    std::vector<Reading> dummy;
    BluetoothRead(dummy, &s);
    s += L"\r\n== HID collections (vid pid page usage in feat mi product)\r\n";
    auto all = HidEnumerate([](USHORT) { return true; });
    for (auto& h : all)
    {
        std::wstring mi;
        size_t p = Lower(h.path).find(L"mi_");
        if (p != std::wstring::npos && h.path.size() >= p + 5) mi = L" mi=" + h.path.substr(p + 3, 2);
        wchar_t line[400];
        swprintf(line, 400, L"%04X %04X page=%04X usage=%04X in=%d feat=%d%ls \"%ls\"\r\n", h.vid, h.pid, h.page, h.usage, h.inLen, h.featLen, mi.c_str(), h.product.c_str());
        s += line;
    }
    s += L"\r\n== Razer probes\r\n";
    RazerRead(all, dummy, &s);
    s += L"\r\n== YUNZII receiver probes\r\n";
    YunziiRead(all, dummy, &s);
    s += L"\r\n== YUNZII cable probes\r\n";
    YunziiWiredProbe(all, s);
    s += L"\r\n== Razer headset probes\r\n";
    HeadsetRead(all, dummy, &s);
    s += L"\r\n== DualSense probes\r\n";
    DualSenseRead(all, dummy, &s);
    WriteFileUtf8(ConfigFolder() + L"\\diag.txt", s, false);
    Log(L"diagnostics saved");
    return 0;
}

// ================================================================== drawing helpers (anti-aliased, no GDI+)
static float SdRoundRect(float px, float py, float x, float y, float w, float h, float r)
{
    float cx = x + w / 2, cy = y + h / 2, hw = w / 2, hh = h / 2;
    r = std::min(r, std::min(hw, hh));
    float qx = std::fabs(px - cx) - hw + r, qy = std::fabs(py - cy) - hh + r;
    float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - r;
}

struct Pt { float x, y; };

// lightning bolt in a 0..1 box
static void BoltPoints(float x, float y, float w, float h, Pt out[6])
{
    const Pt u[6] = { { 0.62f, 0.00f }, { 0.10f, 0.58f }, { 0.45f, 0.58f }, { 0.36f, 1.00f }, { 0.90f, 0.40f }, { 0.55f, 0.40f } };
    for (int i = 0; i < 6; i++) out[i] = { x + u[i].x * w, y + u[i].y * h };
}

static bool InPoly(const Pt* p, int n, float x, float y)
{
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++)
        if (((p[i].y > y) != (p[j].y > y)) && (x < (p[j].x - p[i].x) * (y - p[i].y) / (p[j].y - p[i].y) + p[i].x)) in = !in;
    return in;
}

static float SegDist(float px, float py, Pt a, Pt b)
{
    float dx = b.x - a.x, dy = b.y - a.y;
    float t = ((px - a.x) * dx + (py - a.y) * dy) / (dx * dx + dy * dy);
    t = std::max(0.f, std::min(1.f, t));
    float ex = a.x + t * dx - px, ey = a.y + t * dy - py;
    return std::sqrt(ex * ex + ey * ey);
}

static float PolyEdgeDist(const Pt* p, int n, float x, float y)
{
    float d = 1e9f;
    for (int i = 0, j = n - 1; i < n; j = i++) d = std::min(d, SegDist(x, y, p[j], p[i]));
    return d;
}

// 32-bit top-down canvas (BGRA in memory)
struct Canvas
{
    int w = 0, h = 0;
    DWORD* px = nullptr;
};

// Blend a shape into an opaque canvas with 4x4 supersampling.
template <class F>
static void FillAA(Canvas& c, float x0, float y0, float x1, float y1, RGBA col, F inside)
{
    int ix0 = std::max(0, (int)std::floor(x0)), iy0 = std::max(0, (int)std::floor(y0));
    int ix1 = std::min(c.w, (int)std::ceil(x1)), iy1 = std::min(c.h, (int)std::ceil(y1));
    for (int y = iy0; y < iy1; y++)
        for (int x = ix0; x < ix1; x++)
        {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    if (inside(x + (sx + 0.5f) / 4.f, y + (sy + 0.5f) / 4.f)) hits++;
            if (!hits) continue;
            float a = col.a / 255.f * hits / 16.f;
            DWORD& d = c.px[y * c.w + x];
            BYTE db = d & 0xFF, dg = (d >> 8) & 0xFF, dr = (d >> 16) & 0xFF;
            BYTE r = (BYTE)(col.r * a + dr * (1 - a) + 0.5f);
            BYTE g = (BYTE)(col.g * a + dg * (1 - a) + 0.5f);
            BYTE b = (BYTE)(col.b * a + db * (1 - a) + 0.5f);
            d = 0xFF000000 | (r << 16) | (g << 8) | b;
        }
}

static bool LightTaskbar()
{
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS && v == 1;
}

// iPhone style tray icon: rounded battery filled to the lowest device's level,
// green / yellow / red, with a bolt when that device is charging.
static HICON MakeBatteryIcon(int size, int lowest, bool charging, bool light)
{
    const float S = (float)size;
    const float stroke = S * 0.08f, bodyW = S * 0.875f, bodyH = S * 0.52f;
    const float tipW = S * 0.07f, tipH = S * 0.21f, tipGap = S * 0.02f;
    const float x0 = (S - (bodyW + tipGap + tipW)) / 2.f, y0 = (S - bodyH) / 2.f;
    const float base = light ? 0.f : 255.f;
    const float outA = (lowest < 0 ? 110 : 150) / 255.f;
    const float inset = stroke + S * 0.045f, iw = bodyW - 2 * inset, ih = bodyH - 2 * inset;
    const float fw = lowest > 0 ? std::max(ih * 0.6f, iw * std::min(100, lowest) / 100.f) : 0.f;
    RGBA lc = LevelColor(lowest);
    Pt bolt[6];
    BoltPoints(x0 + bodyW / 2.f - bodyH * 0.30f, y0 + bodyH * 0.02f, bodyH * 0.60f, bodyH * 0.96f, bolt);
    const bool showBolt = charging && lowest >= 0;
    const float cut = S * 0.03f;

    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    DWORD* px = (DWORD*)bits;

    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
        {
            float ar = 0, ag = 0, ab = 0, aa = 0;   // premultiplied accumulators
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                {
                    float fx = x + (sx + 0.5f) / 4.f, fy = y + (sy + 0.5f) / 4.f;
                    float r = 0, g = 0, b = 0, a = 0;
                    auto over = [&](float cr, float cg, float cb, float ca) {
                        r = cr * ca + r * (1 - ca); g = cg * ca + g * (1 - ca); b = cb * ca + b * (1 - ca); a = ca + a * (1 - ca);
                    };
                    float d = SdRoundRect(fx, fy, x0 + stroke / 2, y0 + stroke / 2, bodyW - stroke, bodyH - stroke, bodyH * 0.30f);
                    if (std::fabs(d) <= stroke / 2) over(base, base, base, outA);
                    if (SdRoundRect(fx, fy, x0 + bodyW + tipGap, (S - tipH) / 2.f, tipW, tipH, tipW / 2.f) <= 0) over(base, base, base, outA);
                    if (fw > 0 && SdRoundRect(fx, fy, x0 + inset, y0 + inset, fw, ih, ih * 0.28f) <= 0) over(lc.r, lc.g, lc.b, 1.f);
                    if (showBolt)
                    {
                        bool in = InPoly(bolt, 6, fx, fy);
                        if (in) { r = base; g = base; b = base; a = 1.f; }
                        else if (PolyEdgeDist(bolt, 6, fx, fy) <= cut) { r = g = b = a = 0; }   // transparent cut-out edge
                    }
                    ar += r * a; ag += g * a; ab += b * a; aa += a;
                }
            float A = aa / 16.f;
            DWORD out = 0;
            if (A > 0)
            {
                BYTE R = (BYTE)std::min(255.f, ar / aa + 0.5f), G = (BYTE)std::min(255.f, ag / aa + 0.5f), B = (BYTE)std::min(255.f, ab / aa + 0.5f);
                out = ((DWORD)(A * 255 + 0.5f) << 24) | (R << 16) | (G << 8) | B;
            }
            px[y * size + x] = out;
        }

    std::vector<BYTE> maskBits(((size + 15) / 16) * 2 * size, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, maskBits.data());
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

// ================================================================== app state
#define WM_TRAY (WM_APP + 1)
#define WM_RESULTS (WM_APP + 2)
enum { ID_REFRESH = 101, ID_STARTUP, ID_RENAME, ID_DIAG, ID_SHORTCUT, ID_EXIT, ID_FORGET };
static const int kOverlayHotkey = 1;
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kAppName = L"BatteryTray";

struct Known   // every device ever seen, kept in %APPDATA%\BatteryTray\devices.tsv
{
    std::wstring key, name;
    Kind kind = KOther;
    int pct = -1;
    FILETIME when = {};
    bool hidden = false;   // left out of the panel, the overlay and the tray icon
    std::wstring alias;    // name chosen in the Devices window, empty for the device's own name
};

struct RowHit { RECT rc; std::wstring key; };

static HINSTANCE g_inst;
static HWND g_host, g_popup, g_overlay, g_settings, g_menu;
static UINT g_taskbarCreated;
static NOTIFYICONDATAW g_nid;
static HICON g_icon;
static std::wstring g_iconState;
static std::map<std::wstring, Reading> g_cache;   // connected devices
static std::map<std::wstring, Known> g_known;
static std::set<std::wstring> g_warned;           // devices already warned about a low battery
static bool g_knownDirty = false;
static bool g_haveResults = false;
static std::vector<Reading> g_on, g_off;          // what the panel draws
static std::vector<RowHit> g_offHits;
static ULONGLONG g_lastHidden = 0;
static bool g_closeHover = false;
static float g_s = 1.f;
static HFONT g_fTitle, g_fName, g_fSmall, g_fPct, g_fGlyph, g_fGlyphSm;
static void ShowForgetMenu(const std::wstring& key, POINT screenPt);
static HANDLE g_wake;
static std::atomic<bool> g_quit(false);
static std::atomic<int> g_tick(0);

// overlay shortcut settings
static bool g_hkEnabled = true;
static UINT g_hkMods = MOD_CONTROL | MOD_ALT;
static UINT g_hkVk = 'V';

static int Px(float v) { return (int)std::lround(v * g_s); }
static void TrimMemory() { EmptyWorkingSet(GetCurrentProcess()); }
static ULONGLONG FtToU64(FILETIME f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }
static FILETIME NowFt() { FILETIME f; GetSystemTimeAsFileTime(&f); return f; }

// ================================================================== worker thread
static DWORD WINAPI Worker(LPVOID)
{
    while (!g_quit)
    {
        int tick = g_tick++;
        auto fresh = new std::vector<Reading>();
        bool btPolled = tick % 5 == 0;   // scanning every Windows device is the costliest check
        if (btPolled) BluetoothRead(*fresh, nullptr);
        auto hids = HidEnumerate(WantedVendor);
        DualSenseRead(hids, *fresh, nullptr);
        if (tick % 2 == 0)
        {
            RazerRead(hids, *fresh, nullptr);
            HeadsetRead(hids, *fresh, nullptr);
            YunziiRead(hids, *fresh, nullptr);
        }
        if (GetEnvironmentVariableW(L"BATTERYTRAY_DEMO", nullptr, 0))   // sample devices for testing the look
        {
            struct { const wchar_t* k; const wchar_t* n; int p; bool c, st; Kind kind; } demo[] = {
                { L"d1", L"DeathAdder V4 Pro", 79, false, false, KMouse }, { L"d2", L"YUNZII keyboard", 70, false, true, KKeyboard },
                { L"d3", L"DualSense", 5, true, false, KController }, { L"d5", L"BlackShark V2 Pro", 60, false, false, KHeadset } };
            wchar_t mode[4] = {};
            GetEnvironmentVariableW(L"BATTERYTRAY_DEMO", mode, 4);
            for (auto& d : demo)
            {
                Reading r; r.key = d.k; r.name = d.n; r.pct = d.p; r.charging = d.c; r.stale = d.st; r.kind = d.kind; r.ttl = 600000;
                if (mode[0] == L'2' && (r.kind == KKeyboard || r.kind == KController))   // levels that cannot be read live
                {
                    r.keepLast = true; r.stale = false; r.pct = -1;
                    r.charging = r.kind == KKeyboard;
                }
                fresh->push_back(r);
            }
        }
        if (!PostMessageW(g_host, WM_RESULTS, btPolled, (LPARAM)fresh)) delete fresh;
        WaitForSingleObject(g_wake, 60000);
    }
    return 0;
}

// ================================================================== startup with Windows
static bool StartupEnabled()
{
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kAppName, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

static void ToggleStartup()
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return;
    if (StartupEnabled()) RegDeleteValueW(k, kAppName);
    else
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(k, kAppName, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    }
    RegCloseKey(k);
}

// ================================================================== known devices (last-seen list)
static std::wstring KnownFile() { return ConfigFolder() + L"\\devices.tsv"; }
static const ULONGLONG kForgetAfter = 30ULL * 24 * 3600 * 10000000ULL;   // 30 days in FILETIME units

// Keys from before 1.6 named the receiver or cable instead of the device, so a mouse on its cable was listed twice.
// Returns the current key, or an empty string for an entry that cannot be carried over.
static std::wstring MigrateKey(const std::wstring& key, const std::wstring& name)
{
    if (key.rfind(L"razer:", 0) == 0 && key.size() == 10 && key.find_first_not_of(L"0123456789ABCDEFabcdef", 6) == std::wstring::npos)
        return L"razer:" + Lower(name);
    if (key.rfind(L"yunzii-kb:", 0) == 0) return L"yunzii-kb";
    if (key.rfind(L"yunzii-mouse:", 0) == 0) return L"yunzii-mouse";
    if (key.rfind(L"ds:\\\\", 0) == 0) return L"";   // DualSense by device path: it comes back keyed by its address
    return key;
}

static void LoadKnown()
{
    HANDLE h = CreateFileW(KnownFile().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    std::string data;
    char buf[4096];
    DWORD n;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) data.append(buf, n);
    CloseHandle(h);
    std::wstring w = FromUtf8(data);
    size_t pos = 0;
    while (pos < w.size())
    {
        size_t e = w.find(L'\n', pos);
        std::wstring line = w.substr(pos, e == std::wstring::npos ? std::wstring::npos : e - pos);
        pos = e == std::wstring::npos ? w.size() : e + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        std::vector<std::wstring> f;
        size_t a = 0;
        for (;;) { size_t t = line.find(L'\t', a); f.push_back(line.substr(a, t == std::wstring::npos ? std::wstring::npos : t - a)); if (t == std::wstring::npos) break; a = t + 1; }
        if (f.size() < 5 || f[0].empty()) continue;
        Known k;
        k.key = MigrateKey(f[0], f[1]);
        if (k.key.empty()) { g_knownDirty = true; continue; }
        if (k.key != f[0]) g_knownDirty = true;
        k.name = f[1];
        k.kind = (Kind)std::max(0, std::min((int)KOther, _wtoi(f[2].c_str())));
        k.pct = _wtoi(f[3].c_str());
        ULONGLONG t = _wcstoui64(f[4].c_str(), nullptr, 10);
        k.when.dwLowDateTime = (DWORD)t;
        k.when.dwHighDateTime = (DWORD)(t >> 32);
        if (f.size() >= 7) { k.hidden = f[5] == L"1"; k.alias = f[6]; }
        auto old = g_known.find(k.key);
        if (old != g_known.end())   // two old entries for the same device: keep the newer one
        {
            if (FtToU64(old->second.when) >= t) continue;
            if (k.alias.empty()) k.alias = old->second.alias;
            k.hidden = k.hidden || old->second.hidden;
        }
        g_known[k.key] = k;
    }
}

static void SaveKnown()
{
    ULONGLONG now = FtToU64(NowFt());
    std::wstring s;
    for (auto& kv : g_known)
    {
        const Known& k = kv.second;
        if (now - FtToU64(k.when) > kForgetAfter) continue;
        s += k.key + L"\t" + k.name + L"\t" + std::to_wstring((int)k.kind) + L"\t" + std::to_wstring(k.pct) + L"\t" + std::to_wstring(FtToU64(k.when)) +
             L"\t" + (k.hidden ? L"1" : L"0") + L"\t" + k.alias + L"\r\n";
    }
    WriteFileUtf8(KnownFile(), s, false);
    g_knownDirty = false;
}

// "just now", "5 min ago", "3 h ago", "2 d ago"
static std::wstring Ago(FILETIME when)
{
    ULONGLONG now = FtToU64(NowFt()), t = FtToU64(when);
    ULONGLONG sec = now > t ? (now - t) / 10000000ULL : 0;
    if (sec < 60) return L"just now";
    if (sec < 3600) return std::to_wstring(sec / 60) + L" min ago";
    if (sec < 86400) return std::to_wstring(sec / 3600) + L" h ago";
    return std::to_wstring(sec / 86400) + L" d ago";
}

// The name a device shows by default. Numbering for devices that share a name ("DualSense 1", "DualSense 2") is
// worked out over every known device, so a name never changes when one of them disconnects.
static std::map<std::wstring, std::wstring> DefaultNames()
{
    std::map<std::wstring, std::wstring> out;
    std::map<std::wstring, int> counts, idx;
    for (auto& kv : g_known) counts[kv.second.name]++;
    for (auto& kv : g_known)
    {
        std::wstring base = kv.second.name;
        if (counts[base] > 1) base += L" " + std::to_wstring(++idx[base]);
        out[kv.first] = base;
    }
    return out;
}

static std::wstring ShownName(const Known& k, const std::map<std::wstring, std::wstring>& defaults)
{
    if (!k.alias.empty()) return k.alias;
    auto it = defaults.find(k.key);
    return it != defaults.end() ? it->second : k.name;
}

// Builds the connected and not connected lists with the names to show, leaving hidden devices out.
static void BuildLists(std::vector<Reading>& on, std::vector<Reading>& off)
{
    on.clear();
    off.clear();
    ULONGLONG now = FtToU64(NowFt());
    auto defaults = DefaultNames();
    for (auto& kv : g_known)
    {
        const Known& k = kv.second;
        if (k.hidden) continue;
        std::wstring shown = ShownName(k, defaults);
        auto it = g_cache.find(k.key);
        Reading r;
        if (it != g_cache.end()) r = it->second;
        else
        {
            if (now - FtToU64(k.when) > kForgetAfter) continue;
            r.key = k.key;
            r.pct = k.pct;
            r.kind = k.kind;
            r.seenFt = k.when;
        }
        r.name = shown;
        if (r.kind == KOther) r.kind = GuessKind(shown);
        (it != g_cache.end() ? on : off).push_back(r);
    }
    std::sort(on.begin(), on.end(), [](const Reading& a, const Reading& b) {
        if (a.kind != b.kind) return a.kind < b.kind;
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    std::sort(off.begin(), off.end(), [](const Reading& a, const Reading& b) { return FtToU64(a.seenFt) > FtToU64(b.seenFt); });
}

// ================================================================== overlay shortcut settings
static std::wstring SettingsFile() { return ConfigFolder() + L"\\settings.ini"; }

static void LoadSettings()
{
    std::wstring f = SettingsFile();
    g_hkEnabled = GetPrivateProfileIntW(L"Overlay", L"Enabled", 1, f.c_str()) != 0;
    g_hkMods = GetPrivateProfileIntW(L"Overlay", L"Modifiers", MOD_CONTROL | MOD_ALT, f.c_str());
    g_hkVk = GetPrivateProfileIntW(L"Overlay", L"Key", 'V', f.c_str());
}

static void SaveSettings()
{
    std::wstring f = SettingsFile();
    WritePrivateProfileStringW(L"Overlay", L"Enabled", g_hkEnabled ? L"1" : L"0", f.c_str());
    WritePrivateProfileStringW(L"Overlay", L"Modifiers", std::to_wstring(g_hkMods).c_str(), f.c_str());
    WritePrivateProfileStringW(L"Overlay", L"Key", std::to_wstring(g_hkVk).c_str(), f.c_str());
}

static std::wstring ShortcutText(UINT mods, UINT vk)
{
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl+";
    if (mods & MOD_ALT) s += L"Alt+";
    if (mods & MOD_SHIFT) s += L"Shift+";
    if (mods & MOD_WIN) s += L"Win+";
    wchar_t name[64] = {};
    LONG sc = (LONG)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16;
    if (vk >= VK_PRIOR && vk <= VK_HELP) sc |= 1 << 24;   // extended keys (arrows, Home, Insert, ...)
    if (!GetKeyNameTextW(sc, name, 64)) swprintf(name, 64, L"Key %u", vk);
    return s + name;
}

static bool RegisterOverlayHotkey()
{
    UnregisterHotKey(g_host, kOverlayHotkey);
    if (!g_hkEnabled) return true;
    return RegisterHotKey(g_host, kOverlayHotkey, g_hkMods | MOD_NOREPEAT, g_hkVk) != 0;
}

// ================================================================== drawing the panel and the overlay
static const wchar_t* Glyph(Kind k)
{
    switch (k)
    {
    case KMouse: return L"\xE962";
    case KKeyboard: return L"\xE765";
    case KController: return L"\xE7FC";
    case KHeadset: return L"\xE7F6";
    default: return L"\xE772";
    }
}

static HFONT MakeFont(const wchar_t* face, float pt, int weight)
{
    HDC dc = GetDC(nullptr);
    int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    return CreateFontW(-(int)std::lround(pt * dpi / 72.0), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

static HFONT MakeGlyphFont(float pt = 13.f)
{
    HDC dc = GetDC(nullptr);
    for (const wchar_t* face : { L"Segoe Fluent Icons", L"Segoe MDL2 Assets" })
    {
        HFONT f = MakeFont(face, pt, FW_NORMAL);
        HGDIOBJ old = SelectObject(dc, f);
        wchar_t got[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, old);
        if (_wcsicmp(got, face) == 0) { ReleaseDC(nullptr, dc); return f; }
        DeleteObject(f);
    }
    ReleaseDC(nullptr, dc);
    return MakeFont(L"Segoe UI Symbol", pt, FW_NORMAL);
}

// Layout (in 96 dpi units): header 52, a connected row 50, the "Not connected" label 30, a not connected row 34.
static SIZE PanelSize(size_t on, size_t off, bool overlay)
{
    int h = overlay ? Px(12) : Px(52);
    h += (int)std::max<size_t>(1, on) * Px(50);
    if (!overlay && off) h += Px(30) + (int)off * Px(34);
    return { overlay ? Px(290) : Px(300), h + Px(overlay ? 4 : 14) };
}

static RECT CloseRect(int w)
{
    int d = Px(26);
    return { w - Px(10) - d, Px(10), w - Px(10), Px(10) + d };
}

static void PaintPanel(HDC target, int w, int h, const std::vector<Reading>& on, const std::vector<Reading>& off, bool overlay)
{
    const COLORREF fg = RGB(240, 240, 240), dim = RGB(160, 160, 160), faint = RGB(115, 115, 115);
    const RGBA bg = overlay ? RGBA{ 26, 26, 26, 255 } : RGBA{ 32, 32, 32, 255 }, track = { 60, 60, 60, 255 };

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(target);
    HBITMAP bmp = CreateDIBSection(target, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    Canvas c{ w, h, (DWORD*)bits };
    for (int i = 0; i < w * h; i++) c.px[i] = 0xFF000000 | (bg.r << 16) | (bg.g << 8) | bg.b;

    // ---- text (GDI, ClearType on the opaque background)
    SetBkMode(mem, TRANSPARENT);
    if (!overlay)
    {
        SelectObject(mem, g_fTitle);
        SetTextColor(mem, fg);
        TextOutW(mem, Px(17), Px(15), L"Battery", 7);
    }
    float y = (float)(overlay ? Px(6) : Px(52));
    if (on.empty())
    {
        const wchar_t* msg = g_haveResults ? L"No devices connected" : L"Looking for devices...";
        SelectObject(mem, g_fName);
        SetTextColor(mem, dim);
        TextOutW(mem, Px(17), (int)y + Px(15), msg, (int)wcslen(msg));
    }
    const int textX = Px(50), right = w - Px(16);
    std::vector<float> rowY;
    for (const Reading& r : on)
    {
        rowY.push_back(y);
        SelectObject(mem, g_fGlyph);
        SetTextColor(mem, dim);
        TextOutW(mem, Px(15), (int)y + Px(10), Glyph(r.kind), 1);

        // a level that is not live: "Charging" on a cable that does not report it, otherwise "Last 15%"
        std::wstring pct = r.guess ? (r.charging ? std::wstring(L"Charging") : r.pct < 0 ? std::wstring(L"--") : L"Last " + std::to_wstring(r.pct) + L"%")
                                   : r.pct < 0 ? std::wstring(L"--") : std::to_wstring(r.pct) + L"%";
        SelectObject(mem, r.guess ? g_fSmall : g_fPct);
        SetTextColor(mem, r.stale || r.guess || r.pct < 0 ? dim : fg);
        SIZE psz; GetTextExtentPoint32W(mem, pct.c_str(), (int)pct.size(), &psz);
        TextOutW(mem, right - psz.cx, (int)y + Px(r.guess ? 9 : 7), pct.c_str(), (int)pct.size());

        SelectObject(mem, g_fName);
        SetTextColor(mem, fg);
        RECT nr = { textX + Px(2), (int)y + Px(7), right - psz.cx - Px(6), (int)y + Px(28) };
        DrawTextW(mem, r.name.c_str(), (int)r.name.size(), &nr, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | DT_LEFT | DT_TOP);
        y += Px(50);
    }

    // ---- not connected: grey rows with the last level and when the device was seen
    if (!overlay) g_offHits.clear();
    if (!overlay && !off.empty())
    {
        SelectObject(mem, g_fSmall);
        SetTextColor(mem, faint);
        TextOutW(mem, Px(17), (int)y + Px(9), L"Not connected", 13);
        y += Px(30);
        for (const Reading& r : off)
        {
            g_offHits.push_back({ { 0, (int)y, w, (int)y + Px(34) }, r.key });
            SelectObject(mem, g_fGlyph);
            SetTextColor(mem, faint);
            TextOutW(mem, Px(15), (int)y + Px(5), Glyph(r.kind), 1);

            std::wstring meta = (r.pct < 0 ? std::wstring(L"--") : std::to_wstring(r.pct) + L"%") + L" \x00B7 " + Ago(r.seenFt);
            SelectObject(mem, g_fSmall);
            SIZE msz; GetTextExtentPoint32W(mem, meta.c_str(), (int)meta.size(), &msz);
            TextOutW(mem, right - msz.cx, (int)y + Px(9), meta.c_str(), (int)meta.size());

            SelectObject(mem, g_fName);
            SetTextColor(mem, dim);
            RECT nr = { textX + Px(2), (int)y + Px(7), right - msz.cx - Px(8), (int)y + Px(28) };
            DrawTextW(mem, r.name.c_str(), (int)r.name.size(), &nr, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | DT_LEFT | DT_TOP);
            y += Px(34);
        }
    }
    GdiFlush();

    // ---- shapes (anti-aliased, drawn straight into the pixels)
    if (!overlay)
    {
        RECT cr = CloseRect(w);
        float ccx = (cr.left + cr.right) / 2.f, ccy = (cr.top + cr.bottom) / 2.f, arm = (float)Px(4.5f), th = std::max(1.4f, 1.6f * g_s) / 2.f;
        RGBA xc = g_closeHover ? RGBA{ 255, 255, 255, 255 } : RGBA{ 160, 160, 160, 255 };
        Pt a1 = { ccx - arm, ccy - arm }, b1 = { ccx + arm, ccy + arm }, a2 = { ccx - arm, ccy + arm }, b2 = { ccx + arm, ccy - arm };
        FillAA(c, ccx - arm - 2, ccy - arm - 2, ccx + arm + 2, ccy + arm + 2, xc, [&](float px, float py) {
            return SegDist(px, py, a1, b1) <= th || SegDist(px, py, a2, b2) <= th;
        });
    }

    for (size_t i = 0; i < on.size(); i++)
    {
        const Reading& r = on[i];
        float ry = rowY[i];
        if (r.charging || r.stale)
        {
            // small badge at the bottom right of the device icon: green bolt while charging, grey moon while asleep
            float cx = (float)Px(36), cy = ry + Px(32), rad = (float)Px(7);
            FillAA(c, cx - rad, cy - rad, cx + rad, cy + rad, bg, [&](float px, float py) {
                return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= rad * rad;
            });
            if (r.charging)
            {
                Pt bolt[6];
                BoltPoints(cx - Px(4), cy - Px(5.5f), (float)Px(8), (float)Px(11), bolt);
                FillAA(c, cx - rad, cy - rad, cx + rad, cy + rad, LevelColor(100), [&](float px, float py) { return InPoly(bolt, 6, px, py); });
            }
            else
            {
                // crescent: a disc with a second, offset disc cut out of its upper right
                float mr = (float)Px(5.f), ox = cx + Px(2.4f), oy = cy - Px(2.f), cr2 = mr * 0.82f;
                FillAA(c, cx - rad, cy - rad, cx + rad, cy + rad, LevelColor(-1), [&](float px, float py) {
                    bool inMoon = (px - cx) * (px - cx) + (py - cy) * (py - cy) <= mr * mr;
                    bool inCut = (px - ox) * (px - ox) + (py - oy) * (py - oy) <= cr2 * cr2;
                    return inMoon && !inCut;
                });
            }
        }
        float bx = (float)(textX + Px(2)), by = ry + Px(31), bw = (float)(right - textX - Px(2)), bh = (float)Px(6), br = (float)Px(3);
        FillAA(c, bx, by, bx + bw, by + bh, track, [&](float px, float py) { return SdRoundRect(px, py, bx, by, bw, bh, br) <= 0; });
        if (r.pct > 0)
        {
            float fw = std::max(bh, bw * r.pct / 100.f);
            FillAA(c, bx, by, bx + fw, by + bh, LevelColor(r.stale || r.guess ? -1 : r.pct), [&](float px, float py) { return SdRoundRect(px, py, bx, by, fw, bh, br) <= 0; });
        }
    }

    BitBlt(target, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

// ================================================================== popup panel
static void HidePopup()
{
    if (!IsWindowVisible(g_popup)) return;
    ShowWindow(g_popup, SW_HIDE);
    g_closeHover = false;
    g_lastHidden = GetTickCount64();
    TrimMemory();
}

// Resize the visible panel to its rows, keeping its bottom edge in place.
static void RefreshPopup()
{
    if (!IsWindowVisible(g_popup)) return;
    BuildLists(g_on, g_off);
    RECT wr; GetWindowRect(g_popup, &wr);
    SIZE sz = PanelSize(g_on.size(), g_off.size(), false);
    if (wr.bottom - wr.top != sz.cy)
        SetWindowPos(g_popup, nullptr, wr.left, wr.bottom - sz.cy, sz.cx, sz.cy, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g_popup, nullptr, FALSE);
}

static LRESULT CALLBACK PopupProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        PaintPanel(dc, rc.right, rc.bottom, g_on, g_off, false);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && (HWND)lp != g_menu) HidePopup();   // the Forget menu keeps it open
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) HidePopup();
        return 0;
    case WM_MOUSEMOVE:
    {
        RECT rc; GetClientRect(hwnd, &rc);
        RECT cr = CloseRect(rc.right);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        bool h = PtInRect(&cr, p) != 0;
        if (h != g_closeHover) { g_closeHover = h; InvalidateRect(hwnd, &cr, FALSE); }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_closeHover) { g_closeHover = false; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, g_closeHover ? IDC_HAND : IDC_ARROW));
        return TRUE;
    case WM_LBUTTONUP:
    {
        RECT rc; GetClientRect(hwnd, &rc);
        RECT cr = CloseRect(rc.right);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (PtInRect(&cr, p)) HidePopup();
        return 0;
    }
    case WM_RBUTTONUP:
    {
        // right click a not connected device to forget it
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        for (const RowHit& hit : g_offHits)
        {
            if (!PtInRect(&hit.rc, p)) continue;
            POINT sp = p;
            ClientToScreen(hwnd, &sp);
            ShowForgetMenu(hit.key, sp);
            break;
        }
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Where the tray icon is. If it sits in the "show hidden icons" flyout, return the whole flyout
// so the panel opens above it instead of covering it.
static RECT TrayAnchor()
{
    RECT icon = {};
    NOTIFYICONIDENTIFIER id = { sizeof(id) };
    id.hWnd = g_host;
    id.uID = 1;
    if (FAILED(Shell_NotifyIconGetRect(&id, &icon)) || icon.right <= icon.left)
    {
        POINT c; GetCursorPos(&c);
        icon = { c.x - 8, c.y - 8, c.x + 8, c.y + 8 };
    }
    POINT mid = { (icon.left + icon.right) / 2, (icon.top + icon.bottom) / 2 };
    for (const wchar_t* cls : { L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow" })
    {
        HWND h = FindWindowW(cls, nullptr);
        RECT f;
        if (h && IsWindowVisible(h) && GetWindowRect(h, &f) && PtInRect(&f, mid)) return f;
    }
    return icon;
}

static void PlacePopup(const RECT& anchor, SIZE sz)
{
    POINT mid = { (anchor.left + anchor.right) / 2, (anchor.top + anchor.bottom) / 2 };
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(mid, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork, b = mi.rcMonitor;
    int gap = Px(10), x, y;
    if (wa.bottom < b.bottom)        // taskbar at the bottom (normal)
    {
        x = mid.x - sz.cx / 2;
        y = anchor.top - sz.cy - gap;
        if (y < wa.top + gap) { y = wa.bottom - sz.cy - gap; x = anchor.left - sz.cx - gap; }
    }
    else if (wa.top > b.top)         // taskbar at the top
    {
        x = mid.x - sz.cx / 2;
        y = anchor.bottom + gap;
        if (y + sz.cy > wa.bottom - gap) { y = wa.top + gap; x = anchor.left - sz.cx - gap; }
    }
    else if (wa.left > b.left) { x = anchor.right + gap; y = mid.y - sz.cy / 2; }   // taskbar on the left
    else { x = anchor.left - sz.cx - gap; y = mid.y - sz.cy / 2; }                   // taskbar on the right
    x = std::max<int>(wa.left + gap, std::min<int>(x, wa.right - sz.cx - gap));
    y = std::max<int>(wa.top + gap, std::min<int>(y, wa.bottom - sz.cy - gap));
    SetWindowPos(g_popup, HWND_TOPMOST, x, y, sz.cx, sz.cy, SWP_SHOWWINDOW);
}

static void TogglePopup()
{
    if (IsWindowVisible(g_popup)) { HidePopup(); return; }
    if (GetTickCount64() - g_lastHidden < 300) return;   // the click that just closed it
    BuildLists(g_on, g_off);
    PlacePopup(TrayAnchor(), PanelSize(g_on.size(), g_off.size(), false));
    SetForegroundWindow(g_popup);
    InvalidateRect(g_popup, nullptr, FALSE);
}

// ================================================================== overlay (shortcut, 5 seconds, click-through)
static std::vector<Reading> g_overlayRows;

static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        static const std::vector<Reading> none;
        PaintPanel(dc, rc.right, rc.bottom, g_overlayRows, none, true);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        KillTimer(hwnd, 1);
        ShowWindow(hwnd, SW_HIDE);
        g_overlayRows.clear();
        g_overlayRows.shrink_to_fit();
        TrimMemory();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ToggleOverlay()
{
    if (IsWindowVisible(g_overlay)) { SendMessageW(g_overlay, WM_TIMER, 1, 0); return; }
    std::vector<Reading> off;
    BuildLists(g_overlayRows, off);
    SIZE sz = PanelSize(g_overlayRows.size(), 0, true);
    // top right of the screen you are working on (the one with the active window)
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY), &mi);
    int x = mi.rcWork.right - sz.cx - Px(24), y = mi.rcWork.top + Px(24);
    SetWindowRgn(g_overlay, CreateRoundRectRgn(0, 0, sz.cx + 1, sz.cy + 1, Px(16), Px(16)), FALSE);
    SetWindowPos(g_overlay, HWND_TOPMOST, x, y, sz.cx, sz.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_overlay, nullptr, FALSE);
    SetTimer(g_overlay, 1, 5000, nullptr);
}

// ================================================================== settings window (overlay shortcut)
// Drawn the same way as the panel: dark, rounded, the same fonts, colors and close X.
struct SettingsUi
{
    bool enabled = true;       // the toggle
    UINT mods = 0, vk = 0;     // the shortcut being edited
    bool capturing = false;    // the field is listening for keys
    UINT liveMods = 0;         // modifiers held down while capturing
    std::wstring message;      // hint or error under the field
    bool error = false;
    int hover = 0;             // which control the mouse is over
    bool tip = false;          // tooltip for the pencil / stop icon is showing
};
static SettingsUi g_su;
enum { SU_NONE, SU_CLOSE, SU_TOGGLE, SU_FIELD, SU_ICON, SU_SAVE, SU_CANCEL };

static SIZE SettingsSize() { return { Px(360), Px(266) }; }

static RECT SuRect(int which, int w)
{
    switch (which)
    {
    case SU_CLOSE: return CloseRect(w);
    case SU_TOGGLE: return { w - Px(20) - Px(42), Px(104), w - Px(20), Px(104) + Px(24) };
    case SU_FIELD: return { Px(20), Px(140), w - Px(20), Px(176) };
    case SU_ICON: return { w - Px(20) - Px(36), Px(140), w - Px(20), Px(176) };   // pencil, or stop while recording
    case SU_SAVE: return { w - Px(20) - Px(184), Px(214), w - Px(20) - Px(96), Px(246) };
    case SU_CANCEL: return { w - Px(20) - Px(88), Px(214), w - Px(20), Px(246) };
    }
    return {};
}

static UINT HeldModifiers()
{
    UINT m = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= MOD_ALT;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= MOD_SHIFT;
    return m;
}

static std::wstring Spaced(std::wstring s)   // "Ctrl+Alt+V" -> "Ctrl + Alt + V"
{
    std::wstring o;
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == L'+' && i + 1 < s.size()) o += L" + ";
        else o += s[i];
    }
    return o;
}

static void SuSetMessage(const std::wstring& m, bool error) { g_su.message = m; g_su.error = error; }

static void PaintSettings(HDC target, int w, int h)
{
    const COLORREF fg = RGB(240, 240, 240), dim = RGB(160, 160, 160), faint = RGB(110, 110, 110);
    const RGBA bg = { 32, 32, 32, 255 };

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(target);
    HBITMAP bmp = CreateDIBSection(target, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    Canvas c{ w, h, (DWORD*)bits };
    for (int i = 0; i < w * h; i++) c.px[i] = 0xFF000000 | (bg.r << 16) | (bg.g << 8) | bg.b;

    auto box = [&](RECT r, float rad, RGBA col) {
        float x = (float)r.left, y = (float)r.top, bw = (float)(r.right - r.left), bh = (float)(r.bottom - r.top);
        FillAA(c, x, y, x + bw, y + bh, col, [&](float px, float py) { return SdRoundRect(px, py, x, y, bw, bh, rad) <= 0; });
    };
    auto ring = [&](RECT r, float rad, float t, RGBA col) {
        float x = (float)r.left, y = (float)r.top, bw = (float)(r.right - r.left), bh = (float)(r.bottom - r.top);
        FillAA(c, x - 1, y - 1, x + bw + 1, y + bh + 1, col, [&](float px, float py) {
            float d = SdRoundRect(px, py, x, y, bw, bh, rad);
            return d <= 0 && d > -t;
        });
    };

    // tooltip for the icon at the end of the field (measured now, drawn below the icon)
    const wchar_t* tipText = g_su.capturing ? L"Stop recording (Esc)" : L"Change shortcut";
    RECT tipRc = {};
    if (g_su.tip && g_su.enabled)
    {
        HGDIOBJ of = SelectObject(mem, g_fSmall);
        SIZE ts; GetTextExtentPoint32W(mem, tipText, (int)wcslen(tipText), &ts);
        SelectObject(mem, of);
        RECT ic = SuRect(SU_ICON, w);
        tipRc = { ic.right - ts.cx - Px(16), ic.bottom + Px(6), ic.right, ic.bottom + Px(6) + ts.cy + Px(10) };
    }

    // ---- shapes first (text goes on top)
    RECT field = SuRect(SU_FIELD, w), save = SuRect(SU_SAVE, w), cancel = SuRect(SU_CANCEL, w), tog = SuRect(SU_TOGGLE, w);
    box(field, (float)Px(8), g_su.enabled ? RGBA{ 44, 44, 44, 255 } : RGBA{ 38, 38, 38, 255 });
    if (g_su.capturing) ring(field, (float)Px(8), std::max(1.5f, 1.5f * g_s), RGBA{ 48, 209, 88, 255 });
    else if (g_su.hover == SU_FIELD && g_su.enabled) ring(field, (float)Px(8), std::max(1.f, g_s), RGBA{ 90, 90, 90, 255 });

    box(save, (float)Px(8), g_su.hover == SU_SAVE ? RGBA{ 255, 255, 255, 255 } : RGBA{ 235, 235, 235, 255 });
    box(cancel, (float)Px(8), g_su.hover == SU_CANCEL ? RGBA{ 72, 72, 72, 255 } : RGBA{ 56, 56, 56, 255 });

    // iOS style toggle
    {
        float x = (float)tog.left, y = (float)tog.top, tw = (float)(tog.right - tog.left), th = (float)(tog.bottom - tog.top);
        box(tog, th / 2, g_su.enabled ? LevelColor(100) : RGBA{ 72, 72, 72, 255 });
        float r = th / 2 - Px(2.5f), cx = g_su.enabled ? x + tw - th / 2 : x + th / 2, cy = y + th / 2;
        FillAA(c, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, RGBA{ 255, 255, 255, 255 },
               [&](float px, float py) { return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= r * r; });
    }

    if (tipRc.right > tipRc.left) box(tipRc, (float)Px(6), RGBA{ 58, 58, 58, 255 });

    // close X, same as the panel
    {
        RECT cr = CloseRect(w);
        float ccx = (cr.left + cr.right) / 2.f, ccy = (cr.top + cr.bottom) / 2.f, arm = (float)Px(4.5f), t = std::max(1.4f, 1.6f * g_s) / 2.f;
        RGBA xc = g_su.hover == SU_CLOSE ? RGBA{ 255, 255, 255, 255 } : RGBA{ 160, 160, 160, 255 };
        Pt a1 = { ccx - arm, ccy - arm }, b1 = { ccx + arm, ccy + arm }, a2 = { ccx - arm, ccy + arm }, b2 = { ccx + arm, ccy - arm };
        FillAA(c, ccx - arm - 2, ccy - arm - 2, ccx + arm + 2, ccy + arm + 2, xc, [&](float px, float py) {
            return SegDist(px, py, a1, b1) <= t || SegDist(px, py, a2, b2) <= t;
        });
    }
    GdiFlush();

    // ---- text
    SetBkMode(mem, TRANSPARENT);
    SelectObject(mem, g_fTitle);
    SetTextColor(mem, fg);
    TextOutW(mem, Px(20), Px(16), L"Overlay shortcut", 16);

    SelectObject(mem, g_fName);
    SetTextColor(mem, dim);
    RECT desc = { Px(20), Px(52), w - Px(20), Px(92) };
    const wchar_t* d = L"Show your battery levels on screen for 5 seconds, even over a game.";
    DrawTextW(mem, d, (int)wcslen(d), &desc, DT_WORDBREAK | DT_NOPREFIX);

    SetTextColor(mem, fg);
    RECT lbl = { Px(20), tog.top, tog.left - Px(8), tog.bottom };
    DrawTextW(mem, L"Keyboard shortcut", -1, &lbl, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    std::wstring shown;
    COLORREF shownColor = g_su.enabled ? fg : faint;
    if (g_su.capturing)
    {
        if (g_su.liveMods)
        {
            for (const wchar_t* part : { (g_su.liveMods & MOD_CONTROL) ? L"Ctrl + " : L"", (g_su.liveMods & MOD_ALT) ? L"Alt + " : L"",
                                         (g_su.liveMods & MOD_SHIFT) ? L"Shift + " : L"" })
                shown += part;
            shown += L"...";
        }
        else { shown = L"Press the keys you want..."; shownColor = dim; }
    }
    else shown = g_su.vk ? Spaced(ShortcutText(g_su.mods, g_su.vk)) : L"Not set";
    SelectObject(mem, g_fPct);
    SetTextColor(mem, shownColor);
    RECT ic = SuRect(SU_ICON, w);
    RECT fr = { field.left + Px(14), field.top, ic.left, field.bottom };
    DrawTextW(mem, shown.c_str(), (int)shown.size(), &fr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    // pencil at the end of the field, a red X while recording
    {
        bool hot = g_su.hover == SU_ICON;
        COLORREF col = !g_su.enabled ? faint
                     : g_su.capturing ? (hot ? RGB(255, 120, 112) : RGB(255, 69, 58))
                     : (hot ? RGB(255, 255, 255) : dim);
        SelectObject(mem, g_fGlyph);
        SetTextColor(mem, col);
        DrawTextW(mem, g_su.capturing ? L"\xE711" : L"\xE70F", 1, &ic, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    }

    if (!g_su.message.empty())   // only errors show here
    {
        SelectObject(mem, g_fSmall);
        SetTextColor(mem, RGB(255, 105, 97));
        RECT mr = { Px(20), Px(182), w - Px(20), Px(204) };
        DrawTextW(mem, g_su.message.c_str(), (int)g_su.message.size(), &mr, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    if (tipRc.right > tipRc.left)
    {
        SelectObject(mem, g_fSmall);
        SetTextColor(mem, fg);
        DrawTextW(mem, tipText, -1, &tipRc, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    }

    SelectObject(mem, g_fName);
    SetTextColor(mem, RGB(20, 20, 20));
    DrawTextW(mem, L"Save", -1, &save, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    SetTextColor(mem, fg);
    DrawTextW(mem, L"Cancel", -1, &cancel, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

    BitBlt(target, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void SuSave(HWND hwnd)
{
    if (g_su.enabled && (!g_su.vk || !g_su.mods)) { SuSetMessage(L"Pick a shortcut that includes Ctrl, Alt or Shift.", true); InvalidateRect(hwnd, nullptr, FALSE); return; }
    bool oldEnabled = g_hkEnabled;
    UINT oldMods = g_hkMods, oldVk = g_hkVk;
    g_hkEnabled = g_su.enabled;
    if (g_su.enabled) { g_hkMods = g_su.mods; g_hkVk = g_su.vk; }
    if (!RegisterOverlayHotkey())
    {
        SuSetMessage(L"Another app already uses " + ShortcutText(g_hkMods, g_hkVk) + L". Pick a different one.", true);
        g_hkEnabled = oldEnabled; g_hkMods = oldMods; g_hkVk = oldVk;
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    SaveSettings();
    DestroyWindow(hwnd);
}

static int SuHit(HWND hwnd, POINT p)
{
    RECT rc; GetClientRect(hwnd, &rc);
    for (int which : { SU_CLOSE, SU_TOGGLE, SU_ICON, SU_FIELD, SU_SAVE, SU_CANCEL })
    {
        RECT r = SuRect(which, rc.right);
        if (which == SU_TOGGLE) r.left = Px(20);   // the label toggles too
        if (PtInRect(&r, p)) return which;
    }
    return SU_NONE;
}

static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE:
        UnregisterHotKey(g_host, kOverlayHotkey);   // so pressing the current shortcut here does not open the overlay
        return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        PaintSettings(dc, rc.right, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST:
    {
        // drag the window by its header
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        RECT rc; GetClientRect(hwnd, &rc);
        RECT cr = CloseRect(rc.right);
        if (p.y < Px(46) && !PtInRect(&cr, p)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int h = SuHit(hwnd, p);
        if ((h == SU_FIELD || h == SU_ICON) && !g_su.enabled) h = SU_NONE;
        if (h != g_su.hover)
        {
            g_su.hover = h;
            g_su.tip = false;
            KillTimer(hwnd, 1);
            if (h == SU_ICON) SetTimer(hwnd, 1, 450, nullptr);   // tooltip after a short hover, like Windows does
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        KillTimer(hwnd, 1);
        if (g_su.hover || g_su.tip) { g_su.hover = SU_NONE; g_su.tip = false; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_TIMER:
        KillTimer(hwnd, 1);
        if (g_su.hover == SU_ICON) { g_su.tip = true; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT)
        {
            SetCursor(LoadCursorW(nullptr, g_su.hover != SU_NONE ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int h = SuHit(hwnd, p);
        bool wasCapturing = g_su.capturing;
        g_su.capturing = false;
        g_su.liveMods = 0;
        switch (h)
        {
        case SU_CLOSE: case SU_CANCEL: DestroyWindow(hwnd); return 0;
        case SU_SAVE: SuSave(hwnd); return 0;
        case SU_TOGGLE:
            g_su.enabled = !g_su.enabled;
            SuSetMessage(L"", false);
            break;
        case SU_ICON:   // pencil starts recording, the red X stops it
        case SU_FIELD:
            if (g_su.enabled && !wasCapturing) g_su.capturing = true;
            SuSetMessage(L"", false);
            break;
        default:
            if (wasCapturing) SuSetMessage(L"", false);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    {
        UINT vk = (UINT)wp;
        if (!g_su.capturing)
        {
            if (vk == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
            if (vk == VK_RETURN) { SuSave(hwnd); return 0; }
            break;   // Alt+F4 and friends keep working
        }
        if (vk == VK_ESCAPE && !HeldModifiers()) { g_su.capturing = false; g_su.liveMods = 0; SuSetMessage(L"", false); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        bool modifierKey = vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN ||
                           vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LSHIFT || vk == VK_RSHIFT;
        g_su.liveMods = HeldModifiers();
        if (!modifierKey)
        {
            if (!g_su.liveMods) SuSetMessage(L"Include Ctrl, Alt or Shift, for example Ctrl+Alt+" + ShortcutText(0, vk) + L".", true);
            else
            {
                g_su.mods = g_su.liveMods;
                g_su.vk = vk;
                g_su.capturing = false;
                g_su.liveMods = 0;
                SuSetMessage(L"", false);
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;   // never let Alt open the system menu while recording
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (g_su.capturing) { g_su.liveMods = HeldModifiers(); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        break;
    case WM_SYSCHAR:
        if (g_su.capturing) return 0;   // no beep while recording Alt shortcuts
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && g_su.capturing) { g_su.capturing = false; g_su.liveMods = 0; SuSetMessage(L"", false); InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        RegisterOverlayHotkey();   // back to the saved shortcut
        g_settings = nullptr;
        TrimMemory();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void OpenSettings()
{
    if (g_settings) { SetForegroundWindow(g_settings); return; }
    g_su = SettingsUi();
    g_su.enabled = g_hkEnabled;
    g_su.mods = g_hkMods;
    g_su.vk = g_hkVk;
    SIZE sz = SettingsSize();
    MONITORINFO mi = { sizeof(mi) };
    POINT cur; GetCursorPos(&cur);
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST), &mi);
    int x = (mi.rcWork.left + mi.rcWork.right - sz.cx) / 2, y = (mi.rcWork.top + mi.rcWork.bottom - sz.cy) / 2;
    // its own taskbar button, so it never gets lost behind other windows
    g_settings = CreateWindowExW(WS_EX_APPWINDOW, L"BatteryTraySettings", L"BatteryTray overlay shortcut", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
                                 x, y, sz.cx, sz.cy, nullptr, nullptr, g_inst, nullptr);
    int round = 2;
    DwmSetWindowAttribute(g_settings, 33, &round, sizeof(round));
    ShowWindow(g_settings, SW_SHOW);
    SetForegroundWindow(g_settings);
}

// ================================================================== devices window (rename, hide, forget)
// Same look as the shortcut window. Names are edited in place with a borderless edit box laid over the field.
struct DevRow
{
    std::wstring key, def, name;   // def: the name the device shows when not renamed
    Kind kind = KOther;
    bool connected = false, hidden = false;
};
enum { DV_NONE, DV_CLOSE, DV_SAVE, DV_CANCEL, DV_FIELD, DV_EYE, DV_FORGET };
struct DvHit { int area = DV_NONE, row = -1; bool operator!=(const DvHit& o) const { return area != o.area || row != o.row; } };
struct DevicesUi
{
    std::vector<DevRow> rows;            // connected first, then not connected
    std::set<std::wstring> forget;       // not connected devices to forget on Save
    DvHit hover;
    int editing = -1;                    // row whose name is being edited
    bool tip = false;
    HWND edit = nullptr;
    WNDPROC editProc = nullptr;
};
static DevicesUi g_dv;
static HWND g_devices;
static HBRUSH g_fieldBrush;

static const int kDvTop = 96, kDvLabel = 28, kDvRow = 46;

static int DvConnectedCount() { int n = 0; for (auto& r : g_dv.rows) n += r.connected; return n; }

static int DvRowTop(int i)
{
    int con = DvConnectedCount(), y = kDvTop;
    if (con) y += kDvLabel;
    if (i < con) return Px((float)(y + i * kDvRow));
    y += con * kDvRow + kDvLabel;
    return Px((float)(y + (i - con) * kDvRow));
}

static SIZE DevicesSize()
{
    int con = DvConnectedCount(), off = (int)g_dv.rows.size() - con;
    int h = kDvTop;
    if (g_dv.rows.empty()) h += 40;
    if (con) h += kDvLabel + con * kDvRow;
    if (off) h += kDvLabel + off * kDvRow;
    h += 16 + 32 + 20;
    return { Px(380), Px((float)h) };
}

static RECT DvRect(int area, int row, int w, int h)
{
    int y = row >= 0 ? DvRowTop(row) : 0;
    switch (area)
    {
    case DV_CLOSE: return CloseRect(w);
    case DV_SAVE: return { w - Px(20) - Px(184), h - Px(52), w - Px(20) - Px(96), h - Px(20) };
    case DV_CANCEL: return { w - Px(20) - Px(88), h - Px(52), w - Px(20), h - Px(20) };
    case DV_FIELD: return { Px(52), y + Px(5), w - Px(20) - Px(74), y + Px(41) };
    case DV_EYE: return { w - Px(20) - Px(70), y + Px(5), w - Px(20) - Px(36), y + Px(41) };
    case DV_FORGET: return { w - Px(20) - Px(34), y + Px(5), w - Px(20), y + Px(41) };
    }
    return {};
}

static const wchar_t* DvTipText()
{
    if (g_dv.hover.row < 0 || g_dv.hover.row >= (int)g_dv.rows.size()) return L"";
    const DevRow& r = g_dv.rows[g_dv.hover.row];
    switch (g_dv.hover.area)
    {
    case DV_FIELD: return L"Rename";
    case DV_EYE: return r.hidden ? L"Show in the panel" : L"Hide from the panel";
    case DV_FORGET: return L"Forget this device";
    }
    return L"";
}

static void PaintDevices(HDC target, int w, int h)
{
    const COLORREF fg = RGB(240, 240, 240), dim = RGB(160, 160, 160), faint = RGB(110, 110, 110);
    const RGBA bg = { 32, 32, 32, 255 };
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(target);
    HBITMAP bmp = CreateDIBSection(target, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    Canvas c{ w, h, (DWORD*)bits };
    for (int i = 0; i < w * h; i++) c.px[i] = 0xFF000000 | (bg.r << 16) | (bg.g << 8) | bg.b;

    auto box = [&](RECT r, float rad, RGBA col) {
        float x = (float)r.left, y = (float)r.top, bw = (float)(r.right - r.left), bh = (float)(r.bottom - r.top);
        FillAA(c, x, y, x + bw, y + bh, col, [&](float px, float py) { return SdRoundRect(px, py, x, y, bw, bh, rad) <= 0; });
    };
    auto ring = [&](RECT r, float rad, float t, RGBA col) {
        float x = (float)r.left, y = (float)r.top, bw = (float)(r.right - r.left), bh = (float)(r.bottom - r.top);
        FillAA(c, x - 1, y - 1, x + bw + 1, y + bh + 1, col, [&](float px, float py) {
            float d = SdRoundRect(px, py, x, y, bw, bh, rad);
            return d <= 0 && d > -t;
        });
    };

    // tooltip under the hovered icon (measured now, drawn last)
    const wchar_t* tipText = DvTipText();
    RECT tipRc = {};
    if (g_dv.tip && *tipText && g_dv.editing < 0)
    {
        HGDIOBJ of = SelectObject(mem, g_fSmall);
        SIZE ts; GetTextExtentPoint32W(mem, tipText, (int)wcslen(tipText), &ts);
        SelectObject(mem, of);
        RECT ic = DvRect(g_dv.hover.area, g_dv.hover.row, w, h);
        if (g_dv.hover.area == DV_FIELD) ic.left = ic.right - Px(36);
        tipRc = { ic.right - ts.cx - Px(16), ic.bottom + Px(4), ic.right, ic.bottom + Px(4) + ts.cy + Px(10) };
    }

    // ---- shapes
    for (int i = 0; i < (int)g_dv.rows.size(); i++)
    {
        const DevRow& r = g_dv.rows[i];
        RECT f = DvRect(DV_FIELD, i, w, h);
        box(f, (float)Px(8), r.hidden ? RGBA{ 38, 38, 38, 255 } : RGBA{ 44, 44, 44, 255 });
        if (g_dv.editing == i) ring(f, (float)Px(8), std::max(1.5f, 1.5f * g_s), LevelColor(100));
        else if (g_dv.hover.area == DV_FIELD && g_dv.hover.row == i) ring(f, (float)Px(8), std::max(1.f, g_s), RGBA{ 90, 90, 90, 255 });
        for (int a : { DV_EYE, DV_FORGET })
        {
            if (a == DV_FORGET && r.connected) continue;
            if (g_dv.hover.area == a && g_dv.hover.row == i) box(DvRect(a, i, w, h), (float)Px(6), RGBA{ 50, 50, 50, 255 });
        }
    }
    RECT save = DvRect(DV_SAVE, -1, w, h), cancel = DvRect(DV_CANCEL, -1, w, h);
    box(save, (float)Px(8), g_dv.hover.area == DV_SAVE ? RGBA{ 255, 255, 255, 255 } : RGBA{ 235, 235, 235, 255 });
    box(cancel, (float)Px(8), g_dv.hover.area == DV_CANCEL ? RGBA{ 72, 72, 72, 255 } : RGBA{ 56, 56, 56, 255 });
    if (tipRc.right > tipRc.left) box(tipRc, (float)Px(6), RGBA{ 58, 58, 58, 255 });
    {
        RECT cr = CloseRect(w);
        float ccx = (cr.left + cr.right) / 2.f, ccy = (cr.top + cr.bottom) / 2.f, arm = (float)Px(4.5f), t = std::max(1.4f, 1.6f * g_s) / 2.f;
        RGBA xc = g_dv.hover.area == DV_CLOSE ? RGBA{ 255, 255, 255, 255 } : RGBA{ 160, 160, 160, 255 };
        Pt a1 = { ccx - arm, ccy - arm }, b1 = { ccx + arm, ccy + arm }, a2 = { ccx - arm, ccy + arm }, b2 = { ccx + arm, ccy - arm };
        FillAA(c, ccx - arm - 2, ccy - arm - 2, ccx + arm + 2, ccy + arm + 2, xc, [&](float px, float py) {
            return SegDist(px, py, a1, b1) <= t || SegDist(px, py, a2, b2) <= t;
        });
    }
    GdiFlush();

    // ---- text
    SetBkMode(mem, TRANSPARENT);
    SelectObject(mem, g_fTitle);
    SetTextColor(mem, fg);
    TextOutW(mem, Px(20), Px(16), L"Devices", 7);
    SelectObject(mem, g_fName);
    SetTextColor(mem, dim);
    RECT desc = { Px(20), Px(52), w - Px(20), Px(92) };
    DrawTextW(mem, L"Rename a device, or hide it from the panel, the overlay and the tray icon.", -1, &desc, DT_WORDBREAK | DT_NOPREFIX);

    if (g_dv.rows.empty())
    {
        RECT er = { Px(20), Px(kDvTop), w - Px(20), Px(kDvTop + 30) };
        DrawTextW(mem, L"No devices yet.", -1, &er, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    int con = DvConnectedCount();
    SelectObject(mem, g_fSmall);
    SetTextColor(mem, faint);
    if (con) TextOutW(mem, Px(20), Px(kDvTop + 8), L"Connected", 9);
    if ((int)g_dv.rows.size() > con) TextOutW(mem, Px(20), DvRowTop(con) - Px(kDvLabel - 8), L"Not connected", 13);

    for (int i = 0; i < (int)g_dv.rows.size(); i++)
    {
        const DevRow& r = g_dv.rows[i];
        RECT f = DvRect(DV_FIELD, i, w, h);
        bool muted = r.hidden || !r.connected;
        SelectObject(mem, g_fGlyph);
        SetTextColor(mem, r.hidden ? faint : dim);
        RECT gr = { Px(16), f.top, Px(46), f.bottom };
        DrawTextW(mem, Glyph(r.kind), 1, &gr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

        RECT pen = { f.right - Px(36), f.top, f.right, f.bottom };
        if (g_dv.editing != i)
        {
            SelectObject(mem, g_fName);
            SetTextColor(mem, r.hidden ? faint : muted ? dim : fg);
            RECT tr = { f.left + Px(12), f.top, pen.left, f.bottom };
            DrawTextW(mem, r.name.c_str(), (int)r.name.size(), &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
        bool fieldHot = g_dv.hover.area == DV_FIELD && g_dv.hover.row == i;
        SelectObject(mem, g_fGlyphSm);
        SetTextColor(mem, g_dv.editing == i ? RGB(48, 209, 88) : fieldHot ? fg : faint);
        DrawTextW(mem, g_dv.editing == i ? L"\xE73E" : L"\xE70F", 1, &pen, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

        RECT eye = DvRect(DV_EYE, i, w, h);
        bool eyeHot = g_dv.hover.area == DV_EYE && g_dv.hover.row == i;
        SelectObject(mem, g_fGlyph);
        SetTextColor(mem, eyeHot ? fg : r.hidden ? faint : dim);
        DrawTextW(mem, r.hidden ? L"\xED1A" : L"\xE890", 1, &eye, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        if (!r.connected)
        {
            RECT tr = DvRect(DV_FORGET, i, w, h);
            bool hot = g_dv.hover.area == DV_FORGET && g_dv.hover.row == i;
            SetTextColor(mem, hot ? RGB(255, 105, 97) : dim);
            DrawTextW(mem, L"\xE74D", 1, &tr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }
    }
    if (tipRc.right > tipRc.left)
    {
        SelectObject(mem, g_fSmall);
        SetTextColor(mem, fg);
        DrawTextW(mem, tipText, -1, &tipRc, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    }
    SelectObject(mem, g_fName);
    SetTextColor(mem, RGB(20, 20, 20));
    DrawTextW(mem, L"Save", -1, &save, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    SetTextColor(mem, fg);
    DrawTextW(mem, L"Cancel", -1, &cancel, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

    BitBlt(target, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static std::wstring Trim(const std::wstring& s)
{
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

static void DvEndEdit(bool keep)
{
    if (g_dv.editing < 0) return;
    int i = g_dv.editing;
    g_dv.editing = -1;
    if (keep && i < (int)g_dv.rows.size())
    {
        wchar_t buf[128] = {};
        GetWindowTextW(g_dv.edit, buf, 128);
        std::wstring t = Trim(buf);
        for (auto& ch : t) if (ch == L'\t') ch = L' ';
        g_dv.rows[i].name = t.empty() ? g_dv.rows[i].def : t;   // an empty name goes back to the device's own
    }
    ShowWindow(g_dv.edit, SW_HIDE);
    if (g_devices) { SetFocus(g_devices); InvalidateRect(g_devices, nullptr, FALSE); }
}

static void DvBeginEdit(int i)
{
    if (i < 0 || i >= (int)g_dv.rows.size()) return;
    DvEndEdit(true);
    RECT rc; GetClientRect(g_devices, &rc);
    RECT f = DvRect(DV_FIELD, i, rc.right, rc.bottom);
    HDC dc = GetDC(g_devices);
    HGDIOBJ of = SelectObject(dc, g_fName);
    TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
    SelectObject(dc, of);
    ReleaseDC(g_devices, dc);
    int eh = tm.tmHeight + Px(2), top = (f.top + f.bottom - eh) / 2;
    g_dv.editing = i;
    g_dv.tip = false;
    SetWindowTextW(g_dv.edit, g_dv.rows[i].name.c_str());
    SetWindowPos(g_dv.edit, HWND_TOP, f.left + Px(12), top, f.right - Px(36) - f.left - Px(12), eh, SWP_SHOWWINDOW);
    SetFocus(g_dv.edit);
    SendMessageW(g_dv.edit, EM_SETSEL, 0, -1);
    InvalidateRect(g_devices, nullptr, FALSE);
}

static LRESULT CALLBACK DvEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | CallWindowProcW(g_dv.editProc, hwnd, msg, wp, lp);
    case WM_KEYDOWN:
        if (wp == VK_RETURN) { DvEndEdit(true); return 0; }
        if (wp == VK_ESCAPE) { DvEndEdit(false); return 0; }
        if (wp == VK_TAB)
        {
            int next = g_dv.editing + ((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1);
            int n = (int)g_dv.rows.size();
            DvBeginEdit((next + n) % n);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) return 0;   // no beep
        break;
    case WM_KILLFOCUS:
        if (g_dv.editing >= 0) DvEndEdit(true);
        break;
    }
    return CallWindowProcW(g_dv.editProc, hwnd, msg, wp, lp);
}

static void PostRefresh() { PostMessageW(g_host, WM_RESULTS, 0, (LPARAM) new std::vector<Reading>()); }

static void DvSave(HWND hwnd)
{
    DvEndEdit(true);
    for (const DevRow& r : g_dv.rows)
    {
        auto it = g_known.find(r.key);
        if (it == g_known.end()) continue;
        it->second.alias = r.name == r.def ? L"" : r.name;
        it->second.hidden = r.hidden;
    }
    for (auto& k : g_dv.forget) if (!g_cache.count(k)) g_known.erase(k);
    SaveKnown();
    PostRefresh();
    DestroyWindow(hwnd);
}

static DvHit DvHitTest(HWND hwnd, POINT p)
{
    RECT rc; GetClientRect(hwnd, &rc);
    DvHit h;
    for (int a : { DV_CLOSE, DV_SAVE, DV_CANCEL })
    {
        RECT r = DvRect(a, -1, rc.right, rc.bottom);
        if (PtInRect(&r, p)) { h.area = a; return h; }
    }
    for (int i = 0; i < (int)g_dv.rows.size(); i++)
        for (int a : { DV_FIELD, DV_EYE, DV_FORGET })
        {
            if (a == DV_FORGET && g_dv.rows[i].connected) continue;
            RECT r = DvRect(a, i, rc.right, rc.bottom);
            if (PtInRect(&r, p)) { h.area = a; h.row = i; return h; }
        }
    return h;
}

static void DvResize(HWND hwnd)
{
    // keep the window's top edge where it is and grow or shrink downward
    RECT wr; GetWindowRect(hwnd, &wr);
    SIZE sz = DevicesSize();
    SetWindowPos(hwnd, nullptr, wr.left, wr.top, sz.cx, sz.cy, SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK DevicesProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE:
        g_dv.edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 10, 10, hwnd, nullptr, g_inst, nullptr);
        SendMessageW(g_dv.edit, WM_SETFONT, (WPARAM)g_fName, FALSE);
        SendMessageW(g_dv.edit, EM_SETLIMITTEXT, 60, 0);
        SendMessageW(g_dv.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        g_dv.editProc = (WNDPROC)SetWindowLongPtrW(g_dv.edit, GWLP_WNDPROC, (LONG_PTR)DvEditProc);
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, RGB(240, 240, 240));
        SetBkColor((HDC)wp, RGB(44, 44, 44));
        return (LRESULT)g_fieldBrush;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        PaintDevices(dc, rc.right, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        RECT rc; GetClientRect(hwnd, &rc);
        RECT cr = CloseRect(rc.right);
        if (p.y < Px(46) && !PtInRect(&cr, p)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        DvHit h = DvHitTest(hwnd, p);
        if (h != g_dv.hover)
        {
            g_dv.hover = h;
            g_dv.tip = false;
            KillTimer(hwnd, 1);
            if (h.row >= 0) SetTimer(hwnd, 1, 450, nullptr);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        KillTimer(hwnd, 1);
        if (g_dv.hover.area || g_dv.tip) { g_dv.hover = DvHit(); g_dv.tip = false; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_TIMER:
        KillTimer(hwnd, 1);
        if (g_dv.hover.row >= 0) { g_dv.tip = true; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_SETCURSOR:
        if ((HWND)wp == hwnd && LOWORD(lp) == HTCLIENT)
        {
            SetCursor(LoadCursorW(nullptr, g_dv.hover.area == DV_FIELD ? IDC_IBEAM : g_dv.hover.area != DV_NONE ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        DvHit h = DvHitTest(hwnd, p);
        if (h.area == DV_FIELD)
        {
            RECT rc; GetClientRect(hwnd, &rc);
            RECT f = DvRect(DV_FIELD, h.row, rc.right, rc.bottom);
            if (g_dv.editing == h.row && p.x >= f.right - Px(36)) DvEndEdit(true);   // the check mark
            else if (g_dv.editing != h.row) DvBeginEdit(h.row);
            return 0;
        }
        DvEndEdit(true);
        return 0;
    }
    case WM_LBUTTONUP:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        DvHit h = DvHitTest(hwnd, p);
        switch (h.area)
        {
        case DV_CLOSE: case DV_CANCEL: DestroyWindow(hwnd); return 0;
        case DV_SAVE: DvSave(hwnd); return 0;
        case DV_EYE: g_dv.rows[h.row].hidden = !g_dv.rows[h.row].hidden; g_dv.tip = false; break;
        case DV_FORGET:
            g_dv.forget.insert(g_dv.rows[h.row].key);
            g_dv.rows.erase(g_dv.rows.begin() + h.row);
            g_dv.hover = DvHit();
            g_dv.tip = false;
            DvResize(hwnd);
            break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        if (wp == VK_RETURN) { DvSave(hwnd); return 0; }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_dv.editing = -1;
        g_dv.edit = nullptr;
        g_devices = nullptr;
        TrimMemory();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void OpenDevices()
{
    if (g_devices) { SetForegroundWindow(g_devices); return; }
    g_dv = DevicesUi();
    auto defaults = DefaultNames();
    for (auto& kv : g_known)
    {
        DevRow r;
        r.key = kv.first;
        r.def = defaults[kv.first];
        r.name = kv.second.alias.empty() ? r.def : kv.second.alias;
        r.kind = kv.second.kind == KOther ? GuessKind(r.def) : kv.second.kind;
        r.connected = g_cache.count(kv.first) > 0;
        r.hidden = kv.second.hidden;
        g_dv.rows.push_back(r);
    }
    std::stable_sort(g_dv.rows.begin(), g_dv.rows.end(), [](const DevRow& a, const DevRow& b) {
        if (a.connected != b.connected) return a.connected;
        if (a.kind != b.kind) return a.kind < b.kind;
        return _wcsicmp(a.def.c_str(), b.def.c_str()) < 0;
    });
    SIZE sz = DevicesSize();
    MONITORINFO mi = { sizeof(mi) };
    POINT cur; GetCursorPos(&cur);
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST), &mi);
    int x = (mi.rcWork.left + mi.rcWork.right - sz.cx) / 2, y = (mi.rcWork.top + mi.rcWork.bottom - sz.cy) / 2;
    g_devices = CreateWindowExW(WS_EX_APPWINDOW, L"BatteryTrayDevices", L"BatteryTray devices", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
                                x, y, sz.cx, sz.cy, nullptr, nullptr, g_inst, nullptr);
    int round = 2;
    DwmSetWindowAttribute(g_devices, 33, &round, sizeof(round));
    ShowWindow(g_devices, SW_SHOW);
    SetForegroundWindow(g_devices);
}

// Names set in names.txt before version 1.6 move into the Devices window once, and the file is set aside.
static void ImportNamesFile()
{
    std::wstring p = ConfigFolder() + L"\\names.txt";
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    std::string data;
    char buf[4096];
    DWORD n;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) data.append(buf, n);
    CloseHandle(h);
    if (data.size() >= 3 && (BYTE)data[0] == 0xEF && (BYTE)data[1] == 0xBB && (BYTE)data[2] == 0xBF) data.erase(0, 3);
    std::wstring w = FromUtf8(data);
    std::map<std::wstring, std::wstring> map;
    size_t pos = 0;
    while (pos <= w.size())
    {
        size_t e = w.find(L'\n', pos);
        std::wstring line = Trim(w.substr(pos, e == std::wstring::npos ? std::wstring::npos : e - pos));
        pos = e == std::wstring::npos ? w.size() + 1 : e + 1;
        if (line.empty() || line[0] == L'#') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos || eq == 0) continue;
        map[Lower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
    }
    auto defaults = DefaultNames();
    for (auto& kv : g_known)
    {
        auto it = map.find(Lower(defaults[kv.first]));
        if (it == map.end()) continue;
        if (it->second == L"-") kv.second.hidden = true;
        else if (kv.second.alias.empty()) kv.second.alias = it->second;
        g_knownDirty = true;
    }
    MoveFileExW(p.c_str(), (ConfigFolder() + L"\\names-old.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
}

// ================================================================== menus (tray menu, "Forget this device")
// Drawn like the panel instead of using the Windows menu.
struct MenuItem
{
    int id = 0;
    const wchar_t* glyph = nullptr;
    std::wstring text, detail;   // detail: grey text on the right
    bool toggle = false, on = false, separator = false;
};
static std::vector<MenuItem> g_menuItems;
static int g_menuHover = -1;
static bool g_menuFromPanel = false;    // opened from the panel: keep the panel open while it shows
static std::wstring g_menuKey;          // the device a "Forget" menu is about

static int MenuRowH(const MenuItem& m) { return m.separator ? Px(9) : Px(36); }

static SIZE MenuSize()
{
    int h = Px(6) * 2;
    for (auto& m : g_menuItems) h += MenuRowH(m);
    return { Px(g_menuFromPanel ? 200 : 272), h };
}

static RECT MenuRowRect(int i, int w)
{
    int y = Px(6);
    for (int k = 0; k < i; k++) y += MenuRowH(g_menuItems[k]);
    return { Px(5), y, w - Px(5), y + MenuRowH(g_menuItems[i]) };
}

static int MenuHit(POINT p, int w)
{
    for (int i = 0; i < (int)g_menuItems.size(); i++)
    {
        if (g_menuItems[i].separator) continue;
        RECT r = MenuRowRect(i, w);
        if (PtInRect(&r, p)) return i;
    }
    return -1;
}

static void BuildTrayMenu()
{
    g_menuItems.clear();
    auto add = [](int id, const wchar_t* glyph, const wchar_t* text) { MenuItem m; m.id = id; m.glyph = glyph; m.text = text; g_menuItems.push_back(m); return &g_menuItems.back(); };
    add(ID_REFRESH, L"\xE72C", L"Refresh now");
    MenuItem* st = add(ID_STARTUP, L"\xE768", L"Start with Windows");
    st->toggle = true;
    st->on = StartupEnabled();
    add(ID_SHORTCUT, L"\xE765", L"Overlay shortcut")->detail = g_hkEnabled ? ShortcutText(g_hkMods, g_hkVk) : L"Off";
    add(ID_RENAME, L"\xE772", L"Devices");
    add(ID_DIAG, L"\xE9D9", L"Save diagnostics");
    MenuItem sep; sep.separator = true; g_menuItems.push_back(sep);
    add(ID_EXIT, L"\xE7E8", L"Exit");
}

static void PaintMenu(HDC target, int w, int h)
{
    const COLORREF fg = RGB(240, 240, 240), dim = RGB(160, 160, 160);
    const RGBA bg = { 32, 32, 32, 255 };
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(target);
    HBITMAP bmp = CreateDIBSection(target, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    Canvas c{ w, h, (DWORD*)bits };
    for (int i = 0; i < w * h; i++) c.px[i] = 0xFF000000 | (bg.r << 16) | (bg.g << 8) | bg.b;

    // shapes: hover highlight, separators, toggles
    for (int i = 0; i < (int)g_menuItems.size(); i++)
    {
        const MenuItem& m = g_menuItems[i];
        RECT r = MenuRowRect(i, w);
        if (m.separator)
        {
            float y = (r.top + r.bottom) / 2.f;
            FillAA(c, (float)Px(12), y - 1, (float)(w - Px(12)), y + 1, RGBA{ 58, 58, 58, 255 }, [&](float, float py) { return std::fabs(py - y) <= 0.5f * g_s; });
            continue;
        }
        if (i == g_menuHover)
        {
            float x = (float)r.left, y = (float)r.top, bw = (float)(r.right - r.left), bh = (float)(r.bottom - r.top), rad = (float)Px(6);
            FillAA(c, x, y, x + bw, y + bh, RGBA{ 50, 50, 50, 255 }, [&](float px, float py) { return SdRoundRect(px, py, x, y, bw, bh, rad) <= 0; });
        }
        if (m.toggle)
        {
            float tw = (float)Px(34), th = (float)Px(19), x = (float)(r.right - Px(10)) - tw, y = (r.top + r.bottom) / 2.f - th / 2;
            FillAA(c, x, y, x + tw, y + th, m.on ? LevelColor(100) : RGBA{ 72, 72, 72, 255 }, [&](float px, float py) { return SdRoundRect(px, py, x, y, tw, th, th / 2) <= 0; });
            float kr = th / 2 - Px(2.5f), kx = m.on ? x + tw - th / 2 : x + th / 2, ky = y + th / 2;
            FillAA(c, kx - kr - 1, ky - kr - 1, kx + kr + 1, ky + kr + 1, RGBA{ 255, 255, 255, 255 }, [&](float px, float py) { return (px - kx) * (px - kx) + (py - ky) * (py - ky) <= kr * kr; });
        }
    }
    GdiFlush();

    SetBkMode(mem, TRANSPARENT);
    for (int i = 0; i < (int)g_menuItems.size(); i++)
    {
        const MenuItem& m = g_menuItems[i];
        if (m.separator) continue;
        RECT r = MenuRowRect(i, w);
        bool hot = i == g_menuHover;
        if (m.glyph)
        {
            SelectObject(mem, g_fGlyphSm);
            SetTextColor(mem, hot ? fg : dim);
            RECT gr = { r.left + Px(6), r.top, r.left + Px(32), r.bottom };
            DrawTextW(mem, m.glyph, 1, &gr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }
        int right = r.right - Px(10);
        if (!m.detail.empty())
        {
            SelectObject(mem, g_fSmall);
            SetTextColor(mem, dim);
            RECT dr = { r.left, r.top, right, r.bottom };
            DrawTextW(mem, m.detail.c_str(), (int)m.detail.size(), &dr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
            SIZE ds; GetTextExtentPoint32W(mem, m.detail.c_str(), (int)m.detail.size(), &ds);
            right -= ds.cx + Px(8);
        }
        if (m.toggle) right -= Px(42);
        SelectObject(mem, g_fName);
        SetTextColor(mem, fg);
        RECT tr = { r.left + (m.glyph ? Px(38) : Px(10)), r.top, right, r.bottom };
        DrawTextW(mem, m.text.c_str(), (int)m.text.size(), &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    BitBlt(target, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void HideMenu()
{
    if (!IsWindowVisible(g_menu)) return;
    ShowWindow(g_menu, SW_HIDE);
    g_menuHover = -1;
}

static void MenuActivate(int i)
{
    if (i < 0 || i >= (int)g_menuItems.size() || g_menuItems[i].separator) return;
    MenuItem& m = g_menuItems[i];
    if (m.id == ID_STARTUP)
    {
        // flips in place, the menu stays open
        ToggleStartup();
        m.on = StartupEnabled();
        InvalidateRect(g_menu, nullptr, FALSE);
        return;
    }
    int id = m.id;
    bool fromPanel = g_menuFromPanel;
    HideMenu();
    if (id == ID_FORGET)
    {
        g_known.erase(g_menuKey);
        SaveKnown();
        if (fromPanel) { SetForegroundWindow(g_popup); RefreshPopup(); }
        return;
    }
    PostMessageW(g_host, WM_COMMAND, id, 0);
}

static LRESULT CALLBACK MenuProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        PaintMenu(dc, rc.right, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE:
    {
        RECT rc; GetClientRect(hwnd, &rc);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int h = MenuHit(p, rc.right);
        if (h != g_menuHover) { g_menuHover = h; InvalidateRect(hwnd, nullptr, FALSE); }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_menuHover >= 0) { g_menuHover = -1; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONUP:
    {
        RECT rc; GetClientRect(hwnd, &rc);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        MenuActivate(MenuHit(p, rc.right));
        return 0;
    }
    case WM_KEYDOWN:
    {
        int n = (int)g_menuItems.size();
        if (wp == VK_ESCAPE) { bool fromPanel = g_menuFromPanel; HideMenu(); if (fromPanel) SetForegroundWindow(g_popup); return 0; }
        if (wp == VK_RETURN || wp == VK_SPACE) { MenuActivate(g_menuHover); return 0; }
        if (wp == VK_DOWN || wp == VK_UP)
        {
            int step = wp == VK_DOWN ? 1 : -1, i = g_menuHover;
            if (i < 0) i = step > 0 ? -1 : 0;   // first press: top item going down, bottom item going up
            for (int k = 0; k < n; k++)
            {
                i = (i + step + n) % n;
                if (!g_menuItems[i].separator) break;
            }
            g_menuHover = i;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE)
        {
            bool fromPanel = g_menuFromPanel;
            HideMenu();
            if (fromPanel && (HWND)lp != g_popup) HidePopup();   // clicked somewhere else: close the panel too
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowMenuAt(POINT at)
{
    SIZE sz = MenuSize();
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    int x = at.x, y = at.y - sz.cy;                      // open upward from the pointer, like the taskbar's menus
    if (y < wa.top) y = at.y;
    if (x + sz.cx > wa.right) x = at.x - sz.cx;
    x = std::max<int>(wa.left, std::min<int>(x, wa.right - sz.cx));
    y = std::max<int>(wa.top, std::min<int>(y, wa.bottom - sz.cy));
    g_menuHover = -1;
    SetWindowPos(g_menu, HWND_TOPMOST, x, y, sz.cx, sz.cy, SWP_SHOWWINDOW);
    SetForegroundWindow(g_menu);
    InvalidateRect(g_menu, nullptr, FALSE);
}

static void ShowTrayMenu()
{
    if (IsWindowVisible(g_menu)) { HideMenu(); return; }
    g_menuFromPanel = false;
    BuildTrayMenu();
    POINT p; GetCursorPos(&p);
    ShowMenuAt(p);
}

static void ShowForgetMenu(const std::wstring& key, POINT screenPt)
{
    g_menuFromPanel = true;
    g_menuKey = key;
    g_menuItems.clear();
    MenuItem m;
    m.id = ID_FORGET;
    m.glyph = L"\xE74D";
    m.text = L"Forget this device";
    g_menuItems.push_back(m);
    SIZE sz = MenuSize();
    ShowMenuAt({ screenPt.x, screenPt.y + sz.cy });   // open downward from the pointer
}

// ================================================================== tray icon + results
static void AddTrayIcon()
{
    g_nid = {};
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_host;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_icon;
    wcscpy_s(g_nid.szTip, L"Battery: checking...");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static void SetIcon(int lowest, bool charging)
{
    int size = GetSystemMetrics(SM_CXSMICON);
    bool light = LightTaskbar();
    std::wstring state = std::to_wstring(lowest) + L"|" + (charging ? L"1" : L"0") + L"|" + (light ? L"1" : L"0") + L"|" + std::to_wstring(size);
    if (state == g_iconState) return;
    g_iconState = state;
    HICON old = g_icon;
    g_icon = MakeBatteryIcon(size, lowest, charging, light);
    g_nid.hIcon = g_icon;
    g_nid.uFlags = NIF_ICON;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    if (old) DestroyIcon(old);
}

static std::wstring ShortName(std::wstring n)
{
    if (n.rfind(L"Razer ", 0) == 0) n = n.substr(6);
    return n.size() > 18 ? n.substr(0, 17) + L"." : n;
}

static void Apply(std::vector<Reading>& fresh, bool btPolled)
{
    ULONGLONG now = GetTickCount64();
    FILETIME nowFt = NowFt();
    std::set<std::wstring> seenBt;
    for (Reading& r : fresh)
    {
        r.seen = now;
        r.seenFt = nowFt;
        if (r.key.rfind(L"bt:", 0) == 0) seenBt.insert(r.key);
        auto it = g_cache.find(r.key);
        if (r.keepLast)
        {
            // still connected but its level can't be read right now: keep the last level we know
            if (it != g_cache.end())
            {
                Reading& c = it->second;
                c.seen = now; c.seenFt = nowFt; c.charging = r.charging; c.stale = false;
                // a level read a while ago is no longer shown as live, and neither is one from before a charger went in
                if (r.charging || now - c.liveAt > 10 * 60 * 1000) c.guess = true;
            }
            else
            {
                // not read since it connected: show the level from last time, marked as not live
                auto k = g_known.find(r.key);
                r.pct = k != g_known.end() ? k->second.pct : -1;
                r.guess = true;
                g_cache[r.key] = r;
            }
            continue;
        }
        if (!r.stale) r.liveAt = now;
        if (r.stale && it != g_cache.end() && it->second.pct >= 0) { it->second.stale = true; it->second.seen = now; it->second.seenFt = nowFt; continue; }
        if (r.stale && it == g_cache.end())
        {
            auto k = g_known.find(r.key);   // asleep since BatteryTray started: show the level from last time
            if (k != g_known.end()) r.pct = k->second.pct;
        }
        g_cache[r.key] = r;
    }
    for (auto it = g_cache.begin(); it != g_cache.end();)
    {
        bool expired = now - it->second.seen > it->second.ttl;
        bool btGone = btPolled && it->first.rfind(L"bt:", 0) == 0 && !seenBt.count(it->first);
        if (expired || btGone)
        {
            g_known[it->first].when = it->second.seenFt;   // disconnected: remember when it was last seen
            g_knownDirty = true;
            it = g_cache.erase(it);
        }
        else ++it;
    }
    for (auto& kv : g_cache)
    {
        Known& k = g_known[kv.first];
        if (k.key.empty()) { k.key = kv.first; g_knownDirty = true; }
        if (k.name != kv.second.name || k.kind != kv.second.kind) { k.name = kv.second.name; k.kind = kv.second.kind; g_knownDirty = true; }
        if (kv.second.pct >= 0 && k.pct != kv.second.pct) { k.pct = kv.second.pct; g_knownDirty = true; }
        k.when = nowFt;
    }
    if (g_knownDirty) SaveKnown();
    g_haveResults = true;

    std::vector<Reading> on, off;
    BuildLists(on, off);
    int lowest = -1;
    bool lowestCharging = false;
    std::wstring tip;
    for (const Reading& r : on)
    {
        bool live = !r.stale && !r.guess && r.pct >= 0;
        if (live && (lowest < 0 || r.pct < lowest)) { lowest = r.pct; lowestCharging = r.charging; }
        std::wstring part = ShortName(r.name) + L" " + (r.pct < 0 || r.guess ? (r.charging ? std::wstring(L"charging") : std::wstring(L"--")) : std::to_wstring(r.pct) + L"%");
        if (tip.size() + part.size() + 2 < 127) { if (!tip.empty()) tip += L", "; tip += part; }
        if (live)
        {
            if (r.pct <= 15 && !r.charging && !g_warned.count(r.key))
            {
                // one low battery warning per device, reset after it is charged again
                g_warned.insert(r.key);
                NOTIFYICONDATAW n = g_nid;
                n.uFlags = NIF_INFO;
                n.dwInfoFlags = NIIF_WARNING;
                wcscpy_s(n.szInfoTitle, L"Low battery");
                std::wstring body = r.name + L" is at " + std::to_wstring(r.pct) + L"%";
                wcsncpy_s(n.szInfo, body.c_str(), _TRUNCATE);
                Shell_NotifyIconW(NIM_MODIFY, &n);
            }
            else if (r.pct >= 30) g_warned.erase(r.key);
        }
    }
    if (tip.empty()) tip = L"No devices connected";
    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    SetIcon(lowest, lowestCharging);

    RefreshPopup();
    if (IsWindowVisible(g_overlay)) { BuildLists(g_overlayRows, off); InvalidateRect(g_overlay, nullptr, FALSE); }
    TrimMemory();
}

static void SaveOnExit()
{
    FILETIME nowFt = NowFt();
    for (auto& kv : g_cache) g_known[kv.first].when = nowFt;
    SaveKnown();
}

static LRESULT CALLBACK HostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_taskbarCreated && g_taskbarCreated) { g_iconState.clear(); AddTrayIcon(); return 0; }   // Explorer restarted
    switch (msg)
    {
    case WM_TRAY:
        if (lp == WM_LBUTTONUP) TogglePopup();
        else if (lp == WM_RBUTTONUP) ShowTrayMenu();
        return 0;
    case WM_HOTKEY:
        if (wp == kOverlayHotkey) ToggleOverlay();
        return 0;
    case WM_RESULTS:
    {
        auto fresh = (std::vector<Reading>*)lp;
        Apply(*fresh, wp != 0);
        delete fresh;
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case ID_REFRESH: g_tick = 0; SetEvent(g_wake); break;
        case ID_STARTUP: ToggleStartup(); break;
        case ID_SHORTCUT: OpenSettings(); break;
        case ID_RENAME: OpenDevices(); break;
        case ID_DIAG: { HANDLE t = CreateThread(nullptr, 0, DiagnosticsThread, nullptr, 0, nullptr); if (t) CloseHandle(t); break; }
        case ID_EXIT: DestroyWindow(hwnd); break;
        }
        return 0;
    case WM_SETTINGCHANGE:
        g_iconState.clear();   // taskbar theme may have changed: redraw the icon on the next update
        return 0;
    case WM_ENDSESSION:
        if (wp) SaveOnExit();  // Windows is shutting down or signing out
        return 0;
    case WM_DESTROY:
        SaveOnExit();
        g_quit = true;
        SetEvent(g_wake);
        UnregisterHotKey(hwnd, kOverlayHotkey);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ================================================================== entry
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"BatteryTray_single_instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    g_inst = inst;

    // DPI: system aware (crisp text and icon at your display scale)
    typedef BOOL(WINAPI * SetCtx)(HANDLE);
    if (auto f = (SetCtx)(void*)GetProcAddress(GetModuleHandleW(L"user32"), "SetProcessDpiAwarenessContext")) f((HANDLE)-2);
    else SetProcessDPIAware();

    // Windows 11 efficiency mode (the leaf in Task Manager) + below normal priority: never competes with games
    struct PPTS { ULONG Version, ControlMask, StateMask; } pt = { 1, 1, 1 };
    typedef BOOL(WINAPI * SetInfo)(HANDLE, int, LPVOID, DWORD);
    if (auto f = (SetInfo)(void*)GetProcAddress(GetModuleHandleW(L"kernel32"), "SetProcessInformation")) f(GetCurrentProcess(), 4, &pt, sizeof(pt));
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);

    HDC dc = GetDC(nullptr);
    g_s = GetDeviceCaps(dc, LOGPIXELSX) / 96.f;
    ReleaseDC(nullptr, dc);
    g_fTitle = MakeFont(L"Segoe UI", 10.5f, FW_SEMIBOLD);
    g_fName = MakeFont(L"Segoe UI", 9.75f, FW_NORMAL);
    g_fSmall = MakeFont(L"Segoe UI", 8.25f, FW_NORMAL);
    g_fPct = MakeFont(L"Segoe UI", 9.75f, FW_SEMIBOLD);
    g_fGlyph = MakeGlyphFont();
    g_fGlyphSm = MakeGlyphFont(11.f);
    LoadKnown();
    ImportNamesFile();
    if (g_knownDirty) SaveKnown();
    LoadSettings();

    HICON appIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = HostProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"BatteryTrayHost";
    RegisterClassExW(&wc);
    WNDCLASSEXW pc = { sizeof(pc) };
    pc.style = CS_DROPSHADOW;
    pc.lpfnWndProc = PopupProc;
    pc.hInstance = inst;
    pc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pc.lpszClassName = L"BatteryTrayPanel";
    RegisterClassExW(&pc);
    WNDCLASSEXW mc = { sizeof(mc) };
    mc.style = CS_DROPSHADOW;
    mc.lpfnWndProc = MenuProc;
    mc.hInstance = inst;
    mc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    mc.lpszClassName = L"BatteryTrayMenu";
    RegisterClassExW(&mc);
    WNDCLASSEXW oc = { sizeof(oc) };
    oc.lpfnWndProc = OverlayProc;
    oc.hInstance = inst;
    oc.lpszClassName = L"BatteryTrayOverlay";
    RegisterClassExW(&oc);
    WNDCLASSEXW sc = { sizeof(sc) };
    sc.style = CS_DROPSHADOW;
    sc.lpfnWndProc = SettingsProc;
    sc.hInstance = inst;
    sc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    sc.hIcon = appIcon;
    sc.hIconSm = appIcon;
    sc.lpszClassName = L"BatteryTraySettings";
    RegisterClassExW(&sc);
    WNDCLASSEXW dc2 = sc;
    dc2.lpfnWndProc = DevicesProc;
    dc2.lpszClassName = L"BatteryTrayDevices";
    RegisterClassExW(&dc2);
    g_fieldBrush = CreateSolidBrush(RGB(44, 44, 44));

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_host = CreateWindowExW(0, L"BatteryTrayHost", L"BatteryTray", 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    g_popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"BatteryTrayPanel", L"Battery", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    // overlay: never takes focus, clicks go through it to the game, slightly see-through
    g_overlay = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                                L"BatteryTrayOverlay", L"Battery overlay", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    SetLayeredWindowAttributes(g_overlay, 0, 238, LWA_ALPHA);
    g_menu = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"BatteryTrayMenu", L"BatteryTray menu", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    int round = 2;
    DwmSetWindowAttribute(g_popup, 33, &round, sizeof(round));   // Windows 11 rounded corners
    int roundSmall = 3;   // menus use the smaller Windows 11 rounding
    DwmSetWindowAttribute(g_menu, 33, &roundSmall, sizeof(roundSmall));

    g_icon = MakeBatteryIcon(GetSystemMetrics(SM_CXSMICON), -1, false, LightTaskbar());
    AddTrayIcon();
    if (!RegisterOverlayHotkey()) Log(L"overlay shortcut " + ShortcutText(g_hkMods, g_hkVk) + L" is taken by another app");

    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    SetThreadPriority(worker, THREAD_PRIORITY_BELOW_NORMAL);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    WaitForSingleObject(worker, 3000);
    CloseHandle(worker);
    if (mutex) CloseHandle(mutex);
    return 0;
}
