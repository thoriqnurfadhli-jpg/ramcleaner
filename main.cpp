// RAM Cleaner - UI tipis, satu klik bersihkan RAM.
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <dwmapi.h>
#include <stdio.h>

typedef LONG NTSTATUS_T;
typedef NTSTATUS_T (NTAPI *NtSetSystemInformation_t)(INT, PVOID, ULONG);

// ---------------------------------------------------------------- pembersih RAM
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
    auto fn = (NtSetSystemInformation_t)GetProcAddress(nt, "NtSetSystemInformation");
    if (!fn) return;
    if (!EnablePrivilege(L"SeProfileSingleProcessPrivilege")) return;
    const INT SystemMemoryListInformation = 80;
    ULONG cmdFlushModified = 3;
    ULONG cmdPurgeStandby  = 4;
    fn(SystemMemoryListInformation, &cmdFlushModified, sizeof(cmdFlushModified));
    fn(SystemMemoryListInformation, &cmdPurgeStandby, sizeof(cmdPurgeStandby));
}

// ---------------------------------------------------------------- state UI
#define WM_CLEAN_DONE (WM_APP + 1)

static HWND   g_hwnd = nullptr;
static int    g_dpi = 96;
static bool   g_busy = false, g_hover = false, g_down = false, g_tracking = false;
static double g_freedMB = -1;
static int    g_trimmed = 0;
static HFONT  g_fTitle, g_fNormal, g_fSmall, g_fButton;

static int S(int v) { return MulDiv(v, g_dpi, 96); }

static const COLORREF C_BG     = RGB(24, 26, 34);
static const COLORREF C_CARD   = RGB(34, 37, 49);
static const COLORREF C_TRACK  = RGB(48, 52, 68);
static const COLORREF C_TEXT   = RGB(236, 238, 245);
static const COLORREF C_MUTED  = RGB(140, 146, 165);
static const COLORREF C_ACCENT = RGB(79, 140, 255);
static const COLORREF C_GOOD   = RGB(76, 209, 140);

static RECT BtnRect() { RECT r = { S(30), S(168), S(330), S(220) }; return r; }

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
    if (t) CloseHandle(t); else { g_busy = false; }
}

// ---------------------------------------------------------------- gambar
static void FillRound(HDC dc, RECT r, COLORREF c, int rad)
{
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_NULL, 0, 0);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

static void DrawTxt(HDC dc, const wchar_t *s, RECT r, HFONT f, COLORREF c, UINT fmt)
{
    SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
}

static COLORREF Mix(COLORREF a, COLORREF b, int pct)
{
    return RGB(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * pct / 100,
               GetGValue(a) + (GetGValue(b) - GetGValue(a)) * pct / 100,
               GetBValue(a) + (GetBValue(b) - GetBValue(a)) * pct / 100);
}

static void Render(HDC dc, int W, int H)
{
    RECT all = { 0, 0, W, H };
    HBRUSH bg = CreateSolidBrush(C_BG);
    FillRect(dc, &all, bg);
    DeleteObject(bg);

    // judul
    RECT rt = { S(30), S(22), S(330), S(58) };
    DrawTxt(dc, L"RAM Cleaner", rt, g_fTitle, C_TEXT, DT_LEFT | DT_VCENTER);
    RECT rs = { S(30), S(58), S(330), S(80) };
    DrawTxt(dc, L"Bersihkan RAM dalam satu klik", rs, g_fSmall, C_MUTED, DT_LEFT | DT_VCENTER);

    // kartu RAM
    RECT card = { S(30), S(96), S(330), S(156) };
    FillRound(dc, card, C_CARD, S(14));

    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    int load = (int)ms.dwMemoryLoad;
    double gb = 1024.0 * 1024.0 * 1024.0;
    double used = ((double)ms.ullTotalPhys - (double)ms.ullAvailPhys) / gb;
    double total = (double)ms.ullTotalPhys / gb;

    wchar_t left[64], right[64];
    swprintf_s(left, L"RAM terpakai  %d%%", load);
    swprintf_s(right, L"%.1f / %.1f GB", used, total);
    RECT rl = { S(44), S(104), S(316), S(126) };
    DrawTxt(dc, left, rl, g_fNormal, C_TEXT, DT_LEFT | DT_VCENTER);
    DrawTxt(dc, right, rl, g_fSmall, C_MUTED, DT_RIGHT | DT_VCENTER);

    RECT track = { S(44), S(132), S(316), S(142) };
    FillRound(dc, track, C_TRACK, S(10));
    COLORREF barCol = load < 60 ? C_GOOD : (load < 85 ? RGB(255, 184, 77) : RGB(255, 99, 99));
    RECT fill = track;
    fill.right = track.left + (track.right - track.left) * load / 100;
    if (fill.right - fill.left < S(10)) fill.right = fill.left + S(10);
    FillRound(dc, fill, barCol, S(10));

    // tombol
    RECT b = BtnRect();
    COLORREF bc = C_ACCENT;
    if (g_busy) bc = Mix(C_ACCENT, C_BG, 55);
    else if (g_down) bc = Mix(C_ACCENT, RGB(0, 0, 0), 20);
    else if (g_hover) bc = Mix(C_ACCENT, RGB(255, 255, 255), 18);
    FillRound(dc, b, bc, S(14));
    DrawTxt(dc, g_busy ? L"Membersihkan..." : L"Bersihkan RAM", b, g_fButton,
            RGB(255, 255, 255), DT_CENTER | DT_VCENTER);

    // status
    RECT st = { S(30), S(232), S(330), S(256) };
    wchar_t msg[128];
    if (g_busy) {
        DrawTxt(dc, L"Mohon tunggu sebentar", st, g_fSmall, C_MUTED, DT_CENTER | DT_VCENTER);
    } else if (g_freedMB >= 0) {
        swprintf_s(msg, L"\u2713  %.0f MB dibebaskan  \u2022  %d proses", g_freedMB, g_trimmed);
        DrawTxt(dc, msg, st, g_fNormal, C_GOOD, DT_CENTER | DT_VCENTER);
    } else {
        DrawTxt(dc, L"Siap digunakan", st, g_fSmall, C_MUTED, DT_CENTER | DT_VCENTER);
    }
}

// ---------------------------------------------------------------- window
static HFONT MakeFont(int px, int weight)
{
    return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static bool InBtn(int x, int y)
{
    RECT r = BtnRect();
    POINT p = { x, y };
    return PtInRect(&r, p) != 0;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_fTitle  = MakeFont(26, FW_BOLD);
        g_fNormal = MakeFont(15, FW_SEMIBOLD);
        g_fSmall  = MakeFont(13, FW_NORMAL);
        g_fButton = MakeFont(17, FW_BOLD);
        SetTimer(hwnd, 1, 1000, nullptr);
        return 0;
    case WM_TIMER:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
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
        DeleteObject(g_fTitle); DeleteObject(g_fNormal);
        DeleteObject(g_fSmall); DeleteObject(g_fButton);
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

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"RamCleanerWnd";
    RegisterClassW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, S(360), S(276) };
    AdjustWindowRect(&r, style, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    HWND hwnd = CreateWindowW(L"RamCleanerWnd", L"RAM Cleaner", style, x, y, w, h,
                              nullptr, nullptr, hInst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)); // title bar gelap (Win10/11)

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
