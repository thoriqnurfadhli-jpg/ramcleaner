// RAM Cleaner - satu klik, bersihkan RAM.
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <stdio.h>

typedef LONG NTSTATUS_T;
typedef NTSTATUS_T (NTAPI *NtSetSystemInformation_t)(INT, PVOID, ULONG);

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

static ULONGLONG FreeRam(ULONGLONG *total = nullptr)
{
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    if (total) *total = ms.ullTotalPhys;
    return ms.ullAvailPhys;
}

// Kecilkan working set semua proses (RAM dikembalikan ke sistem)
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

// Kosongkan standby list (cache RAM yang sudah tidak terpakai)
static void PurgeStandbyList()
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    if (!nt) return;
    auto fn = (NtSetSystemInformation_t)GetProcAddress(nt, "NtSetSystemInformation");
    if (!fn) return;
    if (!EnablePrivilege(L"SeProfileSingleProcessPrivilege")) return;
    const INT SystemMemoryListInformation = 80;
    ULONG cmdFlushModified = 3;  // MemoryFlushModifiedList
    ULONG cmdPurgeStandby  = 4;  // MemoryPurgeStandbyList
    fn(SystemMemoryListInformation, &cmdFlushModified, sizeof(cmdFlushModified));
    fn(SystemMemoryListInformation, &cmdPurgeStandby, sizeof(cmdPurgeStandby));
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    ULONGLONG total = 0;
    ULONGLONG before = FreeRam(&total);

    EnablePrivilege(SE_DEBUG_NAME);
    int trimmed = TrimAllProcesses();
    PurgeStandbyList();
    Sleep(800);

    ULONGLONG after = FreeRam();
    double mb = 1024.0 * 1024.0;
    double freed = ((double)after - (double)before) / mb;
    if (freed < 0) freed = 0;

    wchar_t msg[512];
    swprintf_s(msg,
        L"RAM berhasil dibersihkan!\n\n"
        L"RAM kosong sebelum : %.0f MB\n"
        L"RAM kosong sesudah : %.0f MB\n"
        L"Dibebaskan         : %.0f MB\n"
        L"Total RAM          : %.0f MB\n"
        L"Proses dibersihkan : %d",
        before / mb, after / mb, freed, total / mb, trimmed);

    MessageBoxW(nullptr, msg, L"RAM Cleaner", MB_OK | MB_ICONINFORMATION);
    return 0;
}
