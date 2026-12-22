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
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

// The Win32 backend keeps this handler declaration out of the public header in some builds.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shlwapi.lib")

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
bool g_dotEnabled = true;
bool g_linesEnabled = true;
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
    return RGB((int)((r+m)*255), (int)((g+m)*255), (int)((b+m)*255));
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
    static const wchar_t* names[] = { L"hl.exe", L"cs2.exe", L"csgo.exe", L"cstrike.exe", L"cs.exe", L"destra.exe" };
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{ sizeof(pe) };
    DWORD result = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !result; ok = Process32NextW(snap, &pe))
        for (const wchar_t* name : names)
            if (_wcsicmp(pe.szExeFile, name) == 0) result = pe.th32ProcessID;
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
    static HWND cached{};
    static ULONGLONG nextSearch = 0;
    if (cached && IsWindow(cached) && IsWindowVisible(cached)) return cached;
    cached = nullptr;
    const ULONGLONG now = GetTickCount64();
    if (now < nextSearch) return nullptr;
    nextSearch = now + 1000;
    const DWORD pid = FindGameProcessId();
    if (!pid) return nullptr;
    FindWindowData data{ pid, nullptr };
    EnumWindows(FindGameWindowProc, reinterpret_cast<LPARAM>(&data));
    return cached = data.hwnd;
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
        for (const RECT& arm : arms) if (arm.right > arm.left && arm.bottom > arm.top) FillRect(dc, &arm, brush);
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
        ShowWindow(g_overlay, SW_HIDE);
        if (g_menuVisible) {
            HMONITOR monitor = MonitorFromWindow(g_mainWindow, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(monitor, &mi))
                SetWindowPos(g_mainWindow, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top,
                    mi.rcMonitor.right-mi.rcMonitor.left, mi.rcMonitor.bottom-mi.rcMonitor.top,
                    SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            ShowWindow(g_mainWindow, SW_HIDE);
        }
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
    if (g_menuVisible) SetWindowPos(g_mainWindow, HWND_TOPMOST, pt.x, pt.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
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
    ofn.lpstrTitle = L"Select your existing AutoHotkey script";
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
    auto fail = [] { MessageBoxW(g_mainWindow, L"Could not start the script. Check that AutoHotkey is installed and the file exists.", L"CS Toolkit", MB_OK | MB_ICONERROR); };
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
    {L"DotSize",&g_dotSize,0,12}, {L"Opacity",&g_opacity,0.1f,1}, {L"RainbowSpeed",&g_rainbowSpeed,0.05f,2} };
struct BoolSetting { const wchar_t* key; bool* value; };
const BoolSetting kBools[] = { {L"OverlayEnabled",&g_overlayEnabled}, {L"DotEnabled",&g_dotEnabled}, {L"LinesEnabled",&g_linesEnabled}, {L"Rainbow",&g_rainbow} };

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

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd,msg,wp,lp)) return TRUE;
    switch(msg) {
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
    case WM_DESTROY: UnregisterHotKey(hwnd, 1); UnregisterHotKey(hwnd, 2); PostQuitMessage(0); return 0;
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
        dl->AddLine(ImVec2(c.x,c.y-gap-len),ImVec2(c.x,c.y-gap),col,t);
        dl->AddLine(ImVec2(c.x,c.y+gap),ImVec2(c.x,c.y+gap+len),col,t);
        dl->AddLine(ImVec2(c.x-gap-len,c.y),ImVec2(c.x-gap,c.y),col,t);
        dl->AddLine(ImVec2(c.x+gap,c.y),ImVec2(c.x+gap+len,c.y),col,t);
    }
    if (g_dotEnabled && g_dotSize > 0.5f) dl->AddCircleFilled(c,g_dotSize,col);
    ImGui::Dummy(size);
}

