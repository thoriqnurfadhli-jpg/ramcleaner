// RAM Cleaner - Neon Edition
// Monitor CPU / GPU / RAM + pembersih RAM satu klik.
#define NOMINMAX
#include <algorithm>
using std::min;
using std::max;
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <dwmapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <gdiplus.h>
#include <math.h>
#include <stdio.h>
#include <vector>
#include <map>
#include <string>

using namespace Gdiplus;

typedef LONG NTSTATUS_T;
typedef NTSTATUS_T (NTAPI *NtSetSystemInformation_t)(INT, PVOID, ULONG);

// =============================================================== pembersih RAM
static bool EnablePrivilege(LPCWSTR name)
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) &&
              AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr) &&
              GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

static ULONGLONG FreeRam()
{
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    return ms.ullAvailPhys;
}

static int TrimAllProcesses()
{
    int count = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4) continue;
            HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_INFORMATION, FALSE, pe.th32ProcessID);
            if (h) {
                if (EmptyWorkingSet(h)) count++;
                CloseHandle(h);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return count;
}

static void PurgeStandbyList()
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    if (!nt) return;
    auto fn = (NtSetSystemInformation_t)(void *)GetProcAddress(nt, "NtSetSystemInformation");
    if (!fn) return;
    if (!EnablePrivilege(L"SeProfileSingleProcessPrivilege")) return;
    const INT SystemMemoryListInformation = 80;
    ULONG cmdFlushModified = 3;
    ULONG cmdPurgeStandby  = 4;
    fn(SystemMemoryListInformation, &cmdFlushModified, sizeof(cmdFlushModified));
    fn(SystemMemoryListInformation, &cmdPurgeStandby, sizeof(cmdPurgeStandby));
}

// =============================================================== state
#define WM_CLEAN_DONE (WM_APP + 1)

static HWND   g_hwnd = nullptr;
static int    g_dpi = 96;
static bool   g_busy = false, g_hover = false, g_down = false, g_tracking = false;
static double g_freedMB = -1;
static int    g_trimmed = 0;

// monitoring
static const int HN = 60;
static double g_cpu = 0, g_gpu = 0, g_ram = 0;       // nilai target
static double d_cpu = 0, d_gpu = 0, d_ram = 0;       // nilai tampil (animasi)
static double h_cpu[HN], h_gpu[HN], h_ram[HN];       // riwayat
static double g_usedGB = 0, g_totalGB = 0;
static bool   g_gpuOkUi = false;
static volatile LONG g_gpuTenth = 0, g_gpuOK = 0;
static wchar_t g_cpuName[128] = L"Processor";
static wchar_t g_gpuName[128] = L"Graphics";

// gdi+ resources
static Font *fTitle, *fLabel, *fNormal, *fSmall, *fBig, *fButton;
static StringFormat *sfCenter, *sfLeft, *sfRight;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static RectF RF(int x, int y, int w, int h) { return RectF((REAL)S(x), (REAL)S(y), (REAL)S(w), (REAL)S(h)); }

