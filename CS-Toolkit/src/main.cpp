#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <chrono>
#include <filesystem>
#include <future>
#include <ctime>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

// The Win32 backend keeps this handler declaration out of the public header in some builds.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ws2_32.lib")

#include "lang.h"

namespace {
ID3D11Device* g_device{};
ID3D11DeviceContext* g_context{};
IDXGISwapChain* g_swapChain{};
ID3D11RenderTargetView* g_target{};
HWND g_mainWindow{};
HWND g_overlay{};
bool g_running = true;
ULONGLONG g_lastOverlayUpdate = 0;
bool g_overlayEnabled = true;
bool g_menuVisible = false;
int g_gameWidth = 0, g_gameHeight = 0;
bool g_rainbow = false;
int g_themeIndex = 0;
ImVec4 g_themeAccent = ImVec4(0.72f, 0.76f, 0.82f, 1.0f);
// HUD Studio is a visual layout editor; it does not read or alter live game state.
int g_hudStyle = 0; // 0 Graphite, 1 Classic, 2 Minimal
int g_hudAccent = 0; // 0 Silver, 1 Cyan, 2 Amber
float g_hudScale = 1.0f;
float g_hudOpacity = 0.88f;
bool g_hudRadar = true, g_hudFps = true, g_hudPing = true, g_hudBomb = true;
bool g_hudArmor = true, g_hudHealth = true, g_hudMoney = true, g_hudAmmo = true;
bool g_hudWeapon = true, g_hudScore = true, g_hudTimer = true;
bool g_dotEnabled = true;
bool g_linesEnabled = true;
bool g_tShape = false;
bool g_circle = false;
float g_radius = 10.0f;
float g_hue = 145.0f;
float g_saturation = 0.92f;
float g_value = 0.95f;
float g_lineLength = 8.0f;
float g_lineThickness = 2.0f;
float g_gap = 5.0f;
float g_dotSize = 2.0f;
float g_opacity = 1.0f;
float g_rainbowSpeed = 0.35f;
bool g_showPalette = true;
char g_profileName[64] = "Default";
wchar_t g_ahkScript[MAX_PATH]{};
HANDLE g_ahkJob{};
DWORD g_ahkPid{};
COLORREF g_color = RGB(20, 240, 130);
struct Hotkey { const char* name; UINT mods; UINT key; };
const Hotkey kHotkeys[] = { {"Shift+Enter",MOD_SHIFT,VK_RETURN}, {"Insert",0,VK_INSERT}, {"F8",0,VK_F8}, {"Ctrl+Shift+M",MOD_CONTROL|MOD_SHIFT,'M'} };
int g_hotkey = 0;
bool g_activeOnly = true;
const wchar_t* kDefaultGames = L"hl.exe;cs2.exe;csgo.exe;cstrike.exe;cs.exe;destra.exe";
std::vector<std::wstring> g_games, g_profiles;
HWND g_game{};
ULONGLONG g_nextSearch = 0;
constexpr UINT WM_TRAY = WM_APP + 1;

void RgbToHsv(float r, float g, float b, float& h, float& s, float& v) {
    const float mx = std::max({r,g,b}), mn = std::min({r,g,b}), d = mx-mn;
    v = mx;
    s = mx <= 0.0001f ? 0.0f : d/mx;
    if (d <= 0.0001f) h = 0.0f;
    else if (mx == r) h = 60.0f * std::fmodf((g-b)/d, 6.0f);
    else if (mx == g) h = 60.0f * ((b-r)/d + 2.0f);
    else h = 60.0f * ((r-g)/d + 4.0f);
    if (h < 0) h += 360.0f;
}

COLORREF HsvToColor(float h, float s, float v) {
    h = std::fmodf(h, 360.0f);
    if (h < 0) h += 360.0f;
    const float c = v * s;
    const float x = c * (1.0f - std::fabsf(std::fmodf(h / 60.0f, 2.0f) - 1.0f));
    const float m = v - c;
    float r{}, g{}, b{};
    if (h < 60) r=c,g=x,b=0;
    else if (h < 120) r=x,g=c,b=0;
    else if (h < 180) r=0,g=c,b=x;
    else if (h < 240) r=0,g=x,b=c;
    else if (h < 300) r=x,g=0,b=c;
    else r=c,g=0,b=x;
    const COLORREF out = RGB((int)((r+m)*255), (int)((g+m)*255), (int)((b+m)*255));
    return out == RGB(0,0,0) ? RGB(1,1,1) : out;
}

void UpdateColor() {
    if (g_rainbow) {
        static ULONGLONG last = GetTickCount64();
        const auto now = GetTickCount64();
        const float dt = std::min(0.1f, (now-last)/1000.0f);
        last = now;
        g_hue = std::fmodf(g_hue + g_rainbowSpeed * 90.0f * dt, 360.0f);
    }
    g_color = HsvToColor(g_hue, g_saturation, g_value);
}

DWORD FindGameProcessId() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{ sizeof(pe) };
    DWORD result = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !result; ok = Process32NextW(snap, &pe))
        for (const auto& name : g_games)
            if (_wcsicmp(pe.szExeFile, name.c_str()) == 0) result = pe.th32ProcessID;
    CloseHandle(snap);
    return result;
}

