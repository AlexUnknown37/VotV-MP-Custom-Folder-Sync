#include "addon.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <mutex>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
namespace folder_sync::addon {
// ---- the mod's two keys. A player picks others in the menu; they are kept in keys.json beside settings.json,
// apart from the sync settings: saving those waits for transfers and scans the folders again.
// A key is one number: the Windows key code, with Shift, Ctrl and Alt above it (a keys.json of a build without
// them still reads the same).
namespace keys {
std::atomic<int> menu{VK_F8}, seat{VK_F9}, pad{0};
namespace {
int waiting = 0;     // UI lock: 1 (menu) or 2 (seat) while a Change button waits for the next key
int ignoreUp = 0;    // UI lock: the key just pressed for Change is still down; letting go of it is not a press
bool menuDown = false; // UI lock: the menu key went down with its Shift, Ctrl or Alt: letting go opens or closes the menu
std::string refused; // UI lock: why the last key was not taken
bool Modifier(int key) { return (key >= VK_SHIFT && key <= VK_MENU) || (key >= VK_LSHIFT && key <= VK_RMENU); }
std::string Save() { // why keys.json could not be written, or empty
    try {
        std::ofstream output(StateDirectory() / "keys.json");
        output << nlohmann::json{{"menu", menu.load()}, {"seat", seat.load()}, {"pad", pad.load()}, {"names", Name(menu.load()) + ", " + Name(seat.load())}}.dump();
        if (!output.flush()) throw std::runtime_error("the file cannot be written");
        return {};
    } catch (const std::exception& ex) { return ex.what(); }
}
// One keyboard key with any of Shift, Ctrl and Alt: no mouse button, no Esc (it cancels), no Windows key, no
// modifier on its own, and none of the keys that play a console game.
bool Usable(int combo) {
    const int key = Key(combo);
    return (combo & ~(0xFF | Shift | Ctrl | Alt)) == 0 && key >= 0x08 && key != VK_ESCAPE && key != VK_LWIN && key != VK_RWIN
        && !Modifier(key) && !emu::PadKey(key);
}
// UI lock, from the window procedure: a key went down. True: a Change button was waiting and took it (a Shift, Ctrl
// or Alt on its own is taken too, and the button waits on for the key held with it).
bool Pick(int key) {
    if (!waiting) return false;
    if (Modifier(key)) return true;
    const int which = waiting;
    waiting = 0; ignoreUp = key; refused.clear();
    if (key == VK_ESCAPE) return true; // the old key stays
    const auto held = [](int vk) { return (GetKeyState(vk) & 0x8000) != 0; };
    const int combo = key | (held(VK_SHIFT) ? Shift : 0) | (held(VK_CONTROL) ? Ctrl : 0) | (held(VK_MENU) ? Alt : 0);
    if (!Usable(combo)) refused = "That key cannot be used here: pick a key that does not play the console game (Shift, Ctrl and Alt only held with it).";
    else if (key == Key((which == 1 ? seat : menu).load())) refused = "That key is already used for the other one.";
    else {
        (which == 1 ? menu : seat).store(combo);
        if (const auto error = Save(); !error.empty()) refused = "The key works now but could not be saved: " + error;
    }
    return true;
}
}
bool Held(int combo, bool now) {
    const auto down = [now](int vk) { return ((now ? GetAsyncKeyState(vk) : GetKeyState(vk)) & 0x8000) != 0; };
    return (!(combo & Shift) || down(VK_SHIFT)) && (!(combo & Ctrl) || down(VK_CONTROL)) && (!(combo & Alt) || down(VK_MENU));
}
std::string Name(int combo) {
    const int key = Key(combo);
    UINT scan = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC);
    switch (key) { // without this mark Windows names the number pad's key
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK: scan |= 0x100;
    }
    std::string name = std::string(combo & Ctrl ? "Ctrl+" : "") + (combo & Shift ? "Shift+" : "") + (combo & Alt ? "Alt+" : "");
    wchar_t text[64]{};
    if (scan && GetKeyNameTextW(static_cast<LONG>(scan << 16), text, 64) > 0) return name + Utf8(fs::path(text));
    char number[16]; snprintf(number, sizeof number, "key 0x%02X", key);
    return name + number;
}
void Load() {
    try {
        std::ifstream input(StateDirectory() / "keys.json");
        if (!input) return; // never changed: F8 and F9
        const auto saved = nlohmann::json::parse(input);
        const int first = saved.value("menu", int(VK_F8)), second = saved.value("seat", int(VK_F9));
        if (Usable(first) && Usable(second) && Key(first) != Key(second)) { menu.store(first); seat.store(second); }
        else Log("keys.json names keys that cannot be used; F8 and F9 are used");
        pad.store(std::clamp(saved.value("pad", 0), -1, 4));
    } catch (const std::exception& ex) { Log(std::string("Cannot read keys.json, F8 and F9 are used: ") + ex.what()); }
}
void Draw() {
    ImGui::SeparatorText("Keys");
    const bool pairedNetplay = emu::Connected();
    const struct { int which; const std::atomic<int>* key; const char* what; } rows[] = {
        {1, &menu, "Open or close this menu"}, {2, &seat, "Join or leave a console game at its TV"}};
    for (int idx = 0; idx < (pairedNetplay ? 2 : 1); ++idx) {
        const auto& row = rows[idx];
        ImGui::PushID(row.which);
        if (waiting == row.which) ImGui::TextUnformatted("Press the new key, with Shift, Ctrl or Alt held if you like (Esc keeps the old one)...");
        else if (ImGui::Button("Change")) { waiting = row.which; refused.clear(); }
        ImGui::SameLine();
        ImGui::Text("%s: %s", row.what, Name(row.key->load()).c_str());
        ImGui::PopID();
    }
    if (!refused.empty()) ImGui::TextWrapped("%s", refused.c_str());
    ImGui::TextWrapped("The menu key never reaches the game, so pick one the game does not use (it saves with F5 and F6).");
    if (pairedNetplay) {
        static const char* pads[] = {"Any gamepad", "Gamepad 1", "Gamepad 2", "Gamepad 3", "Gamepad 4", "Keyboard only"};
        int chosen = pad.load() < 0 ? 5 : pad.load();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        if (ImGui::Combo("Controller when you play along at a console", &chosen, pads, 6)) {
            pad.store(chosen == 5 ? -1 : chosen);
            if (const auto error = Save(); !error.empty()) refused = "The controller works now but could not be saved: " + error;
        }
        ImGui::TextWrapped("The buttons are those you set in VEmu for that kind of console (VEmu's F9 menu > Controls at your own console, "
            "or its keymaps folder); without them, the usual keys. Xbox-style gamepads, and any gamepad through Steam Input.");
    }
}
}
namespace {
using PresentFn = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
PresentFn present = nullptr;
ResizeFn resize = nullptr;
using CursorFn = BOOL(WINAPI*)(int, int);
using ClipFn = BOOL(WINAPI*)(const RECT*);
CursorFn moveCursor = nullptr;
ClipFn clipCursor = nullptr;
std::recursive_mutex uiMutex;
ID3D11Device* device = nullptr;
ID3D11DeviceContext* context = nullptr;
ID3D11RenderTargetView* target = nullptr;
IDXGISwapChain* gameSwap = nullptr;
ImGuiContext* imgui = nullptr;
HWND gameWindow = nullptr;
WNDPROC previousProc = nullptr;
bool open = false;
std::atomic<bool> captureCursor{false};
int cursorIncrements = 0;
void Visibility(bool value) {
    if (open == value) return;
    open = value;
    keys::waiting = 0; // a Change button does not wait on in a closed menu
    captureCursor.store(value);
    if (open) ClipCursor(nullptr);
    if (imgui) { ImGui::GetIO().MouseDrawCursor = open; ImGui::GetIO().ClearInputKeys(); }
    if (gameWindow) PostMessageW(gameWindow, WM_NULL, 0, 0); // so WindowProc runs SyncCursor soon, also when Present closed the menu
}
// ShowCursor counts per thread: only the window's own thread (WindowProc) may change it, never the render thread.
void SyncCursor() {
    if (open && !cursorIncrements) do { ++cursorIncrements; } while (ShowCursor(TRUE) < 0 && cursorIncrements < 32);
    if (!open) while (cursorIncrements > 0) { ShowCursor(FALSE); --cursorIncrements; }
}
BOOL WINAPI MoveCursor(int x, int y) {
    if (enabled.load() && captureCursor.load() && GetForegroundWindow() == gameWindow) return TRUE;
    return moveCursor(x, y);
}
BOOL WINAPI Clip(const RECT* rect) {
    if (rect && enabled.load() && captureCursor.load() && GetForegroundWindow() == gameWindow) return TRUE;
    return clipCursor(rect);
}
LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    std::unique_lock lock(uiMutex);
    if (imgui) {
        ImGui::SetCurrentContext(imgui);
        if (!enabled.load()) Visibility(false);
        SyncCursor();
        // SYS: with Alt held, and F10 always comes as a system key
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN, up = message == WM_KEYUP || message == WM_SYSKEYUP;
        const int key = down || up ? static_cast<int>(wparam) : 0;
        if (enabled.load() && down && keys::Pick(key)) return 0; // a Change button of the menu takes this key
        if (up && key == keys::ignoreUp) { keys::ignoreUp = 0; return 0; }
        // The menu key (F8 unless changed) never reaches the game: VEmu resets the running console game on F8 while
        // its controller is active. With Shift, Ctrl or Alt chosen, the key without them goes to the game as usual.
        if (const int menu = keys::menu.load(); enabled.load() && key && key == keys::Key(menu)) {
            if (down && !(lparam & (1 << 30))) keys::menuDown = keys::Held(menu, false); // a fresh press, not the key repeating
            if (keys::menuDown) {
                if (up) { keys::menuDown = false; Visibility(!open); }
                return 0;
            }
        }
        // ... nor the seat key (F9) while it takes or leaves a seat at a watched game: VEmu 1.x opens its own menu on F9
        if (const int seat = keys::seat.load(); enabled.load() && key && key == keys::Key(seat) && (up || keys::Held(seat, false)) && emu::SeatKey()) return 0;
        if (enabled.load() && open) {
            ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam);
            if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT) { SetCursor(nullptr); return TRUE; }
            if ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)
                || (message >= WM_KEYFIRST && message <= WM_KEYLAST) || message == WM_CHAR) return 0;
            if (message == WM_INPUT) return DefWindowProcW(window, message, wparam, lparam);
        }
    }
    auto forward = previousProc;
    lock.unlock();
    return forward ? CallWindowProcW(forward, window, message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}