static Color C(int r, int g, int b, int a = 255) { return Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b); }
static Color WithA(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

static const Color cCyan  = Color(255, 0, 229, 255);
static const Color cPink  = Color(255, 255, 43, 214);
static const Color cGreen = Color(255, 57, 255, 136);
static const Color cWarn  = Color(255, 255, 70, 90);
static const Color cMuted = Color(255, 128, 136, 170);

static RECT BtnRect() { RECT r = { S(25), S(426), S(625), S(474) }; return r; }

// =============================================================== sampling
static ULONGLONG FT(const FILETIME &f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static double SampleCpu()
{
    static ULONGLONG pi = 0, pk = 0, pu = 0;
    static bool first = true;
    FILETIME i, k, u;
    GetSystemTimes(&i, &k, &u);
    ULONGLONG I = FT(i), K = FT(k), U = FT(u);
    double r = 0;
    if (!first) {
        ULONGLONG di = I - pi, dt = (K - pk) + (U - pu);
        if (dt > 0) r = 100.0 * (1.0 - (double)di / (double)dt);
    }
    first = false;
    pi = I; pk = K; pu = U;
    if (r < 0) r = 0;
    if (r > 100) r = 100;
    return r;
}

static void SampleAll()
{
    g_cpu = SampleCpu();
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    g_ram = (double)ms.dwMemoryLoad;
    double gb = 1024.0 * 1024.0 * 1024.0;
    g_totalGB = (double)ms.ullTotalPhys / gb;
    g_usedGB = ((double)ms.ullTotalPhys - (double)ms.ullAvailPhys) / gb;
    g_gpuOkUi = g_gpuOK != 0;
    g_gpu = g_gpuOkUi ? g_gpuTenth / 10.0 : 0;

    memmove(h_cpu, h_cpu + 1, (HN - 1) * sizeof(double)); h_cpu[HN - 1] = g_cpu;
    memmove(h_gpu, h_gpu + 1, (HN - 1) * sizeof(double)); h_gpu[HN - 1] = g_gpu;
    memmove(h_ram, h_ram + 1, (HN - 1) * sizeof(double)); h_ram[HN - 1] = g_ram;
}

// GPU lewat PDH (GPU Engine) - jalan di thread sendiri
static DWORD WINAPI GpuThread(LPVOID)
{
    for (;;) {
        PDH_HQUERY q = nullptr;
        PDH_HCOUNTER c = nullptr;
        if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { Sleep(3000); continue; }
        if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c) != ERROR_SUCCESS) {
            PdhCloseQuery(q);
            g_gpuOK = 0;
            Sleep(5000);
            continue;
        }
        PdhCollectQueryData(q);
        for (int k = 0; k < 8; k++) {
            Sleep(1000);
            PdhCollectQueryData(q);
            DWORD size = 0, count = 0;
            PDH_STATUS s = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, nullptr);
            if (s != (PDH_STATUS)PDH_MORE_DATA) continue;
            std::vector<BYTE> buf(size);
            auto items = (PDH_FMT_COUNTERVALUE_ITEM_W *)buf.data();
            s = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, items);
            if (s != ERROR_SUCCESS || count == 0) { g_gpuOK = 0; continue; }

            std::map<std::wstring, double> sums;
            for (DWORD i = 0; i < count; i++) {
                if (items[i].FmtValue.CStatus != 0 && items[i].FmtValue.CStatus != 1) continue;
                std::wstring n = items[i].szName ? items[i].szName : L"";
                size_t e = n.find(L"engtype_");
                std::wstring type = (e == std::wstring::npos) ? L"" : n.substr(e + 8);
                size_t l = n.find(L"luid_"), p = n.find(L"_phys");
                std::wstring luid = (l != std::wstring::npos && p != std::wstring::npos && p > l) ? n.substr(l, p - l) : L"";
                sums[luid + L"|" + type] += items[i].FmtValue.doubleValue;
            }
            double best = 0;
            for (auto &kv : sums) if (kv.second > best) best = kv.second;
            if (best > 100) best = 100;
            g_gpuTenth = (LONG)(best * 10.0);
            g_gpuOK = 1;
        }
        PdhCloseQuery(q);
    }
    return 0;
}

static void LoadNames()
{
    wchar_t buf[128] = {};
    DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS) {
        const wchar_t *p = buf;
        while (*p == L' ') p++;
        wcsncpy_s(g_cpuName, p, _TRUNCATE);
    }
    DISPLAY_DEVICEW dd = {};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); i++) {
        if (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
            wcsncpy_s(g_gpuName, dd.DeviceString, _TRUNCATE);
            break;
        }
        dd.cb = sizeof(dd);
    }
}

// =============================================================== thread bersih-bersih
static DWORD WINAPI CleanThread(LPVOID)
{
    ULONGLONG before = FreeRam();
    EnablePrivilege(SE_DEBUG_NAME);
    g_trimmed = TrimAllProcesses();
    PurgeStandbyList();
    Sleep(800);
    ULONGLONG after = FreeRam();
    double d = ((double)after - (double)before) / (1024.0 * 1024.0);
    g_freedMB = d < 0 ? 0 : d;
    PostMessageW(g_hwnd, WM_CLEAN_DONE, 0, 0);
    return 0;
}

static void StartClean()
{
    if (g_busy) return;
    g_busy = true;
    InvalidateRect(g_hwnd, nullptr, FALSE);
    HANDLE t = CreateThread(nullptr, 0, CleanThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t); else g_busy = false;
}

// =============================================================== gambar
static void RRPath(GraphicsPath &p, RectF r, REAL rad)
{
    REAL d = rad * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
}