void RenderUI() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0,0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::Begin("CS TOOLKIT  //  VISUAL CONFIGURATOR", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextDisabled("BUILD 0.2.0  |  IN-GAME VISUAL TOOLS");
    ImGui::SameLine();
    if (ImGui::Button("HIDE MENU  [SHIFT+ENTER]")) { g_menuVisible = false; ShowWindow(g_mainWindow, SW_HIDE); }
    ImGui::SameLine();
    if (ImGui::Button("EXIT APP  [CTRL+SHIFT+Q]")) PostMessageW(g_mainWindow, WM_CLOSE, 0, 0);
    if (g_gameWidth > 0) ImGui::TextDisabled("GAME CLIENT: %d x %d  |  CENTER: AUTO", g_gameWidth, g_gameHeight);
    ImGui::Separator();
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Crosshair")) {
            ImGui::Columns(2,nullptr,false);
            ImGui::Text("CROSSHAIR EDITOR");
            ImGui::Checkbox("Enable overlay",&g_overlayEnabled);
            ImGui::Checkbox("Show center dot",&g_dotEnabled);
            ImGui::Checkbox("Show lines",&g_linesEnabled);
            ImGui::Spacing();
            ImGui::SliderFloat("Dot size",&g_dotSize,0.0f,12.0f,"%.1f px");
            ImGui::SliderFloat("Line length",&g_lineLength,0.0f,30.0f,"%.1f px");
            ImGui::SliderFloat("Thickness",&g_lineThickness,1.0f,8.0f,"%.1f px");
            ImGui::SliderFloat("Center gap",&g_gap,0.0f,24.0f,"%.1f px");
            ImGui::SliderFloat("Opacity",&g_opacity,0.1f,1.0f,"%.2f");
            ImGui::NextColumn();
            ImGui::Text("LIVE PREVIEW");
            DrawPreview();
            ImGui::TextDisabled("AWP profile auto-detection is not available without game integration.");
            ImGui::TextDisabled("Overlay follows the game client area.");
            ImGui::Separator();
            ImGui::Text("CS 1.6 NATIVE CROSSHAIR");
            ImGui::TextDisabled("Make the built-in crosshair black and translucent to reduce visual overlap.");
            static bool copyStatus = false;
            if (ImGui::Button("COPY CS 1.6 COMMANDS", ImVec2(250,38))) {
                copyStatus = CopyTextToClipboard(L"cl_crosshair_color \"0 0 0\"; cl_crosshair_translucent 1");
            }
            ImGui::SameLine();
            if (copyStatus) ImGui::TextColored(ImVec4(0.20f,0.90f,0.50f,1.0f), "COPIED");
            ImGui::Columns(1);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Color")) {
            ImGui::Text("COLOR PALETTE");
            ImGui::Checkbox("Rainbow animation",&g_rainbow);
            ImGui::SliderFloat("Rainbow speed",&g_rainbowSpeed,0.05f,2.0f,"%.2f");
            ImGui::Separator();
            float palette[3] = { GetRValue(g_color)/255.0f, GetGValue(g_color)/255.0f, GetBValue(g_color)/255.0f };
            if (ImGui::ColorPicker3("Palette", palette, ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHex)) {
                RgbToHsv(palette[0], palette[1], palette[2], g_hue, g_saturation, g_value);
                g_rainbow = false;
            }
            ImGui::SliderFloat("Hue",&g_hue,0.0f,360.0f,"%.0f deg");
            ImGui::SliderFloat("Saturation",&g_saturation,0.0f,1.0f);
            ImGui::SliderFloat("Brightness",&g_value,0.0f,1.0f);
            int r=GetRValue(g_color), gg=GetGValue(g_color), b=GetBValue(g_color);
            ImGui::Text("RGB  %d  %d  %d",r,gg,b);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Profiles")) {
            ImGui::InputText("Profile name",g_profileName,sizeof(g_profileName));
            if (ImGui::Button("Save settings")) SaveSettings();
            ImGui::SameLine();
            if (ImGui::Button("Open settings folder")) {
                const std::wstring p = SettingsDir(); ShellExecuteW(nullptr,L"open",p.c_str(),nullptr,nullptr,SW_SHOW);
            }
            ImGui::TextDisabled("Settings are saved on exit to %%APPDATA%%\\CS Toolkit\\settings.ini.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("AHK")) {
            ImGui::Text("AUTOHOTKEY SCRIPT MANAGER");
            ImGui::TextDisabled("Select and manage your existing .ahk file. Script logic stays unchanged.");
            ImGui::Separator();
            ImGui::TextWrapped("%ls", g_ahkScript[0] ? g_ahkScript : (L"No script selected"));
            if (ImGui::Button("BROWSE .AHK FILE")) BrowseAhkScript();
            ImGui::SameLine();
            if (ImGui::Button("SAVE SCRIPT PATH")) SaveSettings();
            ImGui::Spacing();
            const bool running = IsAhkRunning();
            if (running) {
                ImGui::TextColored(ImVec4(0.20f,0.90f,0.50f,1.0f), "STATUS: RUNNING  |  PID %lu", (unsigned long)g_ahkPid);
            } else {
                ImGui::TextDisabled("STATUS: STOPPED");
            }
            ImGui::BeginDisabled(!g_ahkScript[0] || running);
            if (ImGui::Button("START SCRIPT", ImVec2(170,38))) StartAhkScript();
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!running);
            if (ImGui::Button("STOP SCRIPT", ImVec2(170,38))) StopAhkScript();
            ImGui::EndDisabled();
            ImGui::TextWrapped("The app starts the selected script through its Windows file association and can stop the process it launched. If Windows has no .ahk association, install or configure AutoHotkey first.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("ABOUT")) {
            ImGui::TextWrapped("CS Toolkit is an external visual customization utility. It does not inject into the game or modify game memory.");
            ImGui::TextWrapped("The overlay may not appear in exclusive fullscreen mode. Borderless/windowed mode is recommended.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("APP")) {
            ImGui::Text("LANGUAGE & INTERFACE");
            ImGui::TextDisabled("Interface language: English.");
            ImGui::Separator();
            ImGui::Text("Application settings file:");
            const std::wstring appPath = SettingsPath();
            ImGui::TextWrapped("%ls", appPath.c_str());
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE instanceMutex = CreateMutexW(nullptr, FALSE, L"Local\\CSToolkit");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"CSToolkitMain", nullptr)) PostMessageW(other, WM_APP, 0, 0);
        if (instanceMutex) CloseHandle(instanceMutex);
        return 0;
    }
    LoadSettings();
    WNDCLASSEXW wc{sizeof(wc),CS_CLASSDC,WndProc,0,0,instance,nullptr,nullptr,nullptr,nullptr,L"CSToolkitMain",nullptr};
    RegisterClassExW(&wc);
    g_mainWindow=CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName,L"CS Toolkit",WS_POPUP,100,100,1000,700,nullptr,nullptr,wc.hInstance,nullptr);
    if (!g_mainWindow) { UnregisterClassW(wc.lpszClassName,wc.hInstance); return 1; }
    RegisterHotKey(g_mainWindow, 1, MOD_SHIFT | MOD_NOREPEAT, VK_RETURN);
    if (!RegisterHotKey(g_mainWindow, 2, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'Q'))
        MessageBoxW(nullptr, L"Ctrl+Shift+Q is used by another program. Use the Exit button.", L"CS Toolkit", MB_OK | MB_ICONWARNING);
    if (!CreateDeviceD3D(g_mainWindow) || !CreateRenderTarget()) {
        MessageBoxW(nullptr, L"CS Toolkit could not initialize Direct3D. Update your graphics driver or try another Windows session.", L"CS Toolkit", MB_OK | MB_ICONERROR);
        Cleanup(); DestroyWindow(g_mainWindow); UnregisterClassW(wc.lpszClassName,wc.hInstance); return 1;
    }
    if (!CreateOverlayWindow(instance)) {
        MessageBoxW(nullptr, L"The overlay window could not be created.", L"CS Toolkit", MB_OK | MB_ICONERROR);
        Cleanup(); DestroyWindow(g_mainWindow); UnregisterClassW(wc.lpszClassName,wc.hInstance); return 1;
    }
    g_menuVisible = true; ShowWindow(g_mainWindow,SW_SHOW); UpdateWindow(g_mainWindow);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io=ImGui::GetIO(); io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGuiStyle& style=ImGui::GetStyle();
    style.WindowRounding=0; style.FrameRounding=6; style.GrabRounding=6; style.ScrollbarRounding=7;
    style.WindowPadding=ImVec2(24,20); style.FramePadding=ImVec2(11,7); style.ItemSpacing=ImVec2(10,9);
    style.ScrollbarSize=13; style.FrameBorderSize=1; style.WindowBorderSize=0;
    style.Colors[ImGuiCol_WindowBg]=ImVec4(0.045f,0.052f,0.064f,1);
    style.Colors[ImGuiCol_ChildBg]=ImVec4(0.065f,0.075f,0.090f,1);
    style.Colors[ImGuiCol_PopupBg]=ImVec4(0.075f,0.085f,0.10f,0.98f);
    style.Colors[ImGuiCol_Border]=ImVec4(0.19f,0.22f,0.26f,0.75f);
    style.Colors[ImGuiCol_FrameBg]=ImVec4(0.105f,0.12f,0.145f,1);
    style.Colors[ImGuiCol_FrameBgHovered]=ImVec4(0.15f,0.17f,0.20f,1);
    style.Colors[ImGuiCol_FrameBgActive]=ImVec4(0.18f,0.21f,0.24f,1);
    style.Colors[ImGuiCol_Button]=ImVec4(0.13f,0.17f,0.19f,1);
    style.Colors[ImGuiCol_ButtonHovered]=ImVec4(0.19f,0.25f,0.27f,1);
    style.Colors[ImGuiCol_ButtonActive]=ImVec4(0.16f,0.31f,0.29f,1);
    style.Colors[ImGuiCol_Header]=ImVec4(0.12f,0.19f,0.19f,1);
    style.Colors[ImGuiCol_HeaderHovered]=ImVec4(0.16f,0.26f,0.25f,1);
    style.Colors[ImGuiCol_Tab]=ImVec4(0.09f,0.11f,0.13f,1);
    style.Colors[ImGuiCol_TabHovered]=ImVec4(0.18f,0.28f,0.27f,1);
    style.Colors[ImGuiCol_CheckMark]=ImVec4(0.46f,0.76f,0.68f,1);
    style.Colors[ImGuiCol_SliderGrab]=ImVec4(0.35f,0.62f,0.56f,1);
    style.Colors[ImGuiCol_SliderGrabActive]=ImVec4(0.48f,0.76f,0.68f,1);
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
