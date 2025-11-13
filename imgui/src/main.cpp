#include <windows.h>
#include <d3d9.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#define _CRT_SECURE_NO_WARNINGS
#include <tlhelp32.h>
#include <winsvc.h>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <deque>

// ImGui başlıklarını doğru şekilde include et
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx9.h"

#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "advapi32.lib")

// Globaller
LPDIRECT3D9              g_pD3D = NULL;
LPDIRECT3DDEVICE9        g_pd3dDevice = NULL;
D3DPRESENT_PARAMETERS    g_d3dpp = {};
HWND                     g_hWnd = NULL;

// Emulator globals
const char* PIPE_NAME = "\\\\.\\pipe\\933823D3-C77B-4BAE-89D7-A92B567236BC";
const char* VALORANT_EXE_NAME = "VALORANT-Win64-Shipping.exe";
const char* RIOT_CLIENT_EXE_NAME = "RiotClientServices.exe";
const char* VANGUARD_SERVICE_NAME = "vgc";
const char* VGC_EXE_NAME = "vgc.exe";
const char* VGTRAY_EXE_NAME = "vgtray.exe";

enum EmulatorStatus {
    EMULATOR_STOPPED,
    EMULATOR_STARTED,
    EMULATOR_COMPLETED,
    EMULATOR_ERROR
};

EmulatorStatus g_emulatorStatus = EMULATOR_STOPPED;
std::mutex g_emulatorMutex;
std::thread g_emulatorThread;
bool g_emulatorRunning = false;
bool g_shutdownEvent = false;
std::vector<HANDLE> g_pipeHandles;
std::mutex g_pipeMutex;
std::vector<DWORD> g_monitoredPids;
std::mutex g_monitoredPidsMutex;
bool g_isMonitoringActive = false;
std::thread g_monitorThread;

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;
    switch (msg) {
    case WM_SIZE:
        if (g_pd3dDevice && wParam != SIZE_MINIMIZED) {
            g_d3dpp.BackBufferWidth = LOWORD(lParam);
            g_d3dpp.BackBufferHeight = HIWORD(lParam);
            g_pd3dDevice->Reset(&g_d3dpp);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hWnd, msg, wParam, lParam);
}

bool CreateDeviceD3D(HWND hWnd) {
    if ((g_pD3D = Direct3DCreate9(D3D_SDK_VERSION)) == NULL)
        return false;
    ZeroMemory(&g_d3dpp, sizeof(g_d3dpp));
    g_d3dpp.Windowed = TRUE;
    g_d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_d3dpp.BackBufferFormat = D3DFMT_UNKNOWN;
    g_d3dpp.EnableAutoDepthStencil = TRUE;
    g_d3dpp.AutoDepthStencilFormat = D3DFMT_D16;
    g_d3dpp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    g_d3dpp.BackBufferWidth = 650;
    g_d3dpp.BackBufferHeight = 550;
    if (g_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &g_d3dpp, &g_pd3dDevice) < 0)
        return false;
    return true;
}

void CleanupDeviceD3D() {
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = NULL; }
    if (g_pD3D) { g_pD3D->Release(); g_pD3D = NULL; }
}

void ResetDevice() {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    if (g_pd3dDevice->Reset(&g_d3dpp) == D3D_OK) {
        ImGui_ImplDX9_CreateDeviceObjects();
    }
}

// LogBuffer struct tanımı
struct LogBuffer {
    ImVector<char> Buf;
    ImVector<int> LineOffsets;
    bool ScrollToBottom;
    std::mutex LogMutex;

    LogBuffer() {
        Buf.clear();
        LineOffsets.clear();
        LineOffsets.push_back(0);
        ScrollToBottom = false;
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(LogMutex);
        Buf.clear();
        LineOffsets.clear();
        LineOffsets.push_back(0);
    }