static void GlowText(Graphics &g, const wchar_t *s, RectF r, Font *f, Color neon, Color main, StringFormat *sf)
{
    SolidBrush gb(WithA(neon, 34));
    static const int off[8][2] = { {-2,0},{2,0},{0,-2},{0,2},{-1,-1},{1,1},{-1,1},{1,-1} };
    for (int i = 0; i < 8; i++) {
        RectF o(r.X + off[i][0] * (REAL)S(1), r.Y + off[i][1] * (REAL)S(1), r.Width, r.Height);
        g.DrawString(s, -1, f, o, sf, &gb);
    }
    SolidBrush mb(main);
    g.DrawString(s, -1, f, r, sf, &mb);
}

static void DrawCard(Graphics &g, RectF card, Color neon)
{
    GraphicsPath p;
    RRPath(p, card, (REAL)S(16));
    SolidBrush fill(C(14, 16, 36, 220));
    g.FillPath(&fill, &p);
    Pen glow(WithA(neon, 14), (REAL)S(6));
    g.DrawPath(&glow, &p);
    Pen border(WithA(neon, 105), (REAL)S(1));
    g.DrawPath(&border, &p);
}

static void DrawGauge(Graphics &g, RectF card, const wchar_t *label, const wchar_t *detail,
                      double pct, bool ok, Color neon)
{
    if (ok && pct >= 90) neon = cWarn;
    DrawCard(g, card, neon);

    // label
    SolidBrush nb(neon);
    g.DrawString(label, -1, fLabel, RectF(card.X, card.Y + S(10), card.Width, (REAL)S(24)), sfCenter, &nb);

    // ring
    REAL cx = card.X + card.Width / 2, cy = card.Y + (REAL)S(108), r = (REAL)S(54);
    RectF ring(cx - r, cy - r, r * 2, r * 2);
    Pen track(Color(34, 255, 255, 255), (REAL)S(8));
    g.DrawEllipse(&track, ring);

    if (ok && pct > 0.3) {
        REAL sweep = (REAL)(360.0 * pct / 100.0);
        if (sweep > 359.9f) sweep = 359.9f;
        const int gw[3] = { 24, 17, 11 };
        const int ga[3] = { 16, 30, 58 };
        for (int i = 0; i < 3; i++) {
            Pen gp(WithA(neon, ga[i]), (REAL)S(gw[i]));
            gp.SetStartCap(LineCapRound); gp.SetEndCap(LineCapRound);
            g.DrawArc(&gp, ring, -90.0f, sweep);
        }
        Pen core(neon, (REAL)S(8));
        core.SetStartCap(LineCapRound); core.SetEndCap(LineCapRound);
        g.DrawArc(&core, ring, -90.0f, sweep);
    }

    // angka tengah
    wchar_t num[16];
    if (ok) swprintf_s(num, L"%.0f%%", pct); else wcscpy_s(num, L"N/A");
    GlowText(g, num, RectF(cx - r, cy - (REAL)S(20), r * 2, (REAL)S(40)), fBig, neon,
             C(244, 248, 255), sfCenter);

    // detail
    SolidBrush mb(cMuted);
    g.DrawString(detail, -1, fSmall, RectF(card.X + S(12), card.Y + S(168), card.Width - S(24), (REAL)S(28)),
                 sfCenter, &mb);
}

static void DrawSeries(Graphics &g, const double *h, RectF plot, Color col)
{
    PointF pts[HN];
    for (int i = 0; i < HN; i++) {
        REAL x = plot.X + plot.Width * i / (HN - 1);
        REAL y = plot.Y + plot.Height * (1.0f - (REAL)(h[i] / 100.0));
        pts[i] = PointF(x, y);
    }
    Pen gp(WithA(col, 34), (REAL)S(6));
    gp.SetLineJoin(LineJoinRound);
    g.DrawLines(&gp, pts, HN);
    Pen cp(col, (REAL)S(2));
    cp.SetLineJoin(LineJoinRound);
    g.DrawLines(&cp, pts, HN);
}