struct FindWindowData { DWORD pid; HWND hwnd; };
BOOL CALLBACK FindGameWindowProc(HWND hwnd, LPARAM param) {
    auto* data = reinterpret_cast<FindWindowData*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == data->pid && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == nullptr) {
        data->hwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

HWND FindGameWindow() {
    if (g_game && IsWindow(g_game) && IsWindowVisible(g_game)) return g_game;
    g_game = nullptr;
    const ULONGLONG now = GetTickCount64();
    if (now < g_nextSearch) return nullptr;
    g_nextSearch = now + 1000;
    const DWORD pid = FindGameProcessId();
    if (!pid) return nullptr;
    FindWindowData data{ pid, nullptr };
    EnumWindows(FindGameWindowProc, reinterpret_cast<LPARAM>(&data));
    return g_game = data.hwnd;
}

void DrawCrosshair(HDC dc, int w, int h) {
    const int cx = w / 2, cy = h / 2;
    const COLORREF color = g_color;
    const int thickness = std::max(1, (int)std::round(g_lineThickness));
    HPEN pen = CreatePen(PS_SOLID, thickness, color);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HBRUSH brush = CreateSolidBrush(color);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    if (g_linesEnabled) {
        const int len = std::max(0, (int)std::round(g_lineLength));
        const int gap = std::max(0, (int)std::round(g_gap));
        const int left = cx - thickness / 2;
        const int right = left + thickness;
        RECT arms[4] = {
            {left, cy-gap-len, right, cy-gap},
            {left, cy+gap, right, cy+gap+len},
            {cx-gap-len, cy-thickness/2, cx-gap, cy-thickness/2+thickness},
            {cx+gap, cy-thickness/2, cx+gap+len, cy-thickness/2+thickness}
        };
        for (int i = g_tShape ? 1 : 0; i < 4; ++i) // arms[0] is the top one
            if (arms[i].right > arms[i].left && arms[i].bottom > arms[i].top) FillRect(dc, &arms[i], brush);
    }
    if (g_circle) {
        const int r = (int)std::round(g_radius);
        HGDIOBJ filled = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, cx-r, cy-r, cx+r+1, cy+r+1);
        SelectObject(dc, filled);
    }
    if (g_dotEnabled && g_dotSize > 0.5f) {
        const int radius = std::max(1, (int)std::round(g_dotSize));
        Ellipse(dc, cx-radius, cy-radius, cx+radius+1, cy+radius+1);
    }
    SelectObject(dc, oldBrush); SelectObject(dc, oldPen);
    DeleteObject(brush); DeleteObject(pen);
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{}; GetClientRect(hwnd, &rc);
        HBRUSH black = CreateSolidBrush(RGB(0,0,0));
        FillRect(dc, &rc, black);
        DeleteObject(black);
        DrawCrosshair(dc, rc.right, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void PlaceMenu(int x, int y, int w, int h) {
    const float dpi = GetDpiForWindow(g_mainWindow) / 96.0f;
    const int mw = std::min(w, (int)(1220*dpi)), mh = std::min(h, (int)(740*dpi));
    SetWindowPos(g_mainWindow, HWND_TOPMOST, x + (w-mw)/2, y + (h-mh)/2, mw, mh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void UpdateOverlay() {
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastOverlayUpdate < 100) return;
    g_lastOverlayUpdate = now;
    if (!g_overlay || !g_overlayEnabled) {
        if (g_overlay) ShowWindow(g_overlay, SW_HIDE);
        return;
    }
    HWND game = FindGameWindow();
    if (!game || !IsWindowVisible(game)) {
        g_gameWidth = g_gameHeight = 0;
        ShowWindow(g_overlay, SW_HIDE);
        if (g_menuVisible) {
            HMONITOR monitor = MonitorFromWindow(g_mainWindow, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(monitor, &mi))
                PlaceMenu(mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right-mi.rcMonitor.left, mi.rcMonitor.bottom-mi.rcMonitor.top);
        } else {
            ShowWindow(g_mainWindow, SW_HIDE);
        }
        return;
    }
    const HWND active = GetForegroundWindow();
    if (IsIconic(game) || (g_activeOnly && active != game && active != g_mainWindow)) {
        ShowWindow(g_overlay, SW_HIDE);
        return;
    }
    RECT rc{};
    if (!GetClientRect(game, &rc)) return;
    POINT pt{ rc.left, rc.top };
    ClientToScreen(game, &pt);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    g_gameWidth = w; g_gameHeight = h;
    if (w <= 0 || h <= 0) { ShowWindow(g_overlay, SW_HIDE); return; }
    const BYTE alpha = static_cast<BYTE>(std::clamp(g_opacity, 0.10f, 1.0f) * 255.0f);
    SetLayeredWindowAttributes(g_overlay, RGB(0,0,0), alpha, LWA_COLORKEY | LWA_ALPHA);
    SetWindowPos(g_overlay, HWND_TOPMOST, pt.x, pt.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (g_menuVisible) PlaceMenu(pt.x, pt.y, w, h);
    InvalidateRect(g_overlay, nullptr, FALSE);
}

bool BrowseAhkScript() {
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_mainWindow;
    ofn.lpstrFilter = L"AutoHotkey scripts (*.ahk)\\0*.ahk\\0All files (*.*)\\0*.*\\0";
    ofn.lpstrFile = g_ahkScript;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = TW(L"Выберите скрипт AutoHotkey");
    return GetOpenFileNameW(&ofn) == TRUE;
}

bool IsAhkRunning() {
    if (!g_ahkJob) return false;
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    if (QueryInformationJobObject(g_ahkJob, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr) && info.ActiveProcesses > 0)
        return true;
    CloseHandle(g_ahkJob);
    g_ahkJob = nullptr;
    g_ahkPid = 0;
    return false;
}

void StartAhkScript() {
    if (!g_ahkScript[0] || IsAhkRunning()) return;
    auto fail = [] { MessageBoxW(g_mainWindow, TW(L"Не удалось запустить скрипт. Проверьте AutoHotkey и файл."), L"CS Toolkit", MB_OK | MB_ICONERROR); };
    wchar_t assoc[2048]{};
    DWORD size = 2048;
    if (FAILED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_COMMAND, L".ahk", L"open", assoc, &size))) { fail(); return; }
    std::wstring command(assoc);
    const auto arg = command.find(L"%1");
    if (arg == std::wstring::npos) { fail(); return; }
    command.replace(arg, 2, g_ahkScript);
    const auto rest = command.find(L"%*");
    if (rest != std::wstring::npos) command.erase(rest, 2);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) { fail(); return; }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        CloseHandle(job); fail(); return;
    }
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(job); job = nullptr; fail();
    } else {
        ResumeThread(pi.hThread);
        g_ahkJob = job;
        g_ahkPid = pi.dwProcessId;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

void StopAhkScript() {
    if (!g_ahkJob) return;
    TerminateJobObject(g_ahkJob, 0);
    CloseHandle(g_ahkJob);
    g_ahkJob = nullptr;
    g_ahkPid = 0;
}

bool CopyTextToClipboard(const wchar_t* text) {
    if (!OpenClipboard(g_mainWindow)) return false;
    EmptyClipboard();
    const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) { CloseClipboard(); return false; }
    void* data = GlobalLock(memory);
    if (!data) { GlobalFree(memory); CloseClipboard(); return false; }
    memcpy(data, text, bytes);
    GlobalUnlock(memory);
    if (!SetClipboardData(CF_UNICODETEXT, memory)) {
        GlobalFree(memory);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

std::wstring SettingsDir() {
    wchar_t appData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return L".";
    std::wstring directory = std::wstring(appData) + L"\\CS Toolkit";
    CreateDirectoryW(directory.c_str(), nullptr);
    return directory;
}
std::wstring SettingsPath() { return SettingsDir() + L"\\settings.ini"; }

struct FloatSetting { const wchar_t* key; float* value; float lo, hi; };
const FloatSetting kFloats[] = {
    {L"Hue",&g_hue,0,360}, {L"Saturation",&g_saturation,0,1}, {L"Brightness",&g_value,0,1},
    {L"LineLength",&g_lineLength,0,30}, {L"LineThickness",&g_lineThickness,1,8}, {L"Gap",&g_gap,0,24},
    {L"DotSize",&g_dotSize,0,12}, {L"Opacity",&g_opacity,0.1f,1}, {L"CircleRadius",&g_radius,3,40}, {L"RainbowSpeed",&g_rainbowSpeed,0.05f,2} };
struct BoolSetting { const wchar_t* key; bool* value; };
const BoolSetting kBools[] = { {L"OverlayEnabled",&g_overlayEnabled}, {L"DotEnabled",&g_dotEnabled}, {L"LinesEnabled",&g_linesEnabled}, {L"Rainbow",&g_rainbow}, {L"TShape",&g_tShape}, {L"Circle",&g_circle} };

std::wstring Wide(const char* text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring out(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), n);
    return out;
}
std::string Utf8(const std::wstring& text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string out(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), n, nullptr, nullptr);
    return out;
}
std::vector<std::wstring> Split(const std::wstring& text) {
    std::vector<std::wstring> parts;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find(L';', start);
        if (end == std::wstring::npos) end = text.size();
        if (end > start) parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}
// 0 dot, 1 lines, 2 dot+lines, 3 T-shape, 4 circle
int CrosshairType() {
    return g_circle ? 4 : g_tShape ? 3 : g_linesEnabled ? (g_dotEnabled ? 2 : 1) : 0;
}
void SetCrosshairType(int type) {
    g_dotEnabled = type == 0 || type == 2;
    g_linesEnabled = type >= 1 && type <= 3;
    g_tShape = type == 3;
    g_circle = type == 4;
}
std::wstring Serialize() {
    std::wstring out = L"CST1;";
    for (const auto& f : kFloats) out += std::wstring(f.key) + L"=" + std::to_wstring(*f.value) + L";";
    for (const auto& b : kBools) out += std::wstring(b.key) + (*b.value ? L"=1;" : L"=0;");
    return out;
}
bool Deserialize(const std::wstring& text) {
    if (text.rfind(L"CST1;", 0) != 0) return false;
    for (const auto& part : Split(text)) {
        const auto eq = part.find(L'=');
        if (eq == std::wstring::npos) continue;
        const std::wstring key = part.substr(0, eq);
        const float v = std::wcstof(part.c_str() + eq + 1, nullptr);
        if (!std::isfinite(v)) continue;
        for (const auto& f : kFloats) if (key == f.key) *f.value = std::clamp(v, f.lo, f.hi);
        for (const auto& b : kBools) if (key == b.key) *b.value = v != 0;
    }
    SetCrosshairType(CrosshairType());
    return true;
}
void RefreshProfiles() {
    g_profiles.clear();
    std::vector<wchar_t> keys(8192);
    GetPrivateProfileStringW(L"Profiles", nullptr, L"", keys.data(), (DWORD)keys.size(), SettingsPath().c_str());
    for (const wchar_t* k = keys.data(); *k; k += wcslen(k) + 1) g_profiles.emplace_back(k);
}

