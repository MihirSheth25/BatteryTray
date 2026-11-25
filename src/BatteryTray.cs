// BatteryTray: one small tray icon that shows the battery level of your wireless gear.
// Sources:
//   1. Bluetooth devices: the same battery value Windows shows in Settings > Bluetooth & devices (DualSense etc.)
//   2. Razer wireless devices: Razer's standard HID battery command (no Synapse needed)
//   3. YUNZII 2.4 GHz receivers: the same status query the YUNZII Driver uses
// Written in C# 5 so it compiles with the C# compiler that ships with Windows (.NET Framework 4.x).

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;

namespace BatteryTray
{
    enum Kind { Mouse, Keyboard, Controller, Headset, Other }

    class Reading
    {
        public string Key;
        public string Name;
        public int Percent;
        public bool Charging;
        public bool Stale;
        public Kind Kind;
        public DateTime Seen;
        public TimeSpan Ttl;
    }

    // ------------------------------------------------------------------ native
    static class Native
    {
        public const int DIGCF_PRESENT = 0x2, DIGCF_ALLCLASSES = 0x4, DIGCF_DEVICEINTERFACE = 0x10;
        public const uint GENERIC_READ = 0x80000000, GENERIC_WRITE = 0x40000000;
        public const uint FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2, OPEN_EXISTING = 3;

        [StructLayout(LayoutKind.Sequential)]
        public struct SP_DEVINFO_DATA { public int cbSize; public Guid ClassGuid; public int DevInst; public IntPtr Reserved; }

        [StructLayout(LayoutKind.Sequential)]
        public struct SP_DEVICE_INTERFACE_DATA { public int cbSize; public Guid InterfaceClassGuid; public int Flags; public IntPtr Reserved; }

        [StructLayout(LayoutKind.Sequential)]
        public struct DEVPROPKEY
        {
            public Guid fmtid; public int pid;
            public DEVPROPKEY(string g, int p) { fmtid = new Guid(g); pid = p; }
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct HIDD_ATTRIBUTES { public int Size; public ushort VendorID; public ushort ProductID; public ushort VersionNumber; }

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern IntPtr SetupDiGetClassDevs(IntPtr classGuid, string enumerator, IntPtr hwnd, int flags);
        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern IntPtr SetupDiGetClassDevs(ref Guid classGuid, string enumerator, IntPtr hwnd, int flags);
        [DllImport("setupapi.dll", SetLastError = true)]
        public static extern bool SetupDiEnumDeviceInfo(IntPtr set, int index, ref SP_DEVINFO_DATA data);
        [DllImport("setupapi.dll", SetLastError = true)]
        public static extern bool SetupDiEnumDeviceInterfaces(IntPtr set, IntPtr devInfo, ref Guid g, int index, ref SP_DEVICE_INTERFACE_DATA d);
        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr set, ref SP_DEVICE_INTERFACE_DATA d, IntPtr detail, int size, out int required, IntPtr devInfo);
        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern bool SetupDiGetDeviceProperty(IntPtr set, ref SP_DEVINFO_DATA data, ref DEVPROPKEY key, out int propType, byte[] buffer, int size, out int required, int flags);
        [DllImport("setupapi.dll")]
        public static extern bool SetupDiDestroyDeviceInfoList(IntPtr set);
        [DllImport("cfgmgr32.dll")]
        public static extern int CM_Get_DevNode_Status(out int status, out int problem, int devInst, int flags);

        [DllImport("hid.dll")]
        public static extern void HidD_GetHidGuid(out Guid g);
        [DllImport("hid.dll", SetLastError = true)]
        public static extern bool HidD_GetAttributes(SafeFileHandle h, ref HIDD_ATTRIBUTES a);
        [DllImport("hid.dll", SetLastError = true)]
        public static extern bool HidD_GetPreparsedData(SafeFileHandle h, out IntPtr pd);
        [DllImport("hid.dll")]
        public static extern bool HidD_FreePreparsedData(IntPtr pd);
        [DllImport("hid.dll")]
        public static extern int HidP_GetCaps(IntPtr pd, ushort[] caps);
        [DllImport("hid.dll", SetLastError = true)]
        public static extern bool HidD_SetFeature(SafeFileHandle h, byte[] buf, int len);
        [DllImport("hid.dll", SetLastError = true)]
        public static extern bool HidD_GetFeature(SafeFileHandle h, byte[] buf, int len);
        [DllImport("hid.dll", CharSet = CharSet.Unicode)]
        public static extern bool HidD_GetProductString(SafeFileHandle h, StringBuilder sb, int bufferBytes);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool CancelIoEx(SafeFileHandle h, IntPtr overlapped);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr sec, uint disp, uint flags, IntPtr tmpl);