static void Render(HDC dc, int W, int H)
{
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

    // latar
    LinearGradientBrush bg(PointF(0, 0), PointF(0, (REAL)H), C(8, 9, 22), C(26, 8, 42));
    g.FillRectangle(&bg, 0, 0, W, H);

    // judul
    GlowText(g, L"RAM CLEANER", RF(28, 12, 400, 40), fTitle, cCyan, C(238, 252, 255), sfLeft);
    SolidBrush mb(cMuted);
    g.DrawString(L"CPU  \u2022  GPU  \u2022  RAM  monitor", -1, fSmall, RF(30, 50, 400, 20), sfLeft, &mb);

    // LIVE
    SolidBrush dotGlow(WithA(cGreen, 50)), dot(cGreen);
    REAL dx = (REAL)S(556), dy = (REAL)S(33);
    g.FillEllipse(&dotGlow, dx - S(7), dy - S(7), (REAL)S(14), (REAL)S(14));
    g.FillEllipse(&dot, dx - S(3), dy - S(3), (REAL)S(6), (REAL)S(6));
    SolidBrush gbr(cGreen);
    g.DrawString(L"LIVE", -1, fSmall, RF(566, 23, 60, 20), sfLeft, &gbr);

    // gauge
    wchar_t ramDetail[64];
    swprintf_s(ramDetail, L"%.1f / %.1f GB", g_usedGB, g_totalGB);
    DrawGauge(g, RF(25, 88, 190, 210),  L"CPU", g_cpuName, d_cpu, true, cCyan);
    DrawGauge(g, RF(230, 88, 190, 210), L"GPU", g_gpuName, d_gpu, g_gpuOkUi, cPink);
    DrawGauge(g, RF(435, 88, 190, 210), L"RAM", ramDetail, d_ram, true, cGreen);

    // grafik riwayat
    RectF gc = RF(25, 312, 600, 100);
    DrawCard(g, gc, cCyan);
    struct { const wchar_t *n; Color c; } leg[3] = { { L"CPU", cCyan }, { L"GPU", cPink }, { L"RAM", cGreen } };
    for (int i = 0; i < 3; i++) {
        REAL lx = gc.X + S(16) + i * (REAL)S(62);
        SolidBrush lb(leg[i].c);
        g.FillEllipse(&lb, lx, gc.Y + S(13), (REAL)S(8), (REAL)S(8));
        g.DrawString(leg[i].n, -1, fSmall, RectF(lx + S(13), gc.Y + S(7), (REAL)S(44), (REAL)S(20)), sfLeft, &mb);
    }
    g.DrawString(L"60 DETIK TERAKHIR", -1, fSmall,
                 RectF(gc.X, gc.Y + S(7), gc.Width - S(16), (REAL)S(20)), sfRight, &mb);

    RectF plot(gc.X + S(16), gc.Y + S(34), gc.Width - S(32), gc.Height - S(46));
    Pen grid(Color(22, 255, 255, 255), 1.0f);
    for (int i = 0; i < 3; i++) {
        REAL y = plot.Y + plot.Height * i / 2;
        g.DrawLine(&grid, plot.X, y, plot.GetRight(), y);
    }
    DrawSeries(g, h_ram, plot, cGreen);
    DrawSeries(g, h_gpu, plot, cPink);
    DrawSeries(g, h_cpu, plot, cCyan);

    // tombol
    RECT br = BtnRect();
    RectF b((REAL)br.left, (REAL)br.top, (REAL)(br.right - br.left), (REAL)(br.bottom - br.top));
    GraphicsPath bp;
    RRPath(bp, b, (REAL)S(14));
    int ga = g_hover && !g_busy ? 46 : 24;
    const int gw[3] = { 20, 13, 7 };
    for (int i = 0; i < 3; i++) {
        Pen gp(C(140, 90, 255, ga * (i + 1) / 2), (REAL)S(gw[i]));
        g.DrawPath(&gp, &bp);
    }
    LinearGradientBrush bb(PointF(b.X, b.Y), PointF(b.GetRight(), b.Y), cCyan, cPink);
    g.FillPath(&bb, &bp);
    if (g_busy) {
        SolidBrush dim(C(6, 6, 20, 105));
        g.FillPath(&dim, &bp);
        g.SetClip(&bp);
        REAL bw = (REAL)S(120);
        REAL t = (REAL)(GetTickCount() % 1100) / 1100.0f;
        REAL sx = b.X - bw + t * (b.Width + bw);
        LinearGradientBrush sh(PointF(sx, 0), PointF(sx + bw, 0), C(255, 255, 255, 0), C(255, 255, 255, 90));
        g.FillRectangle(&sh, sx, b.Y, bw, b.Height);
        g.ResetClip();
    } else if (g_down) {
        SolidBrush dim(C(0, 0, 0, 55));
        g.FillPath(&dim, &bp);
    }
    Pen edge(C(255, 255, 255, g_hover && !g_busy ? 170 : 90), (REAL)S(1));
    g.DrawPath(&edge, &bp);
    SolidBrush tb(C(8, 8, 26));
    g.DrawString(g_busy ? L"MEMBERSIHKAN..." : L"BERSIHKAN RAM", -1, fButton, b, sfCenter, &tb);

    // status
    RectF st = RF(25, 480, 600, 26);
    wchar_t msg[160];
    if (g_busy) {
        g.DrawString(L"Mohon tunggu sebentar...", -1, fSmall, st, sfCenter, &mb);
    } else if (g_freedMB >= 0) {
        swprintf_s(msg, L"\u2713  %.0f MB dibebaskan  \u2022  %d proses dibersihkan", g_freedMB, g_trimmed);
        GlowText(g, msg, st, fNormal, cGreen, cGreen, sfCenter);
    } else {
        g.DrawString(L"Siap digunakan", -1, fSmall, st, sfCenter, &mb);
    }
}