const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
bool AutostartEnabled() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"CS Toolkit", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}
void SetAutostart(bool on) {
    if (!on) { RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"CS Toolkit"); return; }
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, L"CS Toolkit", REG_SZ, cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
}

void LoadSettings() {
    std::wstring file = SettingsPath();
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // Older builds saved settings.ini beside the executable.
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring old(exe);
        old.resize(old.find_last_of(L"\\/") + 1);
        file = old + L"settings.ini";
    }
    wchar_t text[64]{};
    for (const auto& f : kFloats)
        if (GetPrivateProfileStringW(L"Crosshair", f.key, L"", text, 64, file.c_str()))
            *f.value = std::clamp(std::wcstof(text, nullptr), f.lo, f.hi);
    for (const auto& b : kBools)
        *b.value = GetPrivateProfileIntW(L"Crosshair", b.key, *b.value, file.c_str()) != 0;
    if (GetPrivateProfileStringW(L"Crosshair", L"Profile", L"Default", text, 64, file.c_str()))
        if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, g_profileName, sizeof(g_profileName), nullptr, nullptr))
            strcpy_s(g_profileName, "Default");
    g_hotkey = std::clamp((int)GetPrivateProfileIntW(L"App", L"MenuHotkey", 0, file.c_str()), 0, 3);
    SetCrosshairType(CrosshairType()); // older settings could mix shapes
    g_lang = std::clamp((int)GetPrivateProfileIntW(L"App", L"Language", 0, file.c_str()), 0, 2);
    g_activeOnly = GetPrivateProfileIntW(L"App", L"ActiveOnly", 1, file.c_str()) != 0;
    wchar_t games[1024]{};
    GetPrivateProfileStringW(L"App", L"Games", kDefaultGames, games, 1024, file.c_str());
    g_games = Split(games);
    RefreshProfiles();
    GetPrivateProfileStringW(L"AHK", L"Script", L"", g_ahkScript, MAX_PATH, file.c_str());
}

void SaveSettings() {
    const std::wstring file = SettingsPath();
    // A UTF-16 BOM makes the INI API keep non-ANSI text intact.
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) { const wchar_t bom = 0xFEFF; DWORD n; WriteFile(h, &bom, sizeof(bom), &n, nullptr); CloseHandle(h); }
    auto put = [&](const wchar_t* section, const wchar_t* key, const wchar_t* v) { WritePrivateProfileStringW(section, key, v, file.c_str()); };
    wchar_t text[64]{};
    for (const auto& f : kFloats) { swprintf_s(text, L"%.3f", *f.value); put(L"Crosshair", f.key, text); }
    for (const auto& b : kBools) put(L"Crosshair", b.key, *b.value ? L"1" : L"0");
    if (MultiByteToWideChar(CP_UTF8, 0, g_profileName, -1, text, 64)) put(L"Crosshair", L"Profile", text);
    put(L"AHK", L"Script", g_ahkScript);
    put(L"App", L"Language", std::to_wstring(g_lang).c_str());
    put(L"App", L"ActiveOnly", g_activeOnly ? L"1" : L"0");
    std::wstring games;
    for (const auto& g : g_games) games += g + L";";
    put(L"App", L"Games", games.c_str());
    put(L"App", L"MenuHotkey", std::to_wstring(g_hotkey).c_str());
}

bool CreateOverlayWindow(HINSTANCE instance) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"CSToolkitOverlay";
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"CS Toolkit Overlay", WS_POPUP, 0,0,1,1, nullptr,nullptr,instance,nullptr);
    if (!g_overlay) return false;
    SetLayeredWindowAttributes(g_overlay, RGB(0,0,0), 255, LWA_COLORKEY | LWA_ALPHA);
    ShowWindow(g_overlay, SW_HIDE);
    return true;
}

void Cleanup() {
    if (g_overlay && IsWindow(g_overlay)) DestroyWindow(g_overlay);
    g_overlay = nullptr;
    if (g_target) { g_target->Release(); g_target = nullptr; }
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context) { g_context->ClearState(); g_context->Flush(); g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

bool CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    UINT flags = 0;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    D3D_FEATURE_LEVEL level{};
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, 2, D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &level, &g_context);
    if (SUCCEEDED(hr)) return true;
    // Release any partially-created COM objects before retrying with software rendering.
    Cleanup();
    hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
        levels, 2, D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &level, &g_context);
    return SUCCEEDED(hr);
}

bool CreateRenderTarget() {
    if (!g_swapChain || !g_device) return false;
    ID3D11Texture2D* backBuffer{};
    if (FAILED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || !backBuffer) return false;
    const HRESULT hr = g_device->CreateRenderTargetView(backBuffer, nullptr, &g_target);
    backBuffer->Release();
    return SUCCEEDED(hr) && g_target != nullptr;
}
void CleanupRenderTarget() { if (g_target) { g_target->Release(); g_target=nullptr; } }

bool ApplyMenuHotkey(int index) {
    UnregisterHotKey(g_mainWindow, 1);
    if (RegisterHotKey(g_mainWindow, 1, kHotkeys[index].mods | MOD_NOREPEAT, kHotkeys[index].key)) { g_hotkey = index; return true; }
    RegisterHotKey(g_mainWindow, 1, kHotkeys[g_hotkey].mods | MOD_NOREPEAT, kHotkeys[g_hotkey].key);
    MessageBoxW(g_mainWindow, TW(L"Эта клавиша занята другой программой."), L"CS Toolkit", MB_OK | MB_ICONWARNING);
    return false;
}

NOTIFYICONDATAW TrayData(HWND hwnd) {
    NOTIFYICONDATAW data{ sizeof(data) };
    data.hWnd = hwnd;
    data.uID = 1;
    return data;
}
void AddTrayIcon(HWND hwnd) {
    NOTIFYICONDATAW data = TrayData(hwnd);
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = WM_TRAY;
    data.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
    wcscpy_s(data.szTip, L"CS Toolkit");
    Shell_NotifyIconW(NIM_ADD, &data);
}
void ShowTrayMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, TW(L"Открыть"));
    AppendMenuW(menu, IsAhkRunning() ? MF_STRING : MF_GRAYED, 2, TW(L"Остановить скрипт"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, TW(L"Выход"));
    POINT pt{}; GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (choice == 1) PostMessageW(hwnd, WM_APP, 0, 0);
    else if (choice == 2) StopAhkScript();
    else if (choice == 3) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd,msg,wp,lp)) return TRUE;
    static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == taskbarCreated) { AddTrayIcon(hwnd); return 0; }
    switch(msg) {
    case WM_TRAY:
        if (lp == WM_LBUTTONUP) PostMessageW(hwnd, WM_APP, 0, 0);
        else if (lp == WM_RBUTTONUP) ShowTrayMenu(hwnd);
        return 0;
    case WM_APP:
        g_menuVisible = true; ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd);
        return 0;
    case WM_HOTKEY:
        if (wp == 1) {
            g_menuVisible = !g_menuVisible;
            if (g_menuVisible) { ShowWindow(g_mainWindow, SW_SHOW); SetForegroundWindow(g_mainWindow); }
            else ShowWindow(g_mainWindow, SW_HIDE);
        } else if (wp == 2) {
            DestroyWindow(g_mainWindow);
        }
        return 0;
    case WM_SIZE:
        if (g_device && g_swapChain && wp != SIZE_MINIMIZED) {
            const UINT width = LOWORD(lp), height = HIWORD(lp);
            if (width > 0 && height > 0) {
                CleanupRenderTarget();
                if (FAILED(g_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0)) || !CreateRenderTarget())
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
        }
        return 0;
    case WM_SYSCOMMAND: if ((wp & 0xfff0) == SC_KEYMENU) return 0; break;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: { NOTIFYICONDATAW data = TrayData(hwnd); Shell_NotifyIconW(NIM_DELETE, &data); } UnregisterHotKey(hwnd, 1); UnregisterHotKey(hwnd, 2); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