        [DllImport("user32.dll")]
        public static extern bool SetProcessDPIAware();
        [DllImport("user32.dll")]
        public static extern bool DestroyIcon(IntPtr h);
        [DllImport("dwmapi.dll")]
        public static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);
        [StructLayout(LayoutKind.Sequential)]
        public struct RECT { public int Left, Top, Right, Bottom; }
        [StructLayout(LayoutKind.Sequential)]
        public struct NOTIFYICONIDENTIFIER { public int cbSize; public IntPtr hWnd; public int uID; public Guid guidItem; }
        [DllImport("shell32.dll")]
        public static extern int Shell_NotifyIconGetRect(ref NOTIFYICONIDENTIFIER id, out RECT rect);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        public static extern IntPtr FindWindow(string cls, string title);
        [DllImport("user32.dll")]
        public static extern bool GetWindowRect(IntPtr h, out RECT r);
        [DllImport("user32.dll")]
        public static extern bool IsWindowVisible(IntPtr h);
        [StructLayout(LayoutKind.Sequential)]
        public struct ACCENT_POLICY { public int AccentState; public int AccentFlags; public int GradientColor; public int AnimationId; }
        [StructLayout(LayoutKind.Sequential)]
        public struct WINCOMPATTRDATA { public int Attribute; public IntPtr Data; public int SizeOfData; }
        [DllImport("user32.dll")]
        public static extern int SetWindowCompositionAttribute(IntPtr hwnd, ref WINCOMPATTRDATA data);
        [StructLayout(LayoutKind.Sequential)]
        public struct POINT { public int x, y; }
        [StructLayout(LayoutKind.Sequential)]
        public struct SIZE { public int cx, cy; }
        [StructLayout(LayoutKind.Sequential, Pack = 1)]
        public struct BLENDFUNCTION { public byte BlendOp, BlendFlags, SourceConstantAlpha, AlphaFormat; }
        [DllImport("user32.dll", SetLastError = true)]
        public static extern bool UpdateLayeredWindow(IntPtr hwnd, IntPtr hdcDst, ref POINT dst, ref SIZE size, IntPtr hdcSrc, ref POINT src, int key, ref BLENDFUNCTION blend, int flags);
        [DllImport("user32.dll")]
        public static extern IntPtr GetDC(IntPtr hwnd);
        [DllImport("user32.dll")]
        public static extern int ReleaseDC(IntPtr hwnd, IntPtr dc);
        [DllImport("gdi32.dll")]
        public static extern IntPtr CreateCompatibleDC(IntPtr dc);
        [DllImport("gdi32.dll")]
        public static extern IntPtr SelectObject(IntPtr dc, IntPtr obj);
        [DllImport("gdi32.dll")]
        public static extern bool DeleteObject(IntPtr obj);
        [DllImport("gdi32.dll")]
        public static extern bool DeleteDC(IntPtr dc);
        [StructLayout(LayoutKind.Sequential)]
        public struct MARGINS { public int Left, Right, Top, Bottom; }
        [DllImport("dwmapi.dll")]
        public static extern int DwmExtendFrameIntoClientArea(IntPtr hwnd, ref MARGINS m);
        [DllImport("psapi.dll")]
        public static extern bool EmptyWorkingSet(IntPtr process);
    }

    // ------------------------------------------------------------------ helpers
    static class Util
    {
        public static Kind GuessKind(string name)
        {
            string n = (name ?? "").ToLowerInvariant();
            string[] mice = { "mouse", "deathadder", "viper", "basilisk", "naga", "cobra", "orochi", "mamba", "lancehead", "pro click", "atheris" };
            string[] kbs = { "keyboard", "blackwidow", "huntsman", "deathstalker", "ornata", "pro type", "rt75", "yunzii" };
            string[] heads = { "headset", "blackshark", "kraken", "barracuda", "nari", "hammerhead", "headphone", "buds", "airpods" };
            string[] pads = { "controller", "dualsense", "dualshock", "gamepad", "xbox", "joy-con", "wolverine" };
            foreach (string s in pads) if (n.Contains(s)) return Kind.Controller;
            foreach (string s in heads) if (n.Contains(s)) return Kind.Headset;
            foreach (string s in kbs) if (n.Contains(s)) return Kind.Keyboard;
            foreach (string s in mice) if (n.Contains(s)) return Kind.Mouse;
            return Kind.Other;
        }

        public static Color LevelColor(int pct)
        {
            if (pct < 0) return Color.FromArgb(140, 140, 140);
            if (pct < 20) return Color.FromArgb(255, 69, 58);   // iOS red
            if (pct < 50) return Color.FromArgb(255, 204, 0);   // iOS yellow
            return Color.FromArgb(48, 209, 88);                 // iOS green
        }

        // Lightning bolt outline in a 0..1 box, scaled into r.
        public static GraphicsPath Bolt(RectangleF r)
        {
            PointF[] u = {
                new PointF(0.62f, 0.00f), new PointF(0.10f, 0.58f), new PointF(0.45f, 0.58f),
                new PointF(0.36f, 1.00f), new PointF(0.90f, 0.40f), new PointF(0.55f, 0.40f) };
            var pts = new PointF[u.Length];
            for (int i = 0; i < u.Length; i++) pts[i] = new PointF(r.X + u[i].X * r.Width, r.Y + u[i].Y * r.Height);
            var path = new GraphicsPath();
            path.AddPolygon(pts);
            return path;
        }

        public static void Log(string msg)
        {
            try
            {
                string dir = Config.Folder;
                Directory.CreateDirectory(dir);
                string path = Path.Combine(dir, "log.txt");
                if (File.Exists(path) && new FileInfo(path).Length > 200000) File.Delete(path);
                File.AppendAllText(path, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + "  " + msg + Environment.NewLine);
            }
            catch { }
        }
    }

    // ------------------------------------------------------------------ config (rename / hide devices)
    static class Config
    {
        public static string Folder { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "BatteryTray"); } }
        public static string NamesFile { get { return Path.Combine(Folder, "names.txt"); } }
        static Dictionary<string, string> names = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        static DateTime loadedStamp = DateTime.MinValue;

        public static void EnsureFile()
        {
            try
            {
                Directory.CreateDirectory(Folder);
                if (!File.Exists(NamesFile))
                {
                    File.WriteAllText(NamesFile,
                        "# Rename or hide devices. One per line:  Name as shown=New name\r\n" +
                        "# Use a dash to hide a device:          Some Device=-\r\n" +
                        "# Two controllers with the same name show as \"Name 1\" and \"Name 2\"; rename those exact names.\r\n" +
                        "Wireless Controller=DualSense\r\n" +
                        "Wireless Controller 1=DualSense 1\r\n" +
                        "Wireless Controller 2=DualSense 2\r\n");
                }
            }
            catch { }
        }

        static void Reload()
        {
            try
            {
                if (!File.Exists(NamesFile)) return;
                DateTime stamp = File.GetLastWriteTimeUtc(NamesFile);
                if (stamp == loadedStamp) return;
                loadedStamp = stamp;
                var d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (string raw in File.ReadAllLines(NamesFile))
                {
                    string line = raw.Trim();
                    if (line.Length == 0 || line.StartsWith("#")) continue;
                    int eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    d[line.Substring(0, eq).Trim()] = line.Substring(eq + 1).Trim();
                }
                names = d;
            }
            catch { }
        }

        // returns null when the device should be hidden
        public static string Display(string name)
        {
            Reload();
            string v;
            if (names.TryGetValue(name, out v)) return v == "-" ? null : v;
            return name;
        }
    }

    // ------------------------------------------------------------------ source 1: Bluetooth (what Windows Settings shows)
    static class BluetoothReader
    {
        static Native.DEVPROPKEY BatteryKey = new Native.DEVPROPKEY("104EA319-6EE2-4701-BD47-8DDBF425BBE5", 2);
        static Native.DEVPROPKEY FriendlyName = new Native.DEVPROPKEY("a45c254e-df1c-4efd-8020-67d146a850e0", 14);
        static Native.DEVPROPKEY DeviceDesc = new Native.DEVPROPKEY("a45c254e-df1c-4efd-8020-67d146a850e0", 2);
        static Native.DEVPROPKEY ContainerId = new Native.DEVPROPKEY("8c7ed206-3f8a-4827-b3ab-ae9e1faefc6c", 2);

        static string GetString(IntPtr set, ref Native.SP_DEVINFO_DATA d, Native.DEVPROPKEY key)
        {
            byte[] buf = new byte[512];
            int type, req;
            if (!Native.SetupDiGetDeviceProperty(set, ref d, ref key, out type, buf, buf.Length, out req, 0)) return null;
            string s = Encoding.Unicode.GetString(buf, 0, Math.Min(req, buf.Length)).TrimEnd('\0');
            return s.Length == 0 ? null : s;
        }

        public static void Dump(StringBuilder sb)
        {
            IntPtr set = Native.SetupDiGetClassDevs(IntPtr.Zero, null, IntPtr.Zero, Native.DIGCF_ALLCLASSES | Native.DIGCF_PRESENT);
            if (set == IntPtr.Zero || set == new IntPtr(-1)) { sb.AppendLine("could not list devices"); return; }
            try
            {
                for (int i = 0; ; i++)
                {
                    var d = new Native.SP_DEVINFO_DATA();
                    d.cbSize = Marshal.SizeOf(typeof(Native.SP_DEVINFO_DATA));
                    if (!Native.SetupDiEnumDeviceInfo(set, i, ref d)) break;
                    byte[] b = new byte[4];
                    int type, req;
                    var key = BatteryKey;
                    if (!Native.SetupDiGetDeviceProperty(set, ref d, ref key, out type, b, b.Length, out req, 0)) continue;
                    int status = 0, problem = 0;
                    int cr = Native.CM_Get_DevNode_Status(out status, out problem, d.DevInst, 0);
                    string name = GetString(set, ref d, FriendlyName) ?? GetString(set, ref d, DeviceDesc) ?? "?";
                    sb.AppendLine(string.Format("\"{0}\" battery={1} type={2} cr={3} status={4:X} problem={5}", name, b[0], type, cr, status, problem));
                }
            }
            finally { Native.SetupDiDestroyDeviceInfoList(set); }
        }

        public static List<Reading> Read()
        {
            var byContainer = new Dictionary<string, Reading>();
            IntPtr set = Native.SetupDiGetClassDevs(IntPtr.Zero, null, IntPtr.Zero, Native.DIGCF_ALLCLASSES | Native.DIGCF_PRESENT);
            if (set == IntPtr.Zero || set == new IntPtr(-1)) return new List<Reading>();
            try
            {
                for (int i = 0; ; i++)
                {
                    var d = new Native.SP_DEVINFO_DATA();
                    d.cbSize = Marshal.SizeOf(typeof(Native.SP_DEVINFO_DATA));
                    if (!Native.SetupDiEnumDeviceInfo(set, i, ref d)) break;

                    byte[] b = new byte[4];
                    int type, req;
                    var key = BatteryKey;
                    if (!Native.SetupDiGetDeviceProperty(set, ref d, ref key, out type, b, b.Length, out req, 0)) continue;
                    int pct = b[0];
                    if (pct > 100) continue;

                    int status, problem;
                    if (Native.CM_Get_DevNode_Status(out status, out problem, d.DevInst, 0) != 0) continue;
                    if ((status & 0x8) == 0) continue; // not started = not connected right now

                    string name = GetString(set, ref d, FriendlyName) ?? GetString(set, ref d, DeviceDesc) ?? "Bluetooth device";
                    string container = null;
                    byte[] g = new byte[16];
                    var ck = ContainerId;
                    if (Native.SetupDiGetDeviceProperty(set, ref d, ref ck, out type, g, g.Length, out req, 0)) container = new Guid(g).ToString();
                    if (container == null) container = name;

                    Reading r;
                    if (byContainer.TryGetValue(container, out r))
                    {
                        // same physical device exposed twice; prefer the more specific (longer) name
                        if (name.Length > r.Name.Length && !name.StartsWith("Bluetooth")) r.Name = name;
                        continue;
                    }
                    r = new Reading();
                    r.Key = "bt:" + container;
                    r.Name = name;
                    r.Percent = pct;
                    r.Kind = Util.GuessKind(name);
                    r.Seen = DateTime.Now;
                    r.Ttl = TimeSpan.FromMinutes(2);
                    byContainer[container] = r;
                }
            }
            finally { Native.SetupDiDestroyDeviceInfoList(set); }
            return new List<Reading>(byContainer.Values);
        }
    }

    // ------------------------------------------------------------------ HID enumeration shared by Razer + YUNZII
    class HidInfo
    {
        public string Path;
        public ushort Vid, Pid, UsagePage, Usage;
        public int FeatureLen, InputLen;
        public string Product;
    }

    static class Hid
    {
        public static SafeFileHandle Open(string path)
        {
            // Mouse and keyboard collections are owned by Windows, so read/write access can fail.
            // Feature reports still work on a handle opened with no access rights.
            SafeFileHandle h = Native.CreateFile(path, Native.GENERIC_READ | Native.GENERIC_WRITE,
                Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE, IntPtr.Zero, Native.OPEN_EXISTING, 0, IntPtr.Zero);
            if (!h.IsInvalid) return h;
            h.Dispose();
            return Native.CreateFile(path, 0, Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE, IntPtr.Zero, Native.OPEN_EXISTING, 0, IntPtr.Zero);
        }

        public static List<HidInfo> Enumerate(Func<ushort, bool> vendorFilter)
        {
            var list = new List<HidInfo>();
            Guid hidGuid;
            Native.HidD_GetHidGuid(out hidGuid);
            IntPtr set = Native.SetupDiGetClassDevs(ref hidGuid, null, IntPtr.Zero, Native.DIGCF_PRESENT | Native.DIGCF_DEVICEINTERFACE);
            if (set == IntPtr.Zero || set == new IntPtr(-1)) return list;
            try
            {
                for (int i = 0; ; i++)
                {
                    var did = new Native.SP_DEVICE_INTERFACE_DATA();
                    did.cbSize = Marshal.SizeOf(typeof(Native.SP_DEVICE_INTERFACE_DATA));
                    if (!Native.SetupDiEnumDeviceInterfaces(set, IntPtr.Zero, ref hidGuid, i, ref did)) break;
                    int req;
                    Native.SetupDiGetDeviceInterfaceDetail(set, ref did, IntPtr.Zero, 0, out req, IntPtr.Zero);
                    if (req <= 0) continue;
                    IntPtr detail = Marshal.AllocHGlobal(req);
                    string path;
                    try
                    {
                        Marshal.WriteInt32(detail, IntPtr.Size == 8 ? 8 : 6);
                        if (!Native.SetupDiGetDeviceInterfaceDetail(set, ref did, detail, req, out req, IntPtr.Zero)) continue;
                        path = Marshal.PtrToStringUni(new IntPtr(detail.ToInt64() + 4));
                    }
                    finally { Marshal.FreeHGlobal(detail); }

                    // quick VID check from the path before opening anything
                    ushort vidFromPath = 0;
                    int vi = path.IndexOf("vid_", StringComparison.OrdinalIgnoreCase);
                    if (vi >= 0 && path.Length >= vi + 8)
                    {
                        try { vidFromPath = Convert.ToUInt16(path.Substring(vi + 4, 4), 16); } catch { }
                    }
                    if (vidFromPath != 0 && !vendorFilter(vidFromPath)) continue;

                    using (SafeFileHandle h = Native.CreateFile(path, 0, Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE, IntPtr.Zero, Native.OPEN_EXISTING, 0, IntPtr.Zero))
                    {
                        if (h.IsInvalid) continue;
                        var attr = new Native.HIDD_ATTRIBUTES();
                        attr.Size = Marshal.SizeOf(typeof(Native.HIDD_ATTRIBUTES));
                        if (!Native.HidD_GetAttributes(h, ref attr)) continue;
                        if (!vendorFilter(attr.VendorID)) continue;
                        IntPtr pd;
                        if (!Native.HidD_GetPreparsedData(h, out pd)) continue;
                        ushort[] caps = new ushort[32];
                        try { Native.HidP_GetCaps(pd, caps); }
                        finally { Native.HidD_FreePreparsedData(pd); }
                        var sb = new StringBuilder(128);
                        string product = Native.HidD_GetProductString(h, sb, 256) ? sb.ToString() : "";
                        var info = new HidInfo();
                        info.Path = path;
                        info.Vid = attr.VendorID;
                        info.Pid = attr.ProductID;
                        info.Usage = caps[0];
                        info.UsagePage = caps[1];
                        info.FeatureLen = caps[4];
                        info.InputLen = caps[2];
                        info.Product = product;
                        list.Add(info);
                    }
                }
            }
            finally { Native.SetupDiDestroyDeviceInfoList(set); }
            return list;
        }
    }

    // ------------------------------------------------------------------ source 2: Razer
    static class RazerReader
    {
        const ushort RazerVid = 0x1532;
        const int ReportLen = 91; // report id + 90 byte Razer packet
        static readonly byte[] TransactionIds = { 0x1F, 0x3F, 0xFF, 0x9F, 0x08 };
        static Dictionary<string, byte> knownTid = new Dictionary<string, byte>();

        // Sends one Razer command (class 0x07 = power) and returns the response, or null.
        public static byte[] Query(SafeFileHandle h, string devKey, byte commandId)
        {
            var tids = new List<byte>();
            byte cached;
            if (knownTid.TryGetValue(devKey, out cached)) tids.Add(cached);
            foreach (byte t in TransactionIds) if (!tids.Contains(t)) tids.Add(t);

            foreach (byte tid in tids)
            {
                byte[] req = new byte[ReportLen];
                req[2] = tid;       // transaction id
                req[6] = 0x02;      // data size
                req[7] = 0x07;      // command class: power
                req[8] = commandId; // 0x80 battery, 0x84 charging
                byte crc = 0;
                for (int i = 3; i < 89; i++) crc ^= req[i];
                req[89] = crc;
                if (!Native.HidD_SetFeature(h, req, req.Length)) continue;

                for (int attempt = 0; attempt < 6; attempt++)
                {
                    Thread.Sleep(60);
                    byte[] resp = new byte[ReportLen];
                    if (!Native.HidD_GetFeature(h, resp, resp.Length)) break;
                    byte status = resp[1];
                    if (status == 0x01) continue; // busy, ask again
                    if (status == 0x02 && resp[7] == 0x07 && resp[8] == commandId)
                    {
                        knownTid[devKey] = tid;
                        return resp;
                    }
                    break; // wrong transaction id / not supported: try the next one
                }
            }
            return null;
        }

        public static List<Reading> Read(List<HidInfo> all)
        {
            var results = new List<Reading>();
            var done = new HashSet<string>();
            foreach (HidInfo info in all)
            {
                if (info.Vid != RazerVid || info.FeatureLen != ReportLen) continue;
                string key = "razer:" + info.Pid.ToString("X4");
                if (done.Contains(key)) continue;
                try
                {
                    using (SafeFileHandle h = Hid.Open(info.Path))
                    {
                        if (h.IsInvalid) continue;
                        byte[] bat = Query(h, key, 0x80);
                        if (bat == null) continue;
                        done.Add(key);
                        int raw = bat[10];
                        byte[] chg = Query(h, key, 0x84);
                        bool charging = chg != null && chg[10] == 1;
                        string name = info.Product.Length > 0 ? info.Product : "Razer device";
                        var r = new Reading();
                        r.Key = key;
                        r.Name = name;
                        r.Charging = charging;
                        r.Kind = Util.GuessKind(name);
                        r.Seen = DateTime.Now;
                        r.Ttl = TimeSpan.FromMinutes(20);
                        if (raw == 0 && !charging) { r.Percent = -1; r.Stale = true; } // asleep: keep last known value
                        else r.Percent = (int)Math.Round(raw * 100.0 / 255.0);
                        results.Add(r);
                    }
                }
                catch (Exception ex) { Util.Log("Razer " + info.Product + ": " + ex.Message); }
            }
            return results;
        }
    }

    // ------------------------------------------------------------------ source 4: DualSense controllers (USB or Bluetooth)
    static class DualSenseReader
    {
        const ushort SonyVid = 0x054C;
        const uint FILE_FLAG_OVERLAPPED = 0x40000000;

        static bool IsDualSense(HidInfo i)
        {
            return i.Vid == SonyVid && (i.Pid == 0x0CE6 || i.Pid == 0x0DF2) && i.UsagePage == 0x0001 && i.Usage == 0x0005 && i.InputLen > 0;
        }

        static int ReadOne(FileStream fs, SafeFileHandle h, byte[] buf, int timeoutMs)
        {
            IAsyncResult ar = fs.BeginRead(buf, 0, buf.Length, null, null);
            if (!ar.AsyncWaitHandle.WaitOne(timeoutMs))
            {
                Native.CancelIoEx(h, IntPtr.Zero);
                try { fs.EndRead(ar); } catch { }
                return 0;
            }
            return fs.EndRead(ar);
        }

        // Returns the controller's status byte (low nibble = level, high nibble = charge state), or -1.
        static int ReadStatus(HidInfo info, out string how)
        {
            how = "";
            SafeFileHandle h = Native.CreateFile(info.Path, Native.GENERIC_READ | Native.GENERIC_WRITE,
                Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE, IntPtr.Zero, Native.OPEN_EXISTING, FILE_FLAG_OVERLAPPED, IntPtr.Zero);
            if (h.IsInvalid)
            {
                h.Dispose();
                how = "could not open (another app may have it exclusively)";
                return -1;
            }
            using (h)
            using (var fs = new FileStream(h, FileAccess.Read, 1, true))
            {
                bool askedForFullReports = false;
                for (int i = 0; i < 12; i++)
                {
                    byte[] buf = new byte[info.InputLen];
                    int n = ReadOne(fs, h, buf, 400);
                    if (n > 0 && buf[0] == 0x01 && info.InputLen == 64) { how = "usb"; return buf[53]; }
                    if (n > 0 && buf[0] == 0x31 && info.InputLen >= 78) { how = "bluetooth"; return buf[54]; }
                    if (!askedForFullReports)
                    {
                        // Over Bluetooth the controller starts in a basic mode without battery data.
                        // Reading feature report 0x05 switches it to full reports, the same thing Steam and DS4Windows do.
                        askedForFullReports = true;
                        if (info.FeatureLen > 0)
                        {
                            byte[] f = new byte[info.FeatureLen];
                            f[0] = 0x05;
                            Native.HidD_GetFeature(h, f, f.Length);
                        }
                    }
                }
                how = "no battery report seen";
                return -1;
            }
        }

        public static List<Reading> Read(List<HidInfo> all, StringBuilder diag)
        {
            var results = new List<Reading>();
            foreach (HidInfo info in all)
            {
                if (!IsDualSense(info)) continue;
                string how;
                int status = -1;
                try { status = ReadStatus(info, out how); }
                catch (Exception ex) { how = "error " + ex.Message; }
                if (diag != null) diag.AppendLine(string.Format("{0:X4} in={1} feat={2}: {3} status={4}", info.Pid, info.InputLen, info.FeatureLen, how, status < 0 ? "none" : status.ToString("X2")));
                if (status < 0) continue;

                int level = status & 0x0F;
                int state = (status >> 4) & 0x0F;
                var r = new Reading();
                if (state == 0x0 || state == 0x1) { r.Percent = Math.Min(level * 10 + 5, 100); r.Charging = state == 0x1; }
                else if (state == 0x2) { r.Percent = 100; }
                else continue;
                r.Key = "ds:" + info.Path.ToLowerInvariant();
                r.Name = info.Pid == 0x0DF2 ? "DualSense Edge" : "DualSense";
                r.Kind = Kind.Controller;
                r.Seen = DateTime.Now;
                r.Ttl = TimeSpan.FromMinutes(3);
                results.Add(r);
            }
            return results;
        }
    }

    // ------------------------------------------------------------------ source 3: YUNZII 2.4 GHz receiver
    static class YunziiReader
    {
        // VID/PID pairs of the 2.4 GHz receivers the YUNZII Driver talks to (taken from the driver).
        static readonly uint[] Dongles = {
            0x31514011,0x31514014,0x31514017,0x31514021,0x31514027,0x3151402D,0x31514038,0x31515006,0x31515007,0x31515008,
            0x31515020,0x31515026,0x3151502B,0x31515031,0x31515037,0x31515038,0x3151503D,0x3151503F,0x31515040,0x31515042,
            0x31515045,0x3151504B,0x3151504E,0x31515050,0x31515055,0x31515052,0x3151505A,0x31515072,0x39AB7001,0x25AA2008,
            0x25AA4008,0x25AA4018,0x342DE3E0,0x342DE3E1,0x342DE3E2,0x342DE3E6,0x342DE3E7,0x342DE3E8,0x342DE3F5,0x342DE3F6,
            0x342DE3F7,0x342DE3FB,0x342DE3FC,0x342DE3FD,0x374AA205,0x374AA217,0x374AA220,0x374AA223,0x374AA226,0x374AA229,
            0x374AA234,0x374AA237,0x374AA251,0x374AA263,0x374AA268,0x374AA311,0x374AA314,0x374AA319,0x374AA322,0x374AA329,
            0x374AA355,0x374AA364,0x347AA302,0x347AA305,0x0DB0197E,0x39AB9019,0x379A1804,0x379A1807,0x38A90002,0x145F0376,
            0x145F038D,0x145F03B5,0x145F03B6,0x38EE0000,0x38EE0002,0x391D1A04,0x391D1A0E,0x391D1A08,0x391D1A13,0x391D1A25,
            0x391D1A2B,0x391D2A07,0x391D1A34,0x0DB08E9A,0x391D2A05,0x14A5C045,0x38EE0039 };

        public static bool IsVendor(ushort vid)
        {
            foreach (uint d in Dongles) if ((d >> 16) == vid) return true;
            return false;
        }

        public static bool IsDongle(HidInfo i)
        {
            uint id = ((uint)i.Vid << 16) | i.Pid;
            if (Array.IndexOf(Dongles, id) < 0) return false;
            return i.UsagePage == 0xFFFF && i.Usage == 2 && i.FeatureLen >= 10;
        }

        public static List<Reading> Read(List<HidInfo> all)
        {
            var results = new List<Reading>();
            foreach (HidInfo info in all)
            {
                if (!IsDongle(info)) continue;
                try
                {
                    using (SafeFileHandle h = Hid.Open(info.Path))
                    {
                        if (h.IsInvalid) continue;
                        byte[] data = null;
                        for (int attempt = 0; attempt < 3 && data == null; attempt++)
                        {
                            byte[] req = new byte[info.FeatureLen];
                            req[1] = 0xF7; // "receiver status" command
                            if (!Native.HidD_SetFeature(h, req, req.Length)) { Thread.Sleep(50); continue; }
                            Thread.Sleep(15);
                            byte[] resp = new byte[info.FeatureLen];
                            if (!Native.HidD_GetFeature(h, resp, resp.Length)) { Thread.Sleep(50); continue; }
                            byte[] d = new byte[resp.Length - 1];
                            Array.Copy(resp, 1, d, 0, d.Length);
                            int t = d[6];
                            if ((t >= 1 && t <= 3) && d[1] <= 100 && d[2] <= 100) data = d;
                            else Thread.Sleep(50);
                        }
                        if (data == null) continue;
                        int type = data[6];
                        string tag = info.Vid.ToString("X4") + info.Pid.ToString("X4");
                        if (type == 1 || type == 3)
                        {
                            var r = new Reading();
                            r.Key = "yunzii-kb:" + tag;
                            r.Name = "YUNZII keyboard";
                            r.Kind = Kind.Keyboard;
                            r.Seen = DateTime.Now;
                            r.Ttl = TimeSpan.FromMinutes(20);
                            if (data[3] == 0) r.Percent = data[1]; else { r.Percent = -1; r.Stale = true; }
                            results.Add(r);
                        }
                        if (type == 2 || type == 3)
                        {
                            var r = new Reading();
                            r.Key = "yunzii-mouse:" + tag;
                            r.Name = "YUNZII mouse";
                            r.Kind = Kind.Mouse;
                            r.Seen = DateTime.Now;
                            r.Ttl = TimeSpan.FromMinutes(20);
                            if (data[4] == 0) r.Percent = data[2]; else { r.Percent = -1; r.Stale = true; }
                            results.Add(r);
                        }
                    }
                }
                catch (Exception ex) { Util.Log("YUNZII: " + ex.Message); }
            }
            return results;
        }
    }

    // ------------------------------------------------------------------ diagnostics (writes %APPDATA%\BatteryTray\diag.txt)
    static class Diagnostics
    {
        static string Hex(byte[] b, int start, int count)
        {
            var sb = new StringBuilder();
            for (int i = start; i < Math.Min(b.Length, start + count); i++) sb.Append(b[i].ToString("X2")).Append(' ');
            return sb.ToString().Trim();
        }

        public static void Write()
        {
            var sb = new StringBuilder();
            sb.AppendLine("BatteryTray diagnostics " + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"));
            sb.AppendLine();
            sb.AppendLine("== Devices with a Windows battery value (what Settings shows)");
            try { BluetoothReader.Dump(sb); } catch (Exception ex) { sb.AppendLine("error: " + ex.Message); }

            sb.AppendLine();
            sb.AppendLine("== HID collections (vid pid usagePage usage featureLen product)");
            List<HidInfo> all = new List<HidInfo>();
            try { all = Hid.Enumerate(delegate (ushort v) { return true; }); } catch (Exception ex) { sb.AppendLine("error: " + ex.Message); }
            foreach (HidInfo h in all)
            {
                string mi = "";
                int p = h.Path.IndexOf("mi_", StringComparison.OrdinalIgnoreCase);
                if (p >= 0 && h.Path.Length >= p + 5) mi = " mi=" + h.Path.Substring(p + 3, 2);
                sb.AppendLine(string.Format("{0:X4} {1:X4} page={2:X4} usage={3:X4} in={4} feat={5}{6} \"{7}\"", h.Vid, h.Pid, h.UsagePage, h.Usage, h.InputLen, h.FeatureLen, mi, h.Product));
            }

            sb.AppendLine();
            sb.AppendLine("== DualSense probes");
            try { DualSenseReader.Read(all, sb); } catch (Exception ex) { sb.AppendLine("error: " + ex.Message); }

            sb.AppendLine();
            sb.AppendLine("== Razer headset read-only probe (feature report 0, nothing is sent)");
            foreach (HidInfo h in all)
            {
                if (h.Vid != 0x1532 || h.FeatureLen == 0 || h.FeatureLen == 91) continue;
                try
                {
                    using (SafeFileHandle fh = Hid.Open(h.Path))
                    {
                        byte[] resp = new byte[h.FeatureLen];
                        bool got = Native.HidD_GetFeature(fh, resp, resp.Length);
                        sb.AppendLine(string.Format("{0:X4} page={1:X4} feat={2}: got={3}({4}) {5}", h.Pid, h.UsagePage, h.FeatureLen, got, Marshal.GetLastWin32Error(), Hex(resp, 0, 24)));
                    }
                }
                catch (Exception ex) { sb.AppendLine(h.Pid.ToString("X4") + ": error " + ex.Message); }
            }

            sb.AppendLine();
            sb.AppendLine("== Razer probes");
            foreach (HidInfo h in all)
            {
                if (h.Vid != 0x1532) continue;
                if (h.FeatureLen != 91) { sb.AppendLine(string.Format("{0:X4} page={1:X4} usage={2:X4} feat={3}: skipped (not a 91 byte control collection)", h.Pid, h.UsagePage, h.Usage, h.FeatureLen)); continue; }
                try
                {
                    using (SafeFileHandle fh = Hid.Open(h.Path))
                    {
                        byte[] r = fh.IsInvalid ? null : RazerReader.Query(fh, "diag:" + h.Path, 0x80);
                        sb.AppendLine(string.Format("{0:X4} \"{1}\": {2}", h.Pid, h.Product, r == null ? "no answer" : "answer " + Hex(r, 0, 12)));
                    }
                }
                catch (Exception ex) { sb.AppendLine(h.Pid.ToString("X4") + ": error " + ex.Message); }
            }

            sb.AppendLine();
            sb.AppendLine("== YUNZII receiver probes");
            foreach (HidInfo h in all)
            {
                if (!YunziiReader.IsVendor(h.Vid)) continue;
                bool dongle = YunziiReader.IsDongle(h);
                string line = string.Format("{0:X4} {1:X4} page={2:X4} usage={3:X4} feat={4} \"{5}\" dongle={6}", h.Vid, h.Pid, h.UsagePage, h.Usage, h.FeatureLen, h.Product, dongle);
                if (dongle)
                {
                    try
                    {
                        using (SafeFileHandle fh = Hid.Open(h.Path))
                        {
                            byte[] req = new byte[h.FeatureLen];
                            req[1] = 0xF7;
                            bool sent = Native.HidD_SetFeature(fh, req, req.Length);
                            int err1 = Marshal.GetLastWin32Error();
                            Thread.Sleep(20);
                            byte[] resp = new byte[h.FeatureLen];
                            bool got = Native.HidD_GetFeature(fh, resp, resp.Length);
                            int err2 = Marshal.GetLastWin32Error();
                            line += string.Format(" sent={0}({1}) got={2}({3}) resp={4}", sent, err1, got, err2, Hex(resp, 0, 12));
                        }
                    }
                    catch (Exception ex) { line += " error " + ex.Message; }
                }
                sb.AppendLine(line);
            }

            try
            {
                Directory.CreateDirectory(Config.Folder);
                File.WriteAllText(Path.Combine(Config.Folder, "diag.txt"), sb.ToString());
            }
            catch { }
        }
    }

    // ------------------------------------------------------------------ popup panel
    class Popup : Form
    {
        List<Reading> items = new List<Reading>();
        DateTime updated = DateTime.MinValue;
        float s = 1f;
        Font titleFont, nameFont, smallFont, pctFont, glyphFont;
        public DateTime LastHidden = DateTime.MinValue;
        bool blur = false;        // true when Windows is blurring what is behind the panel
        bool closeHover = false;

        // ---- glass look, tweak these to taste (0-255) ----
        const int GlassDarkTint = 40;     // dark wash under the content: higher = darker, easier to read
        const int GlassSheenTop = 30;     // white sheen at the top, fading down
        const int GlassEdgeBright = 160;  // brightness of the lit edge at the top left

        public Popup()
        {
            FormBorderStyle = FormBorderStyle.None;
            ShowInTaskbar = false;
            TopMost = true;
            StartPosition = FormStartPosition.Manual;
            using (Graphics g = Graphics.FromHwnd(IntPtr.Zero)) s = g.DpiX / 96f;
            titleFont = new Font("Segoe UI Semibold", 10.5f);
            nameFont = new Font("Segoe UI", 9.75f);
            smallFont = new Font("Segoe UI", 8.25f);
            pctFont = new Font("Segoe UI Semibold", 9.75f);
            FontFamily fam = null;
            foreach (FontFamily f in FontFamily.Families)
            {
                if (f.Name == "Segoe Fluent Icons") { fam = f; break; }
                if (f.Name == "Segoe MDL2 Assets") fam = f;
            }
            glyphFont = new Font(fam ?? FontFamily.GenericSansSerif, 13f);
        }

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.ExStyle |= 0x80;      // tool window: never in Alt+Tab
                cp.ExStyle |= 0x80000;   // layered: we hand Windows a picture with real transparency
                return cp;
            }
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            blur = EnableBlur();
        }

        bool EnableBlur()
        {
            var accent = new Native.ACCENT_POLICY();
            accent.AccentState = 3; // ACCENT_ENABLE_BLURBEHIND: plain blur, no gray layer
            int size = Marshal.SizeOf(typeof(Native.ACCENT_POLICY));
            IntPtr ptr = Marshal.AllocHGlobal(size);
            try
            {
                Marshal.StructureToPtr(accent, ptr, false);
                var data = new Native.WINCOMPATTRDATA();
                data.Attribute = 19; // WCA_ACCENT_POLICY
                data.Data = ptr;
                data.SizeOfData = size;
                return Native.SetWindowCompositionAttribute(Handle, ref data) != 0;
            }
            catch { return false; }
            finally { Marshal.FreeHGlobal(ptr); }
        }

        // WinForms never paints this window; Render() pushes our own picture instead.
        protected override void OnPaintBackground(PaintEventArgs e) { }
        protected override void OnPaint(PaintEventArgs e) { }

        protected override void OnDeactivate(EventArgs e)
        {
            base.OnDeactivate(e);
            HideNow();
        }

        void HideNow()
        {
            Hide();
            LastHidden = DateTime.Now;
            closeHover = false;
        }

        protected override bool ProcessCmdKey(ref Message msg, Keys keyData)
        {
            if (keyData == Keys.Escape) { HideNow(); return true; }
            return base.ProcessCmdKey(ref msg, keyData);
        }

        int Px(float v) { return (int)Math.Round(v * s); }

        Rectangle CloseRect
        {
            get { int d = Px(26); return new Rectangle(Width - Px(12) - d, Px(11), d, d); }
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            bool h = CloseRect.Contains(e.Location);
            if (h != closeHover) { closeHover = h; Render(); }
            Cursor = h ? Cursors.Hand : Cursors.Default;
        }

        protected override void OnMouseLeave(EventArgs e)
        {
            base.OnMouseLeave(e);
            if (closeHover) { closeHover = false; Render(); }
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            if (e.Button == MouseButtons.Left && CloseRect.Contains(e.Location)) HideNow();
        }

        public void SetItems(List<Reading> list, DateTime when)
        {
            items = list;
            updated = when;
            int rows = Math.Max(1, items.Count);
            Size = new Size(Px(300), Px(52) + rows * Px(50) + Px(14));
            if (Visible) Render();
        }

        // anchor = the tray icon, or the whole "show hidden icons" flyout when the icon lives there
        public void ShowNear(Rectangle anchor)
        {
            Point mid = new Point(anchor.Left + anchor.Width / 2, anchor.Top + anchor.Height / 2);
            Screen scr = Screen.FromPoint(mid);
            Rectangle wa = scr.WorkingArea, b = scr.Bounds;
            int gap = Px(10);
            int x, y;
            if (wa.Bottom < b.Bottom)          // taskbar at the bottom (normal)
            {
                x = mid.X - Width / 2;
                y = anchor.Top - Height - gap;
                if (y < wa.Top + gap)          // no room above: sit beside the flyout instead
                {
                    y = wa.Bottom - Height - gap;
                    x = anchor.Left - Width - gap;
                }
            }
            else if (wa.Top > b.Top)           // taskbar at the top
            {
                x = mid.X - Width / 2;
                y = anchor.Bottom + gap;
                if (y + Height > wa.Bottom - gap) { y = wa.Top + gap; x = anchor.Left - Width - gap; }
            }
            else if (wa.Left > b.Left)         // taskbar on the left
            {
                x = anchor.Right + gap; y = mid.Y - Height / 2;
            }
            else                               // taskbar on the right
            {
                x = anchor.Left - Width - gap; y = mid.Y - Height / 2;
            }
            x = Math.Max(wa.Left + gap, Math.Min(x, wa.Right - Width - gap));
            y = Math.Max(wa.Top + gap, Math.Min(y, wa.Bottom - Height - gap));
            Location = new Point(x, y);
            Render();
            Show();
            Activate();
        }

        static string Glyph(Kind k)
        {
            switch (k)
            {
                case Kind.Mouse: return "";
                case Kind.Keyboard: return "";
                case Kind.Controller: return "";
                case Kind.Headset: return "";
                default: return "";
            }
        }

        static GraphicsPath Rounded(RectangleF r, float rad)
        {
            var p = new GraphicsPath();
            float d = rad * 2;
            if (d > r.Height) d = r.Height;
            if (d > r.Width) d = r.Width;
            if (d <= 0) { p.AddRectangle(r); return p; }
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        void DrawText(Graphics g, string t, Font f, Color c, RectangleF r, StringFormat sf)
        {
            // faint shadow keeps text readable over bright wallpapers
            using (var sb = new SolidBrush(Color.FromArgb(c.A / 2, 0, 0, 0)))
                g.DrawString(t, f, sb, new RectangleF(r.X, r.Y + Math.Max(1f, s), r.Width, r.Height), sf);
            using (var b = new SolidBrush(c)) g.DrawString(t, f, b, r, sf);
        }

        static RectangleF At(float x, float y) { return new RectangleF(x, y, 4000, 400); }

        // ---------------------------------------------------------- drawing
        void Render()
        {
            if (Width <= 0 || Height <= 0) return;
            IntPtr hwnd = Handle; // makes sure the window exists
            using (var bmp = new Bitmap(Width, Height, System.Drawing.Imaging.PixelFormat.Format32bppArgb))
            {
                using (Graphics g = Graphics.FromImage(bmp))
                {
                    g.Clear(Color.Transparent);
                    Draw(g, Width, Height);
                }
                Push(hwnd, bmp);
            }
            if (blur)
            {
                // clip the blur to the rounded shape
                using (var path = Rounded(new RectangleF(0, 0, Width, Height), Px(10)))
                {
                    Region old = Region;
                    Region = new Region(path);
                    if (old != null) old.Dispose();
                }
            }
        }

        void Push(IntPtr hwnd, Bitmap bmp)
        {
            IntPtr screenDc = Native.GetDC(IntPtr.Zero);
            IntPtr memDc = Native.CreateCompatibleDC(screenDc);
            IntPtr hBmp = IntPtr.Zero, oldBmp = IntPtr.Zero;
            try
            {
                hBmp = bmp.GetHbitmap(Color.FromArgb(0));
                oldBmp = Native.SelectObject(memDc, hBmp);
                var size = new Native.SIZE { cx = bmp.Width, cy = bmp.Height };
                var src = new Native.POINT { x = 0, y = 0 };
                var dst = new Native.POINT { x = Left, y = Top };
                var blend = new Native.BLENDFUNCTION { BlendOp = 0, BlendFlags = 0, SourceConstantAlpha = 255, AlphaFormat = 1 };
                Native.UpdateLayeredWindow(hwnd, screenDc, ref dst, ref size, memDc, ref src, 0, ref blend, 2);
            }
            finally
            {
                Native.ReleaseDC(IntPtr.Zero, screenDc);
                if (hBmp != IntPtr.Zero) { Native.SelectObject(memDc, oldBmp); Native.DeleteObject(hBmp); }
                Native.DeleteDC(memDc);
            }
        }

        void Draw(Graphics g, int w, int h)
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;

            // ---- glass body
            float radius = Px(10);
            using (var shape = Rounded(new RectangleF(0, 0, w, h), radius))
            {
                if (blur)
                {
                    using (var b = new SolidBrush(Color.FromArgb(GlassDarkTint, 0, 0, 0))) g.FillPath(b, shape);
                    using (var sheen = new LinearGradientBrush(new Rectangle(0, 0, w, h + 1),
                               Color.FromArgb(GlassSheenTop, 255, 255, 255), Color.FromArgb(4, 255, 255, 255), LinearGradientMode.Vertical))
                        g.FillPath(sheen, shape);
                }
                else
                {
                    using (var b = new SolidBrush(Color.FromArgb(242, 32, 32, 32))) g.FillPath(b, shape);
                }
            }
            // specular edge: bright at the top left, fading toward the bottom right
            using (var edgeBrush = new LinearGradientBrush(new Rectangle(0, 0, w + 1, h + 1),
                       Color.FromArgb(blur ? GlassEdgeBright : 70, 255, 255, 255), Color.FromArgb(blur ? 30 : 20, 255, 255, 255), LinearGradientMode.ForwardDiagonal))
            using (var pen = new Pen(edgeBrush, Math.Max(1f, s)))
            using (var edge = Rounded(new RectangleF(0.5f * s, 0.5f * s, w - 1.5f * s, h - 1.5f * s), radius - 0.5f))
                g.DrawPath(pen, edge);

            Color fg = Color.FromArgb(250, 255, 255, 255);
            Color dim = Color.FromArgb(200, 255, 255, 255);
            Color track = Color.FromArgb(blur ? 50 : 40, 255, 255, 255);

            DrawText(g, "Battery", titleFont, fg, At(Px(16), Px(14)), null);

            // ---- close button
            Rectangle cr = CloseRect;
            float ccx = cr.X + cr.Width / 2f, ccy = cr.Y + cr.Height / 2f, arm = Px(4.5f);
            if (closeHover)
                using (var b = new SolidBrush(Color.FromArgb(240, 255, 255, 255))) g.FillEllipse(b, cr);
            using (var pen = new Pen(closeHover ? Color.FromArgb(255, 30, 30, 30) : dim, Math.Max(1.4f, 1.6f * s)))
            {
                pen.StartCap = LineCap.Round; pen.EndCap = LineCap.Round;
                g.DrawLine(pen, ccx - arm, ccy - arm, ccx + arm, ccy + arm);
                g.DrawLine(pen, ccx - arm, ccy + arm, ccx + arm, ccy - arm);
            }

            float y = Px(52);
            if (items.Count == 0)
            {
                DrawText(g, updated == DateTime.MinValue ? "Looking for devices..." : "No devices reporting a battery right now.", nameFont, dim, At(Px(16), y + Px(14)), null);
                return;
            }

            foreach (Reading r in items)
            {
                Color c = Util.LevelColor(r.Stale ? -1 : r.Percent);
                DrawText(g, Glyph(r.Kind), glyphFont, dim, At(Px(14), y + Px(9)), null);
                if (r.Charging)
                {
                    // small bolt badge at the bottom right of the device icon
                    float cx = Px(36), cy = y + Px(32), rad = Px(7);
                    using (var b = new SolidBrush(Color.FromArgb(200, 22, 22, 22))) g.FillEllipse(b, cx - rad, cy - rad, rad * 2, rad * 2);
                    using (var path = Util.Bolt(new RectangleF(cx - Px(4), cy - Px(5.5f), Px(8), Px(11))))
                    using (var b = new SolidBrush(Util.LevelColor(100))) g.FillPath(b, path);
                }
                float textX = Px(50);
                float right = w - Px(16);

                string pct = r.Percent < 0 ? "--" : r.Percent + "%";
                SizeF psz = g.MeasureString(pct, pctFont);
                DrawText(g, pct, pctFont, r.Stale ? dim : fg, At(right - psz.Width, y + Px(6)), null);

                string sub = r.Stale ? "asleep, last seen " + r.Seen.ToString("h:mm tt") : null;
                using (var sf = new StringFormat { Trimming = StringTrimming.EllipsisCharacter, FormatFlags = StringFormatFlags.NoWrap })
                    DrawText(g, r.Name, nameFont, fg, new RectangleF(textX, y + Px(6), right - psz.Width - textX - Px(6), Px(22)), sf);
                if (sub != null) DrawText(g, sub, smallFont, dim, At(textX + g.MeasureString(r.Name, nameFont).Width + Px(2), y + Px(8)), null);

                RectangleF bar = new RectangleF(textX + Px(2), y + Px(31), right - textX - Px(2), Px(6));
                using (var p = Rounded(bar, Px(3))) using (var b = new SolidBrush(track)) g.FillPath(b, p);
                if (r.Percent > 0)
                {
                    RectangleF fill = new RectangleF(bar.X, bar.Y, Math.Max(bar.Height, bar.Width * r.Percent / 100f), bar.Height);
                    using (var p = Rounded(fill, Px(3))) using (var b = new SolidBrush(c)) g.FillPath(b, p);
                }
                y += Px(50);
            }
        }
    }

    // ------------------------------------------------------------------ tray app
    class TrayApp : ApplicationContext
    {
        const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
        const string AppName = "BatteryTray";

        NotifyIcon tray;
        Popup popup;
        Control ui;
        System.Threading.Timer timer;
        int busy = 0;
        int tick = 0;
        Dictionary<string, Reading> cache = new Dictionary<string, Reading>();
        HashSet<string> warned = new HashSet<string>();
        ToolStripMenuItem startupItem;
        IntPtr lastIcon = IntPtr.Zero;

        public TrayApp()
        {
            Config.EnsureFile();
            ui = new Control();
            ui.CreateControl();
            popup = new Popup();

            var menu = new ContextMenuStrip();
            menu.Items.Add("Refresh now", null, delegate { ForcePoll(); });
            startupItem = new ToolStripMenuItem("Start with Windows", null, delegate { ToggleStartup(); });
            startupItem.Checked = IsStartupEnabled();
            menu.Items.Add(startupItem);
            menu.Items.Add("Rename or hide devices...", null, delegate { try { Process.Start("notepad.exe", "\"" + Config.NamesFile + "\""); } catch { } });
            menu.Items.Add("Save diagnostics", null, delegate { diagDone = false; ForcePoll(); });
            menu.Items.Add(new ToolStripSeparator());
            menu.Items.Add("Exit", null, delegate { ExitThread(); });

            tray = new NotifyIcon();
            tray.ContextMenuStrip = menu;
            tray.Text = "Battery: checking...";
            SetIcon(-1, false);
            tray.Visible = true;
            tray.MouseUp += delegate (object sender, MouseEventArgs e)
            {
                if (e.Button != MouseButtons.Left) return;
                if (popup.Visible) { popup.Hide(); return; }
                if ((DateTime.Now - popup.LastHidden).TotalMilliseconds < 300) return; // click that just closed it
                popup.SetItems(Sorted(), lastUpdate);
                popup.ShowNear(TrayAnchor());
            };

            timer = new System.Threading.Timer(Poll, null, 500, 60000);
        }

        DateTime lastUpdate = DateTime.MinValue;
        bool diagDone = false;

        void ForcePoll()
        {
            tick = 0;
            ThreadPool.QueueUserWorkItem(Poll);
        }

        void Poll(object state)
        {
            if (Interlocked.Exchange(ref busy, 1) == 1) return;
            try
            {
                if (!diagDone) { diagDone = true; try { Diagnostics.Write(); } catch { } }
                var fresh = new List<Reading>();
                try { fresh.AddRange(BluetoothReader.Read()); } catch (Exception ex) { Util.Log("Bluetooth: " + ex.Message); }

                try
                {
                    List<HidInfo> hids = Hid.Enumerate(delegate (ushort vid) { return vid == 0x1532 || vid == 0x054C || YunziiReader.IsVendor(vid); });
                    fresh.AddRange(DualSenseReader.Read(hids, null)); // every minute, it is instant
                    if (tick % 2 == 0)
                    {
                        // Razer and YUNZII every 2 minutes (they are slower to answer)
                        fresh.AddRange(RazerReader.Read(hids));
                        fresh.AddRange(YunziiReader.Read(hids));
                    }
                }
                catch (Exception ex) { Util.Log("HID: " + ex.Message); }
                tick++;
                ui.BeginInvoke((MethodInvoker)delegate { Apply(fresh); });
            }
            finally { Interlocked.Exchange(ref busy, 0); }
        }

        void Apply(List<Reading> fresh)
        {
            DateTime now = DateTime.Now;
            var seenBt = new HashSet<string>();
            foreach (Reading r in fresh)
            {
                if (r.Key.StartsWith("bt:")) seenBt.Add(r.Key);
                Reading old;
                if (r.Stale && cache.TryGetValue(r.Key, out old) && old.Percent >= 0)
                {
                    old.Stale = true; // keep last known number, just mark it
                    continue;
                }
                cache[r.Key] = r;
            }
            var remove = new List<string>();
            foreach (var kv in cache)
            {
                bool expired = now - kv.Value.Seen > kv.Value.Ttl;
                bool btGone = kv.Key.StartsWith("bt:") && !seenBt.Contains(kv.Key);
                if (expired || btGone) remove.Add(kv.Key);
            }
            foreach (string k in remove) cache.Remove(k);

            lastUpdate = now;
            List<Reading> list = Sorted();

            int lowest = -1;
            bool lowestCharging = false;
            var tip = new StringBuilder();
            foreach (Reading r in list)
            {
                if (!r.Stale && r.Percent >= 0 && (lowest < 0 || r.Percent < lowest)) { lowest = r.Percent; lowestCharging = r.Charging; }
                string part = ShortName(r.Name) + " " + (r.Percent < 0 ? "--" : r.Percent + "%");
                if (tip.Length + part.Length + 2 <= 63) { if (tip.Length > 0) tip.Append(", "); tip.Append(part); }

                // one low battery warning per device, reset after it is charged again
                if (!r.Stale && r.Percent >= 0)
                {
                    if (r.Percent <= 15 && !r.Charging && !warned.Contains(r.Key))
                    {
                        warned.Add(r.Key);
                        tray.ShowBalloonTip(6000, "Low battery", r.Name + " is at " + r.Percent + "%", ToolTipIcon.Warning);
                    }
                    else if (r.Percent >= 30) warned.Remove(r.Key);
                }
            }
            tray.Text = tip.Length > 0 ? tip.ToString() : "No battery devices found";
            SetIcon(lowest, lowestCharging);
            if (popup.Visible) popup.SetItems(list, lastUpdate);
            try { Native.EmptyWorkingSet(Process.GetCurrentProcess().Handle); } catch { }
        }

        static string ShortName(string n)
        {
            if (n.StartsWith("Razer ")) n = n.Substring(6);
            return n.Length > 18 ? n.Substring(0, 17) + "." : n;
        }

        List<Reading> Sorted()
        {
            var list = new List<Reading>();
            var counts = new Dictionary<string, int>();
            foreach (Reading r in cache.Values) { int c; counts.TryGetValue(r.Name, out c); counts[r.Name] = c + 1; }
            var idx = new Dictionary<string, int>();
            var raw = new List<Reading>(cache.Values);
            raw.Sort(delegate (Reading a, Reading b) { return string.Compare(a.Key, b.Key, StringComparison.Ordinal); });
            foreach (Reading r in raw)
            {
                string baseName = r.Name;
                if (counts[baseName] > 1) { int i; idx.TryGetValue(baseName, out i); i++; idx[baseName] = i; baseName = baseName + " " + i; }
                string shown = Config.Display(baseName);
                if (shown == null) continue;
                var copy = new Reading();
                copy.Key = r.Key; copy.Name = shown; copy.Percent = r.Percent; copy.Charging = r.Charging;
                copy.Stale = r.Stale; copy.Kind = r.Kind == Kind.Other ? Util.GuessKind(shown) : r.Kind; copy.Seen = r.Seen; copy.Ttl = r.Ttl;
                list.Add(copy);
            }
            list.Sort(delegate (Reading a, Reading b)
            {
                int c = ((int)a.Kind).CompareTo((int)b.Kind);
                return c != 0 ? c : string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase);
            });
            return list;
        }

        static bool LightTaskbar()
        {
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize", false))
                {
                    object v = k == null ? null : k.GetValue("SystemUsesLightTheme");
                    return v is int && (int)v == 1;
                }
            }
            catch { return false; }
        }

        // Where the tray icon is on screen. If it sits in the "show hidden icons" flyout,
        // return the whole flyout so the panel opens above it instead of covering it.
        Rectangle TrayAnchor()
        {
            Rectangle icon = Rectangle.Empty;
            try
            {
                FieldInfo wf = typeof(NotifyIcon).GetField("window", BindingFlags.NonPublic | BindingFlags.Instance);
                FieldInfo idf = typeof(NotifyIcon).GetField("id", BindingFlags.NonPublic | BindingFlags.Instance);
                NativeWindow nw = wf == null ? null : wf.GetValue(tray) as NativeWindow;
                if (nw != null && idf != null)
                {
                    var nid = new Native.NOTIFYICONIDENTIFIER();
                    nid.cbSize = Marshal.SizeOf(typeof(Native.NOTIFYICONIDENTIFIER));
                    nid.hWnd = nw.Handle;
                    nid.uID = (int)idf.GetValue(tray);
                    Native.RECT r;
                    if (Native.Shell_NotifyIconGetRect(ref nid, out r) == 0)
                        icon = Rectangle.FromLTRB(r.Left, r.Top, r.Right, r.Bottom);
                }
            }
            catch { }
            if (icon.Width <= 0) { Point c = Cursor.Position; icon = new Rectangle(c.X - 8, c.Y - 8, 16, 16); }

            Point mid = new Point(icon.Left + icon.Width / 2, icon.Top + icon.Height / 2);
            foreach (string cls in new[] { "TopLevelWindowForOverflowXamlIsland", "NotifyIconOverflowWindow" })
            {
                IntPtr h = Native.FindWindow(cls, null);
                Native.RECT fr;
                if (h != IntPtr.Zero && Native.IsWindowVisible(h) && Native.GetWindowRect(h, out fr))
                {
                    Rectangle f = Rectangle.FromLTRB(fr.Left, fr.Top, fr.Right, fr.Bottom);
                    if (f.Contains(mid)) return f;
                }
            }
            return icon;
        }

        static GraphicsPath RoundRect(RectangleF r, float rad)
        {
            var p = new GraphicsPath();
            float d = Math.Min(rad * 2, Math.Min(r.Width, r.Height));
            if (d <= 0) { p.AddRectangle(r); return p; }
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        // iPhone style tray icon: rounded battery filled to the lowest device's level,
        // colored green / yellow / red, with a bolt when that device is charging.
        // Drawn 4x larger and scaled down so the rounded edges stay smooth.
        void SetIcon(int lowest, bool charging)
        {
            int size = SystemInformation.SmallIconSize.Width;
            const int k = 4;
            int S = size * k;
            using (var big = new Bitmap(S, S))
            using (var bmp = new Bitmap(size, size))
            using (Graphics g = Graphics.FromImage(bmp))
            {
                using (Graphics gb = Graphics.FromImage(big))
                {
                    gb.Clear(Color.Transparent);
                    gb.SmoothingMode = SmoothingMode.AntiAlias;
                    bool light = LightTaskbar();
                    Color baseCol = light ? Color.FromArgb(0, 0, 0) : Color.FromArgb(255, 255, 255);
                    Color outline = Color.FromArgb(lowest < 0 ? 110 : 150, baseCol);

                    float stroke = S * 0.085f;
                    float bodyW = S * 0.875f, bodyH = S * 0.625f;   // 25% taller than before, full slot width
                    float tipW = S * 0.07f, tipH = S * 0.25f, tipGap = S * 0.02f;
                    float x0 = (S - (bodyW + tipGap + tipW)) / 2f, y0 = (S - bodyH) / 2f;
                    var body = new RectangleF(x0 + stroke / 2, y0 + stroke / 2, bodyW - stroke, bodyH - stroke);

                    using (var pen = new Pen(outline, stroke))
                    using (var path = RoundRect(body, bodyH * 0.30f))
                        gb.DrawPath(pen, path);
                    using (var b = new SolidBrush(outline))
                    using (var tip = RoundRect(new RectangleF(x0 + bodyW + tipGap, (S - tipH) / 2f, tipW, tipH), tipW / 2f))
                        gb.FillPath(b, tip);

                    if (lowest > 0)
                    {
                        float inset = stroke + S * 0.045f;
                        float iw = bodyW - 2 * inset, ih = bodyH - 2 * inset;
                        float fw = Math.Max(ih * 0.6f, iw * Math.Min(100, lowest) / 100f);
                        using (var b = new SolidBrush(Util.LevelColor(lowest)))
                        using (var fill = RoundRect(new RectangleF(x0 + inset, y0 + inset, fw, ih), ih * 0.28f))
                            gb.FillPath(b, fill);
                    }

                    if (charging && lowest >= 0)
                    {
                        // bolt in the middle with a transparent "cut out" edge, like iOS
                        var br = new RectangleF(x0 + bodyW / 2f - bodyH * 0.30f, y0 + bodyH * 0.02f, bodyH * 0.60f, bodyH * 0.96f);
                        using (var bolt = Util.Bolt(br))
                        {
                            gb.CompositingMode = CompositingMode.SourceCopy;
                            using (var cut = new Pen(Color.Transparent, S * 0.06f)) gb.DrawPath(cut, bolt);
                            gb.CompositingMode = CompositingMode.SourceOver;
                            using (var b = new SolidBrush(baseCol)) gb.FillPath(b, bolt);
                        }
                    }
                }
                g.Clear(Color.Transparent);
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                g.DrawImage(big, new Rectangle(0, 0, size, size));
                IntPtr h2 = bmp.GetHicon();
                Icon old = tray.Icon;
                tray.Icon = Icon.FromHandle(h2);
                if (lastIcon != IntPtr.Zero) Native.DestroyIcon(lastIcon);
                lastIcon = h2;
                if (old != null) old.Dispose();
            }
        }

        static bool IsStartupEnabled()
        {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(RunKey, false))
                return k != null && k.GetValue(AppName) != null;
        }

        void ToggleStartup()
        {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(RunKey, true))
            {
                if (k == null) return;
                if (k.GetValue(AppName) != null) k.DeleteValue(AppName, false);
                else k.SetValue(AppName, "\"" + Application.ExecutablePath + "\"");
            }
            startupItem.Checked = IsStartupEnabled();
        }

        protected override void ExitThreadCore()
        {
            timer.Dispose();
            tray.Visible = false;
            tray.Dispose();
            popup.Dispose();
            base.ExitThreadCore();
        }
    }

    static class Program
    {
        [STAThread]
        static void Main()
        {
            bool created;
            using (var mutex = new Mutex(true, "BatteryTray_single_instance", out created))
            {
                if (!created) return;
                try { Native.SetProcessDPIAware(); } catch { }
                Application.EnableVisualStyles();
                Application.SetCompatibleTextRenderingDefault(false);
                Application.Run(new TrayApp());
            }
        }
    }
}