// =============================================================== window
static bool InBtn(int x, int y)
{
    RECT r = BtnRect();
    POINT p = { x, y };
    return PtInRect(&r, p) != 0;
}

static Font *MakeFont(int px, int style)
{
    FontFamily ff(L"Segoe UI");
    return new Font(&ff, (REAL)S(px), style, UnitPixel);
}

static StringFormat *MakeSF(StringAlignment h)
{
    StringFormat *sf = new StringFormat();
    sf->SetAlignment(h);
    sf->SetLineAlignment(StringAlignmentCenter);
    sf->SetTrimming(StringTrimmingEllipsisCharacter);
    sf->SetFormatFlags(StringFormatFlagsNoWrap);
    return sf;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    static ULONGLONG lastSample = 0;
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        fTitle  = MakeFont(30, FontStyleBold);
        fLabel  = MakeFont(16, FontStyleBold);
        fNormal = MakeFont(15, FontStyleBold);
        fSmall  = MakeFont(12, FontStyleRegular);
        fBig    = MakeFont(30, FontStyleBold);
        fButton = MakeFont(17, FontStyleBold);
        sfCenter = MakeSF(StringAlignmentCenter);
        sfLeft   = MakeSF(StringAlignmentNear);
        sfRight  = MakeSF(StringAlignmentFar);
        LoadNames();
        CreateThread(nullptr, 0, GpuThread, nullptr, 0, nullptr);
        SetTimer(hwnd, 1, 40, nullptr);
        return 0;
    case WM_TIMER: {
        bool dirty = false;
        ULONGLONG now = GetTickCount64();
        if (now - lastSample >= 1000) { SampleAll(); lastSample = now; dirty = true; }
        auto ease = [&](double &d, double t) {
            double diff = t - d;
            if (fabs(diff) > 0.05) { d += diff * 0.22; dirty = true; } else d = t;
        };
        ease(d_cpu, g_cpu); ease(d_gpu, g_gpu); ease(d_ram, g_ram);
        if (g_busy) dirty = true;
        if (dirty) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int W = rc.right, H = rc.bottom;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, W, H);
        HGDIOBJ old = SelectObject(mem, bmp);
        Render(mem, W, H);
        BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        bool h = InBtn(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (!g_tracking) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&t);
            g_tracking = true;
        }
        if (h != g_hover) { g_hover = h; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        g_hover = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETCURSOR:
        if (g_hover && !g_busy && LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursor(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        if (!g_busy && InBtn(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) {
            g_down = true;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_down) {
            g_down = false;
            ReleaseCapture();
            bool inside = InBtn(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            InvalidateRect(hwnd, nullptr, FALSE);
            if (inside) StartClean();
        }
        return 0;
    case WM_CLEAN_DONE:
        g_busy = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        delete fTitle; delete fLabel; delete fNormal; delete fSmall; delete fBig; delete fButton;
        delete sfCenter; delete sfLeft; delete sfRight;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int)
{
    SetProcessDPIAware();
    HDC sdc = GetDC(nullptr);
    g_dpi = GetDeviceCaps(sdc, LOGPIXELSX);
    ReleaseDC(nullptr, sdc);

    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gsi, nullptr);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"RamCleanerNeonWnd";
    RegisterClassW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, S(650), S(516) };
    AdjustWindowRect(&r, style, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    HWND hwnd = CreateWindowW(L"RamCleanerNeonWnd", L"RAM Cleaner", style, x, y, w, h,
                              nullptr, nullptr, hInst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));          // title bar gelap
    COLORREF cap = RGB(8, 9, 22);
    DwmSetWindowAttribute(hwnd, 35, &cap, sizeof(cap));            // warna title bar (Win11)

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    GdiplusShutdown(token);
    return 0;
}