    void AddLog(const char* fmt, ...) {
        std::lock_guard<std::mutex> lock(LogMutex);
        int old_size = Buf.Size;
        char temp_buf[1024];
        va_list args;
        va_start(args, fmt);
        int len = _vsnprintf_s(temp_buf, sizeof(temp_buf), _TRUNCATE, fmt, args);
        va_end(args);
        if (len > 0) {
            Buf.resize(old_size + len + 1);
            memcpy(Buf.Data + old_size, temp_buf, len);
            Buf.Data[old_size + len] = 0;
            for (int i = old_size; i < old_size + len; i++)
                if (Buf.Data[i] == '\n')
                    LineOffsets.push_back(i + 1);
        }
        ScrollToBottom = true;
    }
};

// Emulator Functions
DWORD FindProcessByName(const char* name) {
    HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnapshot == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(PROCESSENTRY32);

    if (Process32First(hSnapshot, &pe)) {
        do {
            if (_stricmp(pe.szExeFile, name) == 0) {
                CloseHandle(hSnapshot);
                return pe.th32ProcessID;
            }
        } while (Process32Next(hSnapshot, &pe));
    }

    CloseHandle(hSnapshot);
    return 0;
}

void TerminateProcessByName(const char* name) {
    DWORD pid = FindProcessByName(name);
    if (pid) {
        HANDLE hProcess = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (hProcess) {
            TerminateProcess(hProcess, 0);
            WaitForSingleObject(hProcess, 5000);
            CloseHandle(hProcess);
        }
    }
}

bool StopVanguardService() {
    SC_HANDLE hSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_CONNECT);
    if (!hSCManager) return false;

    SC_HANDLE hService = OpenService(hSCManager, VANGUARD_SERVICE_NAME, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!hService) {
        CloseServiceHandle(hSCManager);
        return false;
    }

    SERVICE_STATUS_PROCESS ssp;
    DWORD dwBytesNeeded;
    bool success = false;

    if (ControlService(hService, SERVICE_CONTROL_STOP, (LPSERVICE_STATUS)&ssp)) {
        // Servis durduruldu, şimdi durumunu kontrol et
        for (int i = 0; i < 10; i++) {
            if (QueryServiceStatusEx(hService, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(SERVICE_STATUS_PROCESS), &dwBytesNeeded)) {
                if (ssp.dwCurrentState == SERVICE_STOPPED) {
                    success = true;
                    break;
                }
            }
            Sleep(500);
        }
    }

    CloseServiceHandle(hService);
    CloseServiceHandle(hSCManager);
    return success;
}

bool IsVanguardRunning() {
    SC_HANDLE hSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_CONNECT);
    if (!hSCManager) return false;

    SC_HANDLE hService = OpenService(hSCManager, VANGUARD_SERVICE_NAME, SERVICE_QUERY_STATUS);
    if (!hService) {
        CloseServiceHandle(hSCManager);
        return false;
    }

    SERVICE_STATUS_PROCESS ssp;
    DWORD dwBytesNeeded;
    bool isRunning = false;

    if (QueryServiceStatusEx(hService, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(SERVICE_STATUS_PROCESS), &dwBytesNeeded)) {
        isRunning = (ssp.dwCurrentState == SERVICE_RUNNING);
    }

    CloseServiceHandle(hService);
    CloseServiceHandle(hSCManager);
    return isRunning;
}

bool IsRunningAsAdmin() {
    HANDLE hToken = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return false;
    }

    TOKEN_ELEVATION elevation;
    DWORD dwSize;
    bool isAdmin = false;

    if (GetTokenInformation(hToken, TokenElevation, &elevation, sizeof(elevation), &dwSize)) {
        isAdmin = elevation.TokenIsElevated;
    }

    CloseHandle(hToken);
    return isAdmin;
}

bool TestNamedPipeCreation() {
    HANDLE hPipe = CreateNamedPipeA(
        PIPE_NAME,
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        4096,
        4096,
        0,
        NULL
    );

    if (hPipe == INVALID_HANDLE_VALUE) {
        return false;
    }

    CloseHandle(hPipe);
    return true;
}