void ReleaseTarget() { if (target) { target->Release(); target = nullptr; } }
bool Initialize(IDXGISwapChain* swap) {
    DXGI_SWAP_CHAIN_DESC description{};
    if (FAILED(swap->GetDesc(&description)) || !description.OutputWindow) return false;
    DWORD pid{}; GetWindowThreadProcessId(description.OutputWindow, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(description.OutputWindow)) return false;
    if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device)))) return false;
    device->GetImmediateContext(&context);
    gameSwap = swap; gameWindow = description.OutputWindow;
    imgui = ImGui::CreateContext(); ImGui::SetCurrentContext(imgui);
    auto& io = ImGui::GetIO(); io.IniFilename = nullptr; io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    const bool win32Ready = ImGui_ImplWin32_Init(gameWindow);
    const bool dx11Ready = win32Ready && ImGui_ImplDX11_Init(device, context);
    if (dx11Ready)
        previousProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(gameWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WindowProc)));
    if (!previousProc) {
        Log(dx11Ready ? "Cannot attach overlay window input" : "Folder Sync overlay backend initialization failed");
        if (dx11Ready) ImGui_ImplDX11_Shutdown();
        if (win32Ready) ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(imgui); imgui = nullptr;
        context->Release(); context = nullptr; device->Release(); device = nullptr;
        gameSwap = nullptr; gameWindow = nullptr;
        return false;
    }
    wchar_t show[8]{};
    if (GetEnvironmentVariableW(L"VOTV_FOLDER_SYNC_MENU_OPEN", show, 8) && show[0] == L'1') Visibility(true);
    Log("Folder Sync standalone DX11 overlay initialized; press " + keys::Name(keys::menu.load()));
    return true;
}
HRESULT __stdcall Present(IDXGISwapChain* swap, UINT interval, UINT flags) {
    {
        std::lock_guard lock(uiMutex);
        if (enabled.load() && !imgui) Initialize(swap);
        if (imgui && swap == gameSwap) {
            ImGui::SetCurrentContext(imgui);
            if (!enabled.load()) Visibility(false);
            emu::Present(context);
            const std::string notice = open ? std::string() : Notice();
            if (open || !notice.empty()) {
                if (!target) {
                    ID3D11Texture2D* buffer = nullptr;
                    if (SUCCEEDED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer)))) {
                        device->CreateRenderTargetView(buffer, nullptr, &target); buffer->Release();
                    }
                }
                if (target) {
                    ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
                    ImGui::SetNextWindowSize(ImVec2(920, 620), ImGuiCond_FirstUseEver);
                    ImGui::SetNextWindowPos(ImVec2(30, 30), ImGuiCond_FirstUseEver);
                    if (open) {
                        bool stillOpen = true;
                        // "###": the window keeps its place and size when the key in its title changes
                        if (ImGui::Begin(("VotV Folder Sync | " + keys::Name(keys::menu.load()) + "###menu").c_str(), &stillOpen)) {
                            try { Menu(); } catch (const std::exception& ex) { ImGui::TextWrapped("%s", ex.what()); }
                        }
                        ImGui::End(); if (!stillOpen) Visibility(false);
                    } else { // a prompt waits: one line at the top, no input taken from the game
                        ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, 12), ImGuiCond_Always, ImVec2(0.5f, 0));
                        ImGui::SetNextWindowBgAlpha(0.75f);
                        if (ImGui::Begin("##folder-sync-notice", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
                            | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings))
                            ImGui::TextUnformatted(notice.c_str());
                        ImGui::End();
                    }
                    ImGui::Render();
                    ID3D11RenderTargetView* originalTarget = nullptr; ID3D11DepthStencilView* originalDepth = nullptr;
                    context->OMGetRenderTargets(1, &originalTarget, &originalDepth);
                    context->OMSetRenderTargets(1, &target, nullptr);
                    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                    context->OMSetRenderTargets(1, &originalTarget, originalDepth);
                    if (originalTarget) originalTarget->Release(); if (originalDepth) originalDepth->Release();
                }
            }
        }
    }
    return present(swap, interval, flags);
}
HRESULT __stdcall Resize(IDXGISwapChain* swap, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) {
    // Not under uiMutex: DXGI may send the window messages from here, and WindowProc waits for that lock.
    { std::lock_guard lock(uiMutex); if (swap == gameSwap) ReleaseTarget(); }
    return resize(swap, count, width, height, format, flags);
}
}
bool InstallOverlay() {
    if (present) return true;
    // Obtain the DXGI public method targets using our own invisible probe window/device.
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = instance; wc.lpszClassName = L"VotVFolderSyncDxProbe";
    RegisterClassW(&wc);
    HWND window = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 32, 32, nullptr, nullptr, instance, nullptr);
    if (!window) return false;
    DXGI_SWAP_CHAIN_DESC desc{}; desc.BufferCount = 1; desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.OutputWindow = window; desc.SampleDesc.Count = 1; desc.Windowed = TRUE;
    IDXGISwapChain* swap = nullptr; ID3D11Device* probeDevice = nullptr; ID3D11DeviceContext* probeContext = nullptr;
    HRESULT result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &desc, &swap, &probeDevice, nullptr, &probeContext);
    bool ready = false;
    if (SUCCEEDED(result)) {
        auto** table = *reinterpret_cast<void***>(swap);
        void* presentTarget = table[8]; void* resizeTarget = table[13];
        if (MH_CreateHook(presentTarget, reinterpret_cast<void*>(&Present), reinterpret_cast<void**>(&present)) == MH_OK) {
            if (MH_CreateHook(resizeTarget, reinterpret_cast<void*>(&Resize), reinterpret_cast<void**>(&resize)) == MH_OK) {
                ready = MH_QueueEnableHook(presentTarget) == MH_OK && MH_QueueEnableHook(resizeTarget) == MH_OK
                    && MH_ApplyQueued() == MH_OK;
                if (!ready) { MH_DisableHook(presentTarget); MH_DisableHook(resizeTarget); MH_RemoveHook(resizeTarget); }
            }
            if (!ready) { MH_RemoveHook(presentTarget); present = nullptr; resize = nullptr; }
        }
    }
    if (probeContext) probeContext->Release(); if (probeDevice) probeDevice->Release(); if (swap) swap->Release();
    DestroyWindow(window); UnregisterClassW(wc.lpszClassName, instance);
    if (ready) {
        auto user = GetModuleHandleW(L"user32.dll");
        auto move = reinterpret_cast<void*>(GetProcAddress(user, "SetCursorPos"));
        auto clip = reinterpret_cast<void*>(GetProcAddress(user, "ClipCursor"));
        if (move && MH_CreateHook(move, reinterpret_cast<void*>(&MoveCursor), reinterpret_cast<void**>(&moveCursor)) == MH_OK)
            MH_EnableHook(move);
        if (clip && MH_CreateHook(clip, reinterpret_cast<void*>(&Clip), reinterpret_cast<void**>(&clipCursor)) == MH_OK)
            MH_EnableHook(clip);
        Log("Folder Sync DXGI hooks installed independently of Multivoid menu");
    }
    return ready;
}
}