void DrawPreview() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 size(360, 170);
    dl->AddRectFilled(p, ImVec2(p.x+size.x,p.y+size.y), IM_COL32(13,16,20,255), 8);
    dl->AddRect(p, ImVec2(p.x+size.x,p.y+size.y), IM_COL32(48,55,64,255), 8);
    ImVec2 c(p.x+size.x*0.5f,p.y+size.y*0.5f);
    ImU32 col = IM_COL32(GetRValue(g_color),GetGValue(g_color),GetBValue(g_color),255);
    const float len=g_lineLength, gap=g_gap, t=g_lineThickness;
    if (g_linesEnabled) {
        if (!g_tShape) dl->AddLine(ImVec2(c.x,c.y-gap-len),ImVec2(c.x,c.y-gap),col,t);
        dl->AddLine(ImVec2(c.x,c.y+gap),ImVec2(c.x,c.y+gap+len),col,t);
        dl->AddLine(ImVec2(c.x-gap-len,c.y),ImVec2(c.x-gap,c.y),col,t);
        dl->AddLine(ImVec2(c.x+gap,c.y),ImVec2(c.x+gap+len,c.y),col,t);
    }
    if (g_circle) dl->AddCircle(c,g_radius,col,0,t);
    if (g_dotEnabled && g_dotSize > 0.5f) dl->AddCircleFilled(c,g_dotSize,col);
    ImGui::Dummy(size);
}

// Slider plus a text box; both "12.1" and "12,1" are accepted.
void Number(const char* label, float* value, float lo, float hi, const char* format = "%.2f") {
    ImGui::PushID(label);
    const float width = ImGui::CalcItemWidth();
    ImGui::SetNextItemWidth(width - 80.0f);
    ImGui::SliderFloat("##slider", value, lo, hi, format);
    ImGui::SameLine();
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f", *value);
    ImGui::SetNextItemWidth(70.0f);
    if (ImGui::InputText("##input", text, sizeof(text), ImGuiInputTextFlags_AutoSelectAll)) {
        for (char* c = text; *c; ++c) if (*c == ',') *c = '.';
        char* end{};
        const float typed = std::strtof(text, &end);
        if (end != text && std::isfinite(typed)) *value = std::clamp(typed, lo, hi);
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveSettings();
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    ImGui::PopID();
}

#include "extras.inl"

// Rounded menu item with a small line icon and an accent bar.
bool NavButton(int icon, const char* label, bool active, float scale) {
    ImGui::PushID(icon);
    const ImVec2 p = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, 32*scale);
    const bool clicked = ImGui::InvisibleButton("nav", size);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float r = 11*scale, cx = p.x + 22*scale, cy = p.y + size.y/2, u = 7*scale;
    const ImU32 accent = ImGui::ColorConvertFloat4ToU32(g_themeAccent);
    if (active || hovered) {
        const ImU32 surface = active
            ? IM_COL32((int)(g_themeAccent.x*255), (int)(g_themeAccent.y*255), (int)(g_themeAccent.z*255), 42)
            : IM_COL32(200,205,215,22);
        d->AddRectFilled(p, ImVec2(p.x+size.x, p.y+size.y), surface, r);
    }
    if (active) {
        d->AddRect(p, ImVec2(p.x+size.x, p.y+size.y), (accent & 0x00FFFFFFu) | 0x70000000u, r);
        d->AddRectFilled(ImVec2(p.x+3*scale, cy-u), ImVec2(p.x+6*scale, cy+u), accent, 2*scale);
    }
    const ImU32 c = active ? accent : IM_COL32(215,219,228,170);
    const float t = 1.6f*scale;
    auto line = [&](float x1, float y1, float x2, float y2) { d->AddLine(ImVec2(cx+x1*u, cy+y1*u), ImVec2(cx+x2*u, cy+y2*u), c, t); };
    switch (icon) {
    case 0: line(-1,0,0,-1); line(0,-1,1,0); line(-.7f,0,-.7f,1); line(.7f,0,.7f,1); line(-.7f,1,.7f,1); break;
    case 1: line(-1,-.7f,1,-.7f); line(-1,0,1,0); line(-1,.7f,1,.7f); break;
    case 2: d->AddTriangle(ImVec2(cx-u*.6f,cy-u), ImVec2(cx+u,cy), ImVec2(cx-u*.6f,cy+u), c, t); break;
    case 3: d->AddCircle(ImVec2(cx,cy), u*.7f, c, 0, t); line(-1.1f,0,-.4f,0); line(.4f,0,1.1f,0); line(0,-1.1f,0,-.4f); line(0,.4f,0,1.1f); break;
    case 4: d->AddCircle(ImVec2(cx,cy), u, c, 0, t); d->AddCircleFilled(ImVec2(cx,cy), u*.45f, c); break;
    case 5: d->AddCircle(ImVec2(cx,cy-u*.45f), u*.45f, c, 0, t); line(-1,1,-.5f,.3f); line(-.5f,.3f,.5f,.3f); line(.5f,.3f,1,1); break;
    case 6: line(-.4f,-.8f,-1,0); line(-1,0,-.4f,.8f); line(.4f,-.8f,1,0); line(1,0,.4f,.8f); break;
    case 7: d->AddCircle(ImVec2(cx,cy), u, c, 0, t); line(0,-.1f,0,.55f); line(0,-.55f,0,-.45f); break;
    case 8: d->AddCircle(ImVec2(cx,cy), u*.4f, c, 0, t); d->AddCircle(ImVec2(cx,cy), u, c, 8, t); break;
    default: line(-1.1f,0,-.5f,0); line(-.5f,0,-.1f,-1); line(-.1f,-1,.3f,1); line(.3f,1,.6f,0); line(.6f,0,1.1f,0); break;
    }
    d->AddText(ImVec2(p.x+40*scale, cy - ImGui::GetFontSize()/2), c, label);
    ImGui::PopID();
    return clicked;
}