void HandlePipeClient(HANDLE hPipe) {
    char buffer[4096];
    DWORD dwRead, dwWritten;

    while (!g_shutdownEvent) {
        if (ReadFile(hPipe, buffer, sizeof(buffer) - 1, &dwRead, NULL)) {
            buffer[dwRead] = 0;
            WriteFile(hPipe, buffer, dwRead, &dwWritten, NULL);
        }
        else {
            break;
        }
        Sleep(100);
    }
    CloseHandle(hPipe);
}

void StartNamedPipeListener() {
    while (!g_shutdownEvent) {
        HANDLE hPipe = CreateNamedPipeA(
            PIPE_NAME,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            4096,
            4096,
            0,
            NULL
        );

        if (hPipe != INVALID_HANDLE_VALUE) {
            if (ConnectNamedPipe(hPipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED) {
                std::lock_guard<std::mutex> lock(g_pipeMutex);
                g_pipeHandles.push_back(hPipe);
                std::thread(HandlePipeClient, hPipe).detach();
            }
            else {
                CloseHandle(hPipe);
            }
        }
        Sleep(1000);
    }
}

void CloseAllPipes() {
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    for (HANDLE h : g_pipeHandles) {
        CloseHandle(h);
    }
    g_pipeHandles.clear();
}

void MonitorNewProcesses() {
    while (g_isMonitoringActive && !g_shutdownEvent) {
        DWORD pid = FindProcessByName(VALORANT_EXE_NAME);
        if (pid) {
            std::lock_guard<std::mutex> lock(g_monitoredPidsMutex);
            bool found = false;
            for (DWORD p : g_monitoredPids) {
                if (p == pid) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                g_monitoredPids.push_back(pid);
            }
        }
        Sleep(500);
    }
}

void StartProcessMonitoring() {
    std::lock_guard<std::mutex> lock(g_monitoredPidsMutex);
    g_monitoredPids.clear();
    g_isMonitoringActive = true;
    g_monitorThread = std::thread(MonitorNewProcesses);
    g_monitorThread.detach();
}

void StopProcessMonitoring() {
    g_isMonitoringActive = false;
    if (g_monitorThread.joinable()) {
        g_monitorThread.join();
    }
}

void KillMonitoredExecutables() {
    std::lock_guard<std::mutex> lock(g_monitoredPidsMutex);
    for (DWORD pid : g_monitoredPids) {
        HANDLE hProcess = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (hProcess) {
            TerminateProcess(hProcess, 0);
            WaitForSingleObject(hProcess, 5000);
            CloseHandle(hProcess);
        }
    }
    g_monitoredPids.clear();
}

void SafeExitProcedure() {
    g_shutdownEvent = true;

    CloseAllPipes();
    TerminateProcessByName(VALORANT_EXE_NAME);
    TerminateProcessByName(RIOT_CLIENT_EXE_NAME);
    StopProcessMonitoring();
    KillMonitoredExecutables();

    // Tüm thread'leri durdur
    if (g_emulatorThread.joinable()) {
        g_emulatorThread.join();
    }
    if (g_monitorThread.joinable()) {
        g_monitorThread.join();
    }
}

void EmulatorThreadFunc(LogBuffer* log) {
    log->AddLog("[EMULATOR] Starting bypass procedure...\n");
    log->AddLog("[EMULATOR] Checking system status...\n");

    // 1. Admin kontrolü
    if (!IsRunningAsAdmin()) {
        log->AddLog("[ERROR] Administrator privileges required!\n");
        log->AddLog("[ERROR] Please run as administrator.\n");
        {
            std::lock_guard<std::mutex> lock(g_emulatorMutex);
            g_emulatorStatus = EMULATOR_ERROR;
        }
        g_emulatorRunning = false;
        return;
    }
    log->AddLog("[SUCCESS] Running as administrator.\n");

    // 2. Vanguard process kontrolü - VGC.exe ve vgtray.exe çalışıyor mu?
    bool vgcRunning = (FindProcessByName(VGC_EXE_NAME) != 0);
    bool vgtrayRunning = (FindProcessByName(VGTRAY_EXE_NAME) != 0);

    log->AddLog("[EMULATOR] Checking Vanguard processes...\n");
    log->AddLog("[INFO] VGC.exe status: %s\n", vgcRunning ? "RUNNING" : "NOT RUNNING");
    log->AddLog("[INFO] vgtray.exe status: %s\n", vgtrayRunning ? "RUNNING" : "NOT RUNNING");

    // 3. Eğer Vanguard processleri çalışmıyorsa ERROR ver
    if (!vgcRunning && !vgtrayRunning) {
        log->AddLog("[ERROR] Vanguard is not running!\n");
        log->AddLog("[ERROR] VGC.exe and vgtray.exe not found.\n");
        log->AddLog("[ERROR] Please start Valorant first to initialize Vanguard.\n");
        {
            std::lock_guard<std::mutex> lock(g_emulatorMutex);
            g_emulatorStatus = EMULATOR_ERROR;
        }
        g_emulatorRunning = false;
        return;
    }

    // 4. Vanguard service kontrolü
    bool vanguardServiceRunning = IsVanguardRunning();
    if (!vanguardServiceRunning) {
        log->AddLog("[ERROR] Vanguard service is not running!\n");
        log->AddLog("[ERROR] Cannot perform bypass on stopped service.\n");
        {
            std::lock_guard<std::mutex> lock(g_emulatorMutex);
            g_emulatorStatus = EMULATOR_ERROR;
        }
        g_emulatorRunning = false;
        return;
    }

    log->AddLog("[SUCCESS] Vanguard service is running. Stopping...\n");

    // 5. Vanguard'ı durdur
    if (!StopVanguardService()) {
        log->AddLog("[ERROR] Failed to stop Vanguard service!\n");
        log->AddLog("[ERROR] Please stop Vanguard manually.\n");
        {
            std::lock_guard<std::mutex> lock(g_emulatorMutex);
            g_emulatorStatus = EMULATOR_ERROR;
        }
        g_emulatorRunning = false;
        return;
    }
    log->AddLog("[SUCCESS] Vanguard service stopped.\n");

    // 6. Named pipe testi
    log->AddLog("[EMULATOR] Testing named pipe creation...\n");
    if (!TestNamedPipeCreation()) {
        log->AddLog("[ERROR] Cannot create named pipe!\n");
        log->AddLog("[ERROR] Insufficient privileges or system error.\n");
        {
            std::lock_guard<std::mutex> lock(g_emulatorMutex);
            g_emulatorStatus = EMULATOR_ERROR;
        }
        g_emulatorRunning = false;
        return;
    }
    log->AddLog("[SUCCESS] Named pipe test passed.\n");

    // 7. Process kontrolü
    log->AddLog("[EMULATOR] Checking running processes...\n");
    bool valorantRunning = (FindProcessByName(VALORANT_EXE_NAME) != 0);
    bool riotRunning = (FindProcessByName(RIOT_CLIENT_EXE_NAME) != 0);

    if (valorantRunning) {
        log->AddLog("[WARNING] Valorant is currently running!\n");
        log->AddLog("[INFO] Terminating Valorant process...\n");
        TerminateProcessByName(VALORANT_EXE_NAME);
    }

    if (riotRunning) {
        log->AddLog("[WARNING] Riot Client is currently running!\n");
        log->AddLog("[INFO] Terminating Riot Client process...\n");
        TerminateProcessByName(RIOT_CLIENT_EXE_NAME);
    }

    // 8. Servisleri başlat
    g_shutdownEvent = false;

    log->AddLog("[EMULATOR] Starting named pipe listener...\n");
    std::thread pipeThread(StartNamedPipeListener);
    pipeThread.detach();

    log->AddLog("[EMULATOR] Starting process monitoring...\n");
    StartProcessMonitoring();

    // 9. Sonuç
    log->AddLog("[SUCCESS] Bypass completed successfully!\n");
    log->AddLog("[INFO] Vanguard service: STOPPED\n");
    log->AddLog("[INFO] Named pipe listener: ACTIVE\n");
    log->AddLog("[INFO] Process monitoring: ACTIVE\n");
    log->AddLog("[INFO] You can now start Valorant safely.\n");

    {
        std::lock_guard<std::mutex> lock(g_emulatorMutex);
        g_emulatorStatus = EMULATOR_COMPLETED;
    }

    g_emulatorRunning = false;
}

void StartEmulator(LogBuffer* log) {
    if (g_emulatorRunning) {
        log->AddLog("[INFO] Emulator is already running!\n");
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_emulatorMutex);
        g_emulatorStatus = EMULATOR_STARTED;
    }

    g_emulatorRunning = true;
    log->AddLog("[EMULATOR] Initializing bypass procedure...\n");
    g_emulatorThread = std::thread(EmulatorThreadFunc, log);
    g_emulatorThread.detach();
}

void ShowModuleUpdateMessage(LogBuffer* log, const char* moduleName) {
    log->AddLog("[UPDATE] %s module is currently under development\n", moduleName);
    log->AddLog("[INFO] This feature is not available yet\n");
    log->AddLog("[INFO] Please check back in the next update\n");
    log->AddLog("[INFO] Follow our Discord for release announcements\n");
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nShowCmd) {
    // Pencere sınıfını kaydet
    WNDCLASSEX wc = {
        sizeof(WNDCLASSEX),
        CS_CLASSDC,
        WndProc,
        0L,
        0L,
        GetModuleHandle(NULL),
        NULL,
        NULL,
        NULL,
        NULL,
        "HylexWareApp",
        NULL
    };
    RegisterClassEx(&wc);

    // WS_POPUP ile borderless window - ama taşınabilir olması için
    g_hWnd = CreateWindowExA(
        WS_EX_APPWINDOW,
        "HylexWareApp",
        "HylexWare",
        WS_POPUP | WS_VISIBLE,
        100, 100, 650, 550,
        NULL, NULL, hInstance, NULL
    );

    // DirectX aygıtını oluştur
    if (!CreateDeviceD3D(g_hWnd)) {
        CleanupDeviceD3D();
        UnregisterClass(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    ShowWindow(g_hWnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hWnd);

    // ImGui başlat
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    (void)io;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.IniFilename = NULL;

    // Font
    io.Fonts->AddFontDefault();

    // Koyu tema
    ImGui::StyleColorsDark();

    // Stil ayarları
    auto& style = ImGui::GetStyle();
    style.WindowRounding = 12.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.PopupRounding = 8.0f;
    style.ScrollbarRounding = 4.0f;
    style.WindowPadding = ImVec2(0, 0);
    style.FramePadding = ImVec2(8, 6);
    style.ItemSpacing = ImVec2(6, 4);
    style.ItemInnerSpacing = ImVec2(4, 4);
    style.WindowBorderSize = 0.0f;
    style.FrameBorderSize = 0.0f;
    style.ChildBorderSize = 0.0f;
    style.PopupBorderSize = 0.0f;

    // Kırmızı renk teması
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.08f, 0.10f, 0.98f);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0.12f, 0.12f, 0.15f, 0.95f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.85f, 0.15f, 0.15f, 1.00f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.95f, 0.25f, 0.25f, 1.00f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.75f, 0.10f, 0.10f, 1.00f);
    style.Colors[ImGuiCol_Text] = ImVec4(0.98f, 0.98f, 0.98f, 1.00f);
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.50f, 0.50f, 0.50f, 1.00f);
    style.Colors[ImGuiCol_Border] = ImVec4(0.25f, 0.25f, 0.30f, 0.50f);
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0.10f, 0.10f, 0.12f, 1.00f);
    style.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.35f, 0.35f, 0.40f, 1.00f);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.45f, 0.45f, 0.50f, 1.00f);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.50f, 0.50f, 0.55f, 1.00f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.85f, 0.15f, 0.15f, 1.00f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.85f, 0.15f, 0.15f, 1.00f);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.95f, 0.25f, 0.25f, 1.00f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.20f, 0.20f, 0.25f, 1.00f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.25f, 0.25f, 0.30f, 1.00f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.30f, 0.30f, 0.35f, 1.00f);
    style.Colors[ImGuiCol_Separator] = ImVec4(0.25f, 0.25f, 0.30f, 0.50f);
    style.Colors[ImGuiCol_ResizeGrip] = ImVec4(0.35f, 0.35f, 0.40f, 0.20f);
    style.Colors[ImGuiCol_ResizeGripHovered] = ImVec4(0.45f, 0.45f, 0.50f, 0.67f);
    style.Colors[ImGuiCol_ResizeGripActive] = ImVec4(0.50f, 0.50f, 0.55f, 0.95f);
    style.Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.85f, 0.15f, 0.15f, 0.35f);

    // ImGui platform/renderer setup
    ImGui_ImplWin32_Init(g_hWnd);
    ImGui_ImplDX9_Init(g_pd3dDevice);

    // Log buffer oluştur
    LogBuffer log;

    const ImVec2 windowSize(650.0f, 550.0f);
    bool show_app = true;

    // Pencereyi sürüklemek için
    bool is_dragging = false;
    ImVec2 drag_offset = ImVec2(0, 0);

    MSG msg;
    ZeroMemory(&msg, sizeof(msg));

    // Ana döngü
    while (msg.message != WM_QUIT && show_app) {
        if (PeekMessage(&msg, NULL, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            continue;
        }

        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // Pencere pozisyonunu güncelle
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(windowSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

        if (ImGui::Begin("HylexWare", &show_app,
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoBringToFrontOnFocus |
            ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse)) {

            ImVec2 window_size = ImGui::GetWindowSize();

            // Arkaplan
            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            ImVec2 window_pos = ImGui::GetWindowPos();
            draw_list->AddRectFilledMultiColor(
                window_pos,
                ImVec2(window_pos.x + window_size.x, window_pos.y + window_size.y),
                IM_COL32(15, 15, 25, 255),
                IM_COL32(20, 20, 35, 255),
                IM_COL32(25, 25, 40, 255),
                IM_COL32(20, 20, 35, 255)
            );

            // Title bar - sürükleme alanı
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.10f, 0.12f, 0.95f));
            ImGui::BeginChild("TitleBar", ImVec2(window_size.x, 35), true);

            // Title bar'ı sürüklemek için
            if (ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered()) {
                is_dragging = true;
                POINT cursor_pos;
                GetCursorPos(&cursor_pos);
                RECT window_rect;
                GetWindowRect(g_hWnd, &window_rect);
                drag_offset.x = cursor_pos.x - window_rect.left;
                drag_offset.y = cursor_pos.y - window_rect.top;
            }
            if (ImGui::IsMouseReleased(0)) {
                is_dragging = false;
            }
            if (is_dragging && ImGui::IsMouseDragging(0)) {
                POINT cursor_pos;
                GetCursorPos(&cursor_pos);
                SetWindowPos(g_hWnd, NULL,
                    cursor_pos.x - (int)drag_offset.x,
                    cursor_pos.y - (int)drag_offset.y,
                    0, 0, SWP_NOZORDER | SWP_NOSIZE);
            }

            ImDrawList* title_draw_list = ImGui::GetWindowDrawList();
            ImVec2 title_pos = ImGui::GetWindowPos();
            title_draw_list->AddRectFilledMultiColor(
                title_pos,
                ImVec2(title_pos.x + window_size.x, title_pos.y + 35),
                IM_COL32(25, 25, 35, 255),
                IM_COL32(30, 30, 45, 255),
                IM_COL32(25, 25, 35, 255),
                IM_COL32(20, 20, 30, 255)
            );

            ImGui::SetCursorPos(ImVec2(15, 8));
            ImGui::TextColored(ImVec4(0.85f, 0.15f, 0.15f, 1.0f), "HylexWare");

            // Pencere kontrolleri
            ImGui::SetCursorPos(ImVec2(window_size.x - 80, 5));

            // Minimize butonu
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.3f, 0.3f, 0.4f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.4f, 0.4f, 0.5f, 0.9f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.5f, 0.5f, 0.6f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            if (ImGui::Button("_", ImVec2(25, 25))) {
                ShowWindow(g_hWnd, SW_MINIMIZE);
            }

            ImGui::SameLine();

            // Kapatma butonu
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.2f, 0.2f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.9f, 0.3f, 0.3f, 0.9f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));

            if (ImGui::Button("X", ImVec2(25, 25))) {
                show_app = false;
            }

            ImGui::PopStyleColor(7);
            ImGui::PopStyleVar();

            ImGui::EndChild();
            ImGui::PopStyleColor();

            // Ana içerik
            ImGui::SetCursorPos(ImVec2(0, 35));
            ImGui::BeginChild("MainContent", ImVec2(window_size.x, window_size.y - 35), false);

            ImGui::SetCursorPos(ImVec2(15, 15));

            // Navigasyon butonu
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.15f, 0.15f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.25f, 0.25f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.10f, 0.10f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12, 6));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            ImGui::Button("Home", ImVec2(70, 28));

            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(4);

            // Status satırları
            ImGui::SetCursorPos(ImVec2(15, 55));
            ImGui::Text("DELAY BLOCKER:");
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "STOPPED");

            ImGui::SameLine(180);
            ImGui::Text("EMULATOR:");
            ImGui::SameLine();
            {
                std::lock_guard<std::mutex> lock(g_emulatorMutex);
                if (g_emulatorStatus == EMULATOR_STARTED) {
                    ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), "STARTED");
                }
                else if (g_emulatorStatus == EMULATOR_COMPLETED) {
                    ImGui::TextColored(ImVec4(0.25f, 1.0f, 0.25f, 1.0f), "COMPLETED");
                }
                else if (g_emulatorStatus == EMULATOR_ERROR) {
                    ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "ERROR");
                }
                else {
                    ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "STOPPED");
                }
            }

            ImGui::SameLine(320);
            ImGui::Text("VGC BYPASS:");
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "STOPPED");

            // Ana butonlar
            float buttonHeight = 50.0f;
            float buttonSpacing = 10.0f;
            float sidePadding = 30.0f;
            float availableWidth = window_size.x - (sidePadding * 2.0f);
            float buttonWidth = (availableWidth - buttonSpacing) / 2.0f;
            float startX = sidePadding;

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.15f, 0.15f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.25f, 0.25f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.10f, 0.10f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(buttonSpacing, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);

            ImGui::SetCursorPos(ImVec2(startX, 90));
            if (ImGui::Button("Emulator", ImVec2(buttonWidth, buttonHeight))) {
                if (!g_emulatorRunning) {
                    StartEmulator(&log);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Delay Blocker", ImVec2(buttonWidth, buttonHeight))) {
                ShowModuleUpdateMessage(&log, "Delay Blocker");
            }

            ImGui::SetCursorPos(ImVec2(startX, 90 + buttonHeight + 5));
            if (ImGui::Button("Valorant Cheat", ImVec2(buttonWidth, buttonHeight))) {
                ShowModuleUpdateMessage(&log, "Valorant Cheat");
            }
            ImGui::SameLine();
            if (ImGui::Button("VGC Bypass", ImVec2(buttonWidth, buttonHeight))) {
                ShowModuleUpdateMessage(&log, "VGC Bypass");
            }

            float safeExitWidth = availableWidth;
            float safeExitX = sidePadding;
            ImGui::SetCursorPos(ImVec2(safeExitX, 90 + (buttonHeight + 5) * 2));
            if (ImGui::Button("SAFE EXIT", ImVec2(safeExitWidth, 38))) {
                SafeExitProcedure();
                {
                    std::lock_guard<std::mutex> lock(g_emulatorMutex);
                    g_emulatorStatus = EMULATOR_STOPPED;
                }
                log.AddLog("[SAFE EXIT] All processes stopped successfully!\n");
                log.AddLog("[INFO] You can now safely close the application.\n");
            }

            ImGui::PopStyleVar(3);
            ImGui::PopStyleColor(4);

            // Log alanı
            ImGui::SetCursorPos(ImVec2(15, 250));
            ImGui::Text("Status:");
            ImGui::SetCursorPos(ImVec2(15, 265));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.10f, 0.12f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.25f, 0.25f, 0.30f, 0.50f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));

            ImGui::BeginChild("LogArea", ImVec2(window_size.x - 30, 95), true);

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 3));
            {
                std::lock_guard<std::mutex> lock(log.LogMutex);
                const char* buf = log.Buf.Data;
                const char* buf_end = log.Buf.Data + log.Buf.Size;
                for (int line_no = 0; line_no < log.LineOffsets.Size; line_no++) {
                    const char* line_start = buf + log.LineOffsets[line_no];
                    const char* line_end = (line_no + 1 < log.LineOffsets.Size) ? (buf + log.LineOffsets[line_no + 1] - 1) : buf_end;
                    int line_len = (int)(line_end - line_start);
                    if (line_len > 0) {
                        char line_buf[256];
                        int copy_len = (line_len < 255) ? line_len : 255;
                        strncpy_s(line_buf, sizeof(line_buf), line_start, copy_len);
                        line_buf[copy_len] = 0;

                        // Renkli log mesajları
                        if (strstr(line_buf, "[ERROR]")) {
                            ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "%s", line_buf);
                        }
                        else if (strstr(line_buf, "[SUCCESS]")) {
                            ImGui::TextColored(ImVec4(0.25f, 1.0f, 0.25f, 1.0f), "%s", line_buf);
                        }
                        else if (strstr(line_buf, "[UPDATE]")) {
                            ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.25f, 1.0f), "%s", line_buf);
                        }
                        else if (strstr(line_buf, "[INFO]")) {
                            ImGui::TextColored(ImVec4(0.25f, 0.5f, 1.0f, 1.0f), "%s", line_buf);
                        }
                        else if (strstr(line_buf, "[EMULATOR]")) {
                            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.25f, 1.0f), "%s", line_buf);
                        }
                        else if (strstr(line_buf, "[WARNING]")) {
                            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "%s", line_buf);
                        }
                        else if (strstr(line_buf, "[SAFE EXIT]")) {
                            ImGui::TextColored(ImVec4(0.75f, 0.25f, 1.0f, 1.0f), "%s", line_buf);
                        }
                        else {
                            ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%.*s", line_len, line_start);
                        }
                    }
                }
                if (log.ScrollToBottom)
                    ImGui::SetScrollHereY(1.0f);
                log.ScrollToBottom = false;
            }
            ImGui::PopStyleVar();
            ImGui::EndChild();

            ImGui::PopStyleVar(3);
            ImGui::PopStyleColor(2);

            // Footer
            ImGui::SetCursorPos(ImVec2(0, window_size.y - 35));
            ImGui::Separator();
            ImGui::SetCursorPos(ImVec2(15, window_size.y - 30));
            ImGui::TextColored(ImVec4(0.75f, 0.75f, 0.75f, 1.0f), "VALORANT EMULATOR     10.11.2025");

            ImGui::EndChild();
            ImGui::End();
        }
        ImGui::PopStyleVar(2);

        // Render
        ImGui::EndFrame();
        g_pd3dDevice->SetRenderState(D3DRS_ZENABLE, FALSE);
        g_pd3dDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        g_pd3dDevice->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        D3DCOLOR clear_col_dx = D3DCOLOR_RGBA(30, 30, 40, 255);
        g_pd3dDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, clear_col_dx, 1.0f, 0);
        if (g_pd3dDevice->BeginScene() >= 0) {
            ImGui::Render();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            g_pd3dDevice->EndScene();
        }
        HRESULT result = g_pd3dDevice->Present(NULL, NULL, NULL, NULL);
        if (result == D3DERR_DEVICELOST && g_pd3dDevice->TestCooperativeLevel() == D3DERR_DEVICENOTRESET)
            ResetDevice();
    }

    // Temizlik
    SafeExitProcedure();

    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(g_hWnd);
    UnregisterClass(wc.lpszClassName, wc.hInstance);
    return 0;
}