void ApplyUiTheme() {
    static const ImVec4 accents[] = {
        ImVec4(0.72f, 0.76f, 0.82f, 1.0f), // Graphite / silver
        ImVec4(0.28f, 0.72f, 0.94f, 1.0f), // Arctic blue
        ImVec4(0.28f, 0.78f, 0.57f, 1.0f), // Emerald
        ImVec4(0.64f, 0.48f, 0.94f, 1.0f), // Violet
        ImVec4(0.94f, 0.66f, 0.28f, 1.0f), // Amber
        ImVec4(0.94f, 0.42f, 0.58f, 1.0f)  // Rose
    };
    g_themeIndex = std::clamp(g_themeIndex, 0, 5);
    g_themeAccent = accents[g_themeIndex];
    ImGuiStyle& s = ImGui::GetStyle();
    const ImVec4 accent = g_themeAccent;
    const ImVec4 soft(accent.x * 0.24f, accent.y * 0.24f, accent.z * 0.24f, 0.88f);
    const ImVec4 hover(accent.x * 0.34f, accent.y * 0.34f, accent.z * 0.34f, 0.96f);
    const ImVec4 active(accent.x * 0.48f, accent.y * 0.48f, accent.z * 0.48f, 1.0f);
    s.Colors[ImGuiCol_Border] = ImVec4(accent.x, accent.y, accent.z, 0.30f);
    s.Colors[ImGuiCol_Separator] = ImVec4(accent.x, accent.y, accent.z, 0.24f);
    s.Colors[ImGuiCol_FrameBg] = ImVec4(0.10f, 0.12f, 0.15f, 0.78f);
    s.Colors[ImGuiCol_FrameBgHovered] = ImVec4(soft.x, soft.y, soft.z, 0.92f);
    s.Colors[ImGuiCol_FrameBgActive] = ImVec4(hover.x, hover.y, hover.z, 0.96f);
    s.Colors[ImGuiCol_Button] = soft;
    s.Colors[ImGuiCol_ButtonHovered] = hover;
    s.Colors[ImGuiCol_ButtonActive] = active;
    s.Colors[ImGuiCol_Header] = ImVec4(accent.x, accent.y, accent.z, 0.18f);
    s.Colors[ImGuiCol_HeaderHovered] = ImVec4(accent.x, accent.y, accent.z, 0.30f);
    s.Colors[ImGuiCol_HeaderActive] = ImVec4(accent.x, accent.y, accent.z, 0.42f);
    s.Colors[ImGuiCol_CheckMark] = accent;
    s.Colors[ImGuiCol_SliderGrab] = ImVec4(accent.x, accent.y, accent.z, 0.76f);
    s.Colors[ImGuiCol_SliderGrabActive] = accent;
    s.Colors[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.32f);
    s.Colors[ImGuiCol_NavHighlight] = accent;
    s.Colors[ImGuiCol_ChildBg] = ImVec4(0.16f, 0.18f, 0.21f, 0.24f);
    s.Colors[ImGuiCol_PopupBg] = ImVec4(0.055f, 0.065f, 0.08f, 0.97f);
}

void DrawHudPanel(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 fill, ImU32 edge, float rounding = 7.0f) {
    dl->AddRectFilled(a, b, fill, rounding);
    dl->AddRect(a, b, edge, rounding, 0, 1.0f);
}
void HudStudioTab() {
    ImGui::Text(T("СТУДИЯ HUD"));
    ImGui::TextDisabled(T("Предпросмотр 4:3  //  эталон 800 × 600"));
    ImGui::Separator();

    const float avail = ImGui::GetContentRegionAvail().x;
    const float previewW = std::min(560.0f, avail * 0.64f);
    ImGui::BeginChild("hud_preview_area", ImVec2(previewW, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled(T("ПРЕДПРОСМОТР МАКЕТА  •  ПРИМЕР ЗНАЧЕНИЙ"));
    const float w = std::max(320.0f, ImGui::GetContentRegionAvail().x - 12.0f);
    const float h = w * 0.75f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 q(p.x + w, p.y + h);
    ImDrawList* d = ImGui::GetWindowDrawList();

    d->AddRectFilled(p, q, IM_COL32(23,26,30,255), 5.0f);
    d->AddRect(p, q, IM_COL32(100,108,118,180), 5.0f, 0, 1.0f);
    for (int i = 1; i < 4; ++i) {
        const float yy = p.y + h * (0.20f * i);
        d->AddLine(ImVec2(p.x + 8.0f, yy), ImVec2(q.x - 8.0f, yy), IM_COL32(120,130,142,13), 1.0f);
    }

    const ImU32 accent = g_hudAccent == 1 ? IM_COL32(72,190,224,255) :
                         g_hudAccent == 2 ? IM_COL32(220,165,82,255) :
                                            IM_COL32(190,198,208,255);
    const ImU32 fill = g_hudStyle == 1 ? IM_COL32(18,20,22,(int)(235*g_hudOpacity)) :
                                         IM_COL32(12,15,19,(int)(225*g_hudOpacity));
    const ImU32 edge = g_hudStyle == 2 ? IM_COL32(160,170,180,(int)(100*g_hudOpacity)) :
                                         IM_COL32(155,166,180,(int)(190*g_hudOpacity));
    const float s = g_hudScale;
    // Scale the complete HUD layout around the preview center, not just the bomb glyph.
    auto sx = [&](float x) { return 0.5f + (x - 0.5f) * s; };
    auto sy = [&](float y) { return 0.5f + (y - 0.5f) * s; };
    auto panel = [&](float x1, float y1, float x2, float y2) {
        DrawHudPanel(d, ImVec2(p.x+sx(x1)*w,p.y+sy(y1)*h), ImVec2(p.x+sx(x2)*w,p.y+sy(y2)*h), fill, edge, 6.0f*s);
    };
    auto label = [&](float x, float y, const char* value, ImU32 color=IM_COL32(238,241,245,255)) {
        d->AddText(ImGui::GetFont(), ImGui::GetFontSize()*s, ImVec2(p.x+sx(x)*w,p.y+sy(y)*h), color, value);
    };

    if (g_hudFps || g_hudPing) {
        panel(0.025f,0.035f,0.34f,0.125f);
        std::string metrics;
        if (g_hudFps) metrics += "FPS  299";
        if (g_hudFps && g_hudPing) metrics += "     ";
        if (g_hudPing) metrics += "PING  23";
        label(0.050f,0.066f,metrics.c_str(),accent);
    }

    if (g_hudScore || g_hudTimer) {
        panel(0.365f,0.035f,0.635f,0.135f);
        std::string round;
        if (g_hudScore) round = "CT  0     0  T";
        if (g_hudTimer) round += (g_hudScore ? "     " : "") + std::string("1:42");
        label(0.395f,0.078f,round.c_str(),accent);
    }

    if (g_hudArmor || g_hudHealth) {
        panel(0.025f,0.865f,0.445f,0.975f);
        std::string status;
        if (g_hudArmor) status += "ARMOR  100";
        if (g_hudArmor && g_hudHealth) status += "       ";
        if (g_hudHealth) status += "HEALTH  100";
        label(0.055f,0.902f,status.c_str());
    }

    if (g_hudRadar) {
        const ImVec2 rc(p.x + sx(0.105f)*w, p.y + sy(0.355f)*h);
        const float rr = 0.078f*w*s;
        d->AddCircleFilled(rc, rr, IM_COL32(13,17,20,220), 40);
        d->AddCircle(rc, rr, edge, 40, 1.0f);
        d->AddLine(ImVec2(rc.x-rr*0.78f,rc.y),ImVec2(rc.x+rr*0.78f,rc.y),IM_COL32(150,160,170,75));
        d->AddLine(ImVec2(rc.x,rc.y-rr*0.78f),ImVec2(rc.x,rc.y+rr*0.78f),IM_COL32(150,160,170,75));
        d->AddLine(ImVec2(rc.x,rc.y),ImVec2(rc.x+rr*0.32f,rc.y-rr*0.38f),accent,1.4f);
        d->AddCircleFilled(rc,2.4f,accent,12);
    }

    if (g_hudWeapon || g_hudAmmo) {
        panel(0.70f,0.765f,0.975f,0.835f);
        if (g_hudWeapon) label(0.725f,0.787f,"AK-47",accent);
        if (g_hudAmmo) label(g_hudWeapon ? 0.875f : 0.735f,0.787f,"30 / 90");
    }

    if (g_hudBomb) {
        // Original CS-style bomb silhouette, restyled to match the custom HUD.
        const ImVec2 b(p.x+sx(0.035f)*w,p.y+sy(0.765f)*h);
        const float z = 1.0f*s;
        d->AddRectFilled(ImVec2(b.x+5*z,b.y+8*z),ImVec2(b.x+25*z,b.y+25*z),fill,3*z);
        d->AddRect(ImVec2(b.x+5*z,b.y+8*z),ImVec2(b.x+25*z,b.y+25*z),accent,3*z,0,1.4f*z);
        d->AddRectFilled(ImVec2(b.x+11*z,b.y+3*z),ImVec2(b.x+19*z,b.y+9*z),accent,1.5f*z);
        d->AddLine(ImVec2(b.x+15*z,b.y+12*z),ImVec2(b.x+15*z,b.y+21*z),accent,1.3f*z);
        d->AddLine(ImVec2(b.x+11*z,b.y+16*z),ImVec2(b.x+19*z,b.y+16*z),accent,1.3f*z);
    }

    if (g_hudMoney) {
        panel(0.79f,0.865f,0.975f,0.975f);
        label(0.815f,0.902f,"$ 16000",accent);
    }

    ImGui::Dummy(ImVec2(w,h));
    ImGui::TextDisabled(T("Здесь показаны условные значения. Редактор пока не получает данные из игры."));
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("hud_controls", ImVec2(0,0), ImGuiChildFlags_Borders);
    ImGui::Text(T("ВНЕШНИЙ ВИД"));
    const char* styles[] = {T("Графит"), T("Классический"), T("Минимализм")};
    if (ImGui::Combo(T("Стиль"),&g_hudStyle,styles,IM_ARRAYSIZE(styles))) SaveExtras();
    const char* accents[] = {T("Серебро"), T("Ледяной голубой"), T("Янтарный")};
    if (ImGui::Combo(T("Акцентный цвет"),&g_hudAccent,accents,IM_ARRAYSIZE(accents))) SaveExtras();
    ImGui::SliderFloat(T("Масштаб HUD"),&g_hudScale,0.75f,1.35f,"%.2f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Масштабирует все элементы HUD в предпросмотре: панели, текст, радар и значок бомбы."));
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveExtras();
    ImGui::SliderFloat(T("Непрозрачность панелей"),&g_hudOpacity,0.35f,1.0f,"%.2f");
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveExtras();

    ImGui::Separator();
    ImGui::Text(T("ЭЛЕМЕНТЫ HUD"));
    auto toggle = [](const char* name, bool& value) {
        if (ImGui::Checkbox(name,&value)) SaveExtras();
    };
    toggle(T("FPS"),g_hudFps);
    toggle(T("Пинг"),g_hudPing);
    toggle(T("Счёт команд"),g_hudScore);
    toggle(T("Таймер раунда"),g_hudTimer);
    toggle(T("Броня"),g_hudArmor);
    toggle(T("Здоровье"),g_hudHealth);
    toggle(T("Деньги"),g_hudMoney);
    toggle(T("Радар"),g_hudRadar);
    toggle(T("Оружие"),g_hudWeapon);
    toggle(T("Патроны"),g_hudAmmo);
    toggle(T("Значок бомбы (инвентарь)"),g_hudBomb);

    ImGui::Separator();
    if (ImGui::Button(T("Восстановить настройки HUD"))) {
        g_hudStyle=0; g_hudAccent=0; g_hudScale=1.0f; g_hudOpacity=0.88f;
        g_hudFps=g_hudPing=g_hudScore=g_hudTimer=g_hudArmor=g_hudHealth=true;
        g_hudMoney=g_hudRadar=g_hudWeapon=g_hudAmmo=g_hudBomb=true;
        SaveExtras();
    }
    ImGui::TextDisabled(T("Эталонное разрешение: 800 × 600"));
    ImGui::TextDisabled(T("Только предпросмотр — файлы игры не изменяются."));
    ImGui::EndChild();
}

void RenderUI() {
    ImGui::GetIO().FontGlobalScale = g_uiScale;
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0,0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::Begin("CS TOOLKIT  //  VISUAL CONFIGURATOR", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImDrawList* bg = ImGui::GetWindowDrawList();
    const float h = io.DisplaySize.y;
    bg->AddQuadFilled(ImVec2(h*0.55f,0), ImVec2(h*0.85f,0), ImVec2(h*0.30f,h), ImVec2(0,h), IM_COL32(255,255,255,9));
    const float scale = ImGui::GetFontSize() / 17.0f;
    ImGui::BeginChild("nav", ImVec2(190*scale, 0), ImGuiChildFlags_Borders);
    ImGui::Text("CS TOOLKIT");
    ImGui::TextDisabled("v0.9.1");
    const char* pages[] = { T("Главная"), T("Серверы"), T("Демки"), T("Прицел"), T("Цвет"), T("Профили"), T("Скрипты"), T("О программе"), T("Настройки"), T("Конфиги"), T("СТУДИЯ HUD") };
    const int order[] = { 0, 1, 2, 10, 3, 4, 5, 6, 8, 7, 9 };
    for (int n = 0; n < 11; ++n) {
        if (n == 0 || n == 4 || n == 5 || n == 8) {
            ImGui::Spacing();
            ImGui::TextDisabled("%s", n == 0 ? T("ИГРА") : n == 4 ? "HUD" : n == 5 ? T("ПРИЦЕЛ") : T("ПРОГРАММА"));
        }
        const int i = order[n];
        if (NavButton(i, pages[i], g_page == i, scale)) g_page = i;
    }
    ImGui::Spacing();
    ImGui::Separator();
    const bool inGame = g_game && IsWindow(g_game);
    ImGui::TextColored(inGame ? ImVec4(0.45f,0.85f,0.55f,1) : ImVec4(0.55f,0.57f,0.62f,1), inGame ? T("Игра запущена") : T("Игра не запущена"));
    ImGui::Spacing();
    if (ImGui::Button(T("Свернуть в трей"), ImVec2(-FLT_MIN, 0))) { g_menuVisible = false; ShowWindow(g_mainWindow, SW_HIDE); }
    if (ImGui::Button(T("Выход"), ImVec2(-FLT_MIN, 0))) PostMessageW(g_mainWindow, WM_CLOSE, 0, 0);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("content");
    {

        if (g_page == 0) { Fade(20); DashboardTab();  }
        if (g_page == 1) { Fade(21); ServersTab();  }
        if (g_page == 2) { Fade(22); DemosTab();  }
        if (g_page == 10) { Fade(24); HudStudioTab(); }
        if (g_page == 3) {
            Fade(1);
            ImGui::Columns(2,nullptr,false);
            ImGui::Text(T("РЕДАКТОР ПРИЦЕЛА"));
            ImGui::Checkbox(T("Показывать оверлей"),&g_overlayEnabled);
            const char* types[] = { T("Точка"), T("Линии"), T("Точка и линии"), T("Т-образный"), T("Окружность") };
            for (int t = 0; t < 5; ++t)
                if (ImGui::RadioButton(types[t], CrosshairType() == t)) SetCrosshairType(t);
            ImGui::Spacing();
            ImGui::BeginDisabled(!g_dotEnabled);
            Number(T("Размер точки"),&g_dotSize,0.0f,12.0f,"%.1f px");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!g_linesEnabled);
            Number(T("Длина линий"),&g_lineLength,0.0f,30.0f,"%.1f px");
            Number(T("Зазор"),&g_gap,0.0f,24.0f,"%.1f px");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!g_linesEnabled && !g_circle);
            Number(T("Толщина"),&g_lineThickness,1.0f,8.0f,"%.1f px");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!g_circle);
            Number(T("Радиус"),&g_radius,3.0f,40.0f,"%.1f px");
            ImGui::EndDisabled();
            Number(T("Непрозрачность"),&g_opacity,0.1f,1.0f,"%.2f");
            ImGui::NextColumn();
            ImGui::Text(T("ПРЕДПРОСМОТР"));
            DrawPreview();
            ImGui::TextDisabled(T("Автоопределение AWP без интеграции с игрой недоступно."));
            ImGui::TextDisabled(T("Оверлей следует за окном игры."));
            ImGui::Separator();
            ImGui::Text(T("ШТАТНЫЙ ПРИЦЕЛ CS 1.6"));
            ImGui::TextDisabled(T("Сделать штатный прицел чёрным и полупрозрачным."));
            static bool copyStatus = false;
            if (ImGui::Button(T("КОПИРОВАТЬ КОМАНДЫ"), ImVec2(250,38))) {
                copyStatus = CopyTextToClipboard(L"cl_crosshair_color \"0 0 0\"; cl_crosshair_translucent 1");
            }
            ImGui::SameLine();
            if (copyStatus) ImGui::TextColored(ImVec4(0.86f,0.88f,0.91f,1.0f), T("СКОПИРОВАНО"));
            ImGui::Columns(1);
            
        }
        if (g_page == 4) {
            Fade(2);
            ImGui::Text(T("ПАЛИТРА"));
            ImGui::Checkbox(T("Радуга"),&g_rainbow);
            Number(T("Скорость радуги"),&g_rainbowSpeed,0.05f,2.0f,"%.2f");
            ImGui::Separator();
            float palette[3] = { GetRValue(g_color)/255.0f, GetGValue(g_color)/255.0f, GetBValue(g_color)/255.0f };
            if (ImGui::ColorPicker3(T("Выбор цвета"), palette, ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHex)) {
                RgbToHsv(palette[0], palette[1], palette[2], g_hue, g_saturation, g_value);
                g_rainbow = false;
            }
            Number(T("Оттенок"),&g_hue,0.0f,360.0f,T("%.0f°"));
            Number(T("Насыщенность"),&g_saturation,0.0f,1.0f);
            Number(T("Яркость"),&g_value,0.0f,1.0f);
            int r=GetRValue(g_color), gg=GetGValue(g_color), b=GetBValue(g_color);
            ImGui::Text("RGB  %d  %d  %d",r,gg,b);
            
        }
        if (g_page == 5) {
            Fade(3);
            ImGui::InputText(T("Имя профиля"),g_profileName,sizeof(g_profileName));
            if (ImGui::Button(T("Сохранить профиль"))) {
                std::wstring name = Wide(g_profileName);
                for (auto& ch : name) if (wcschr(L"=[];", ch)) ch = L'_';
                if (!name.empty()) {
                    SaveSettings();
                    WritePrivateProfileStringW(L"Profiles", name.c_str(), Serialize().c_str(), SettingsPath().c_str());
                    RefreshProfiles();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button(T("Удалить профиль"))) {
                const std::wstring name = Wide(g_profileName);
                if (!name.empty()) WritePrivateProfileStringW(L"Profiles", name.c_str(), nullptr, SettingsPath().c_str());
                RefreshProfiles();
            }
            ImGui::SameLine();
            if (ImGui::Button(T("Экспорт"))) CopyTextToClipboard(Serialize().c_str());
            ImGui::SameLine();
            static bool importFailed = false;
            if (ImGui::Button(T("Импорт"))) {
                const char* clip = ImGui::GetClipboardText();
                importFailed = !clip || !Deserialize(Wide(clip));
            }
            if (importFailed) ImGui::TextDisabled(T("В буфере нет настроек CS Toolkit."));
            for (const auto& name : g_profiles) {
                const std::string label = Utf8(name);
                if (ImGui::Selectable(label.c_str(), label == g_profileName)) {
                    wchar_t data[1024]{};
                    GetPrivateProfileStringW(L"Profiles", name.c_str(), L"", data, 1024, SettingsPath().c_str());
                    if (Deserialize(data)) strncpy_s(g_profileName, label.c_str(), _TRUNCATE);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button(T("Папка настроек"))) {
                const std::wstring p = SettingsDir(); ShellExecuteW(nullptr,L"open",p.c_str(),nullptr,nullptr,SW_SHOW);
            }
            ImGui::TextDisabled(T("Настройки сохраняются в %%APPDATA%%\\CS Toolkit\\settings.ini."));
            
        }
        if (g_page == 6) {
            Fade(4);
            ImGui::Text(T("СКРИПТЫ AUTOHOTKEY"));
            ImGui::TextDisabled(T("Выберите свой файл .ahk. Содержимое скрипта не меняется."));
            ImGui::Separator();
            ImGui::TextWrapped("%ls", g_ahkScript[0] ? g_ahkScript : (TW(L"Скрипт не выбран")));
            if (ImGui::Button(T("ВЫБРАТЬ .AHK")) && BrowseAhkScript()) SaveSettings();
            ImGui::SameLine();
            if (ImGui::Button(T("СОХРАНИТЬ ПУТЬ"))) SaveSettings();
            ImGui::Spacing();
            const bool running = IsAhkRunning();
            if (running) {
                ImGui::TextColored(ImVec4(0.86f,0.88f,0.91f,1.0f), T("РАБОТАЕТ  |  PID %lu"), (unsigned long)g_ahkPid);
            } else {
                ImGui::TextDisabled(T("ОСТАНОВЛЕН"));
            }
            ImGui::BeginDisabled(!g_ahkScript[0] || running);
            if (ImGui::Button(T("ЗАПУСТИТЬ"), ImVec2(170,38))) StartAhkScript();
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!running);
            if (ImGui::Button(T("ОСТАНОВИТЬ"), ImVec2(170,38))) StopAhkScript();
            ImGui::EndDisabled();
            ImGui::TextWrapped(T("Скрипт запускается через AutoHotkey, установленный в Windows. Приложение может остановить то, что запустило."));
            
        }
        if (g_page == 7) {
            Fade(5);
            ImGui::TextWrapped(T("CS Toolkit - внешняя утилита. Она не внедряется в игру и не меняет её память."));
            ImGui::TextWrapped(T("В эксклюзивном полноэкранном режиме оверлей может быть не виден. Лучше оконный режим."));
            
        }
        if (g_page == 8) {
            Fade(6);
            ImGui::Text(T("ИНТЕРФЕЙС"));
            const char* themeNames[] = { "Graphite / Silver", "Arctic Blue", "Emerald", "Violet", "Amber", "Rose" };
            if (ImGui::Combo(T("Цветовая тема"), &g_themeIndex, themeNames, IM_ARRAYSIZE(themeNames))) {
                ApplyUiTheme();
                SaveExtras();
            }
            const ImVec4 themeSwatches[] = {
                ImVec4(0.72f,0.76f,0.82f,1), ImVec4(0.28f,0.72f,0.94f,1),
                ImVec4(0.28f,0.78f,0.57f,1), ImVec4(0.64f,0.48f,0.94f,1),
                ImVec4(0.94f,0.66f,0.28f,1), ImVec4(0.94f,0.42f,0.58f,1)
            };
            for (int i = 0; i < IM_ARRAYSIZE(themeSwatches); ++i) {
                ImGui::PushID(i);
                if (ImGui::ColorButton("##theme", themeSwatches[i], ImGuiColorEditFlags_NoTooltip, ImVec2(24,24)) && g_themeIndex != i) {
                    g_themeIndex = i;
                    ApplyUiTheme();
                    SaveExtras();
                }
                if (i + 1 < IM_ARRAYSIZE(themeSwatches)) ImGui::SameLine();
                ImGui::PopID();
            }
            ImGui::Spacing();
            const char* languages[] = { "Русский", "Українська", "English" };
            if (ImGui::Combo(T("Язык"), &g_lang, languages, 3)) SaveSettings();
            ImGui::SliderFloat(T("Масштаб"), &g_uiScale, 0.8f, 1.5f, "%.2f");
            if (ImGui::IsItemDeactivatedAfterEdit()) SaveExtras();
            bool autostart = AutostartEnabled();
            if (ImGui::Checkbox(T("Запускать вместе с Windows (в трее)"), &autostart)) SetAutostart(autostart);
            ImGui::Checkbox(T("Оверлей только при активной игре"), &g_activeOnly);
            ImGui::Separator();
            ImGui::Text(T("ИСПОЛНЯЕМЫЕ ФАЙЛЫ ИГР"));
            static char game[64]{};
            ImGui::InputText("##game", game, sizeof(game));
            ImGui::SameLine();
            if (ImGui::Button(T("Добавить")) && game[0]) {
                std::wstring name = Wide(game);
                for (auto& ch : name) if (ch == L';') ch = L'_';
                g_games.push_back(name); game[0] = 0; g_nextSearch = 0; SaveSettings();
            }
            for (size_t i = 0; i < g_games.size(); ++i) {
                ImGui::PushID((int)i);
                const bool remove = ImGui::SmallButton(T("Удалить"));
                ImGui::SameLine(); ImGui::TextUnformatted(Utf8(g_games[i]).c_str());
                ImGui::PopID();
                if (remove) { g_games.erase(g_games.begin() + i); g_game = nullptr; g_nextSearch = 0; SaveSettings(); break; }
            }
            ImGui::Separator();
            if (ImGui::BeginCombo(T("Клавиша меню"), kHotkeys[g_hotkey].name)) {
                for (int i = 0; i < 4; ++i)
                    if (ImGui::Selectable(kHotkeys[i].name, i == g_hotkey)) ApplyMenuHotkey(i);
                ImGui::EndCombo();
            }
            ImGui::Separator();
            ImGui::Text(T("Файл настроек:"));
            const std::wstring appPath = SettingsPath();
            ImGui::TextWrapped("%ls", appPath.c_str());
            
        }
        if (g_page == 9) { Fade(23); ConfigsTab(); }
    }
    ImGui::EndChild();
    // Autosave after a click, slider drag or text entry.
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ImGui::IsKeyReleased(ImGuiKey_Enter)) SaveSettings();
    ImGui::End();
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE instanceMutex = CreateMutexW(nullptr, FALSE, L"Local\\CSToolkit");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"CSToolkitMain", nullptr)) PostMessageW(other, WM_APP, 0, 0);
        if (instanceMutex) CloseHandle(instanceMutex);
        return 0;
    }
    LoadSettings();
    LoadExtras();
    WNDCLASSEXW wc{sizeof(wc),CS_CLASSDC,WndProc,0,0,instance,nullptr,nullptr,nullptr,nullptr,L"CSToolkitMain",nullptr};
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    g_mainWindow=CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName,L"CS Toolkit",WS_POPUP,100,100,1000,700,nullptr,nullptr,wc.hInstance,nullptr);
    if (!g_mainWindow) { UnregisterClassW(wc.lpszClassName,wc.hInstance); return 1; }
    ApplyMenuHotkey(g_hotkey);
    if (!RegisterHotKey(g_mainWindow, 2, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'Q'))
        MessageBoxW(nullptr, TW(L"Ctrl+Shift+Q занято другой программой. Используйте кнопку «Выход»."), L"CS Toolkit", MB_OK | MB_ICONWARNING);
    if (!CreateDeviceD3D(g_mainWindow) || !CreateRenderTarget()) {
        MessageBoxW(nullptr, L"CS Toolkit could not initialize Direct3D. Update your graphics driver or try another Windows session.", L"CS Toolkit", MB_OK | MB_ICONERROR);
        Cleanup(); DestroyWindow(g_mainWindow); UnregisterClassW(wc.lpszClassName,wc.hInstance); return 1;
    }
    if (!CreateOverlayWindow(instance)) {
        MessageBoxW(nullptr, TW(L"Не удалось создать окно оверлея."), L"CS Toolkit", MB_OK | MB_ICONERROR);
        Cleanup(); DestroyWindow(g_mainWindow); UnregisterClassW(wc.lpszClassName,wc.hInstance); return 1;
    }
    AddTrayIcon(g_mainWindow);
    g_menuVisible = !wcsstr(commandLine, L"--tray");
    ShowWindow(g_mainWindow, g_menuVisible ? SW_SHOW : SW_HIDE); UpdateWindow(g_mainWindow);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io=ImGui::GetIO(); io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGuiStyle& style=ImGui::GetStyle();
    style.WindowRounding=0; style.FrameRounding=6; style.GrabRounding=6; style.ScrollbarRounding=7;
    style.WindowPadding=ImVec2(24,20); style.FramePadding=ImVec2(11,7); style.ItemSpacing=ImVec2(10,9);
    style.ScrollbarSize=13; style.FrameBorderSize=1; style.WindowBorderSize=0;
    // Graphite: strip the hue from every default colour, then set the surfaces.
    for (ImVec4& c : style.Colors) {
        const float l = 0.30f * c.x + 0.59f * c.y + 0.11f * c.z;
        c = ImVec4(l, l * 1.02f, l * 1.06f, c.w);
    }
    auto grey = [&](ImGuiCol id, float l) { style.Colors[id] = ImVec4(l, l * 1.03f, l * 1.08f, 1.0f); };
    grey(ImGuiCol_WindowBg,0.055f); grey(ImGuiCol_PopupBg,0.08f); grey(ImGuiCol_Border,0.22f);
    grey(ImGuiCol_FrameBg,0.11f); grey(ImGuiCol_FrameBgHovered,0.16f); grey(ImGuiCol_FrameBgActive,0.20f);
    grey(ImGuiCol_Button,0.15f); grey(ImGuiCol_ButtonHovered,0.24f); grey(ImGuiCol_ButtonActive,0.32f);
    grey(ImGuiCol_Header,0.18f); grey(ImGuiCol_HeaderHovered,0.25f); grey(ImGuiCol_HeaderActive,0.32f);
    grey(ImGuiCol_Tab,0.10f); grey(ImGuiCol_TabHovered,0.28f); grey(ImGuiCol_TabSelected,0.21f);
    grey(ImGuiCol_CheckMark,0.82f); grey(ImGuiCol_SliderGrab,0.55f); grey(ImGuiCol_SliderGrabActive,0.80f);
    style.Colors[ImGuiCol_Border] = ImVec4(0.75f,0.77f,0.80f,0.35f);
    style.Colors[ImGuiCol_FrameBg].w = 0.70f;
    style.Colors[ImGuiCol_Button].w = 0.75f;
    style.ChildRounding = 16; style.FrameRounding = 11; style.GrabRounding = 11; style.PopupRounding = 11; style.ScrollbarRounding = 11; style.TabRounding = 11;
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0.55f,0.57f,0.62f,0.05f);
    const float dpi = GetDpiForWindow(g_mainWindow) / 96.0f;
    style.FramePadding = ImVec2(14,8); style.ItemSpacing = ImVec2(12,11);
    style.ScaleAllSizes(dpi);
    ApplyUiTheme();
    // Segoe UI with Cyrillic glyphs, so Russian server names are readable.
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES)
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 17.0f*dpi, nullptr, io.Fonts->GetGlyphRangesCyrillic());
    const int corners = 2; // rounded window on Windows 11
    DwmSetWindowAttribute(g_mainWindow, 33, &corners, sizeof(corners));
    ImGui_ImplWin32_Init(g_mainWindow);
    ImGui_ImplDX11_Init(g_device,g_context);

    MSG msg{};
    while(g_running) {
        MsgWaitForMultipleObjectsEx(0, nullptr, g_menuVisible ? 16 : 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(msg.message==WM_QUIT) { g_running=false; break; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if(!g_running) break;
        UpdateColor();
        UpdateOverlay();
        if (!g_menuVisible) continue;
        ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
        RenderUI();
        ImGui::Render();
        const float clear[4]={0.035f,0.04f,0.048f,1.0f};
        if (g_target) {
            g_context->OMSetRenderTargets(1,&g_target,nullptr);
            g_context->ClearRenderTargetView(g_target,clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }
        const HRESULT presentResult = g_swapChain->Present(1,0);
        if (presentResult == DXGI_ERROR_DEVICE_REMOVED || presentResult == DXGI_ERROR_DEVICE_RESET)
            PostMessageW(g_mainWindow, WM_CLOSE, 0, 0);
    }
    SaveSettings();
    StopAhkScript();
    ImGui_ImplDX11_Shutdown(); ImGui_ImplWin32_Shutdown(); ImGui::DestroyContext();
    Cleanup();
    if (g_mainWindow && IsWindow(g_mainWindow)) DestroyWindow(g_mainWindow);
    UnregisterClassW(wc.lpszClassName,wc.hInstance);
    return 0;
}
