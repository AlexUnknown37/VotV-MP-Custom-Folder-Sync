#include "addon.h"
#include <windows.h>
#include "MinHook.h"
#include <fstream>
#include <thread>
#include <mutex>
#include <array>

namespace folder_sync::addon {
std::atomic<bool> enabled{false};
namespace {
std::mutex logMutex, statusMutex;
std::string adapterStatus = "Waiting for stock Multivoid";
}
fs::path StateDirectory() {
    wchar_t overridePath[32768]{};
    auto count = GetEnvironmentVariableW(L"VOTV_FOLDER_SYNC_DATA", overridePath, 32768);
    if (count > 0 && count < 32768) return fs::path(overridePath);
    return Path(Defaults().custom).parent_path() / "FolderSync";
}
void Log(const std::string& message) {
    std::lock_guard lock(logMutex);
    try {
        auto path = StateDirectory(); NoLinks(path); fs::create_directories(path);
        std::ofstream output(path / "addon.log", std::ios::app);
        SYSTEMTIME now{}; GetLocalTime(&now);
        output << now.wHour << ':' << now.wMinute << ':' << now.wSecond << ' ' << message << '\n';
    } catch (...) { OutputDebugStringA(message.c_str()); }
}
void SetAdapterStatus(const std::string& message) {
    { std::lock_guard lock(statusMutex); if (adapterStatus == message) return; adapterStatus = message; }
    Log(message);
}
std::string AdapterStatus() { std::lock_guard lock(statusMutex); return adapterStatus; }
Runtime& Service() {
    static auto* runtime = new Runtime(StateDirectory(), [](const std::string& text) {
        Log(text);
        if (text == "Custom files changed") build::ToLua(R"({"t":"assets"})");
        if (text.rfind("Synced Roms/", 0) == 0) build::ToLua(R"({"t":"emuRescan"})"); // VEmu rereads its ROM folder
        if (text == "Netplay sync ready") emu::net::Retry();
    });
    return *runtime;
}
void Bootstrap() {
    try {
        keys::Load();
        Log("Folder Sync 0.5.0-test.4 standalone addon starting; " + keys::Name(keys::menu.load()) + " opens settings");
        (void)Service();
        emu::net::Init();
        build::Start();
        const auto result = MH_Initialize();
        if (result != MH_OK && result != MH_ERROR_ALREADY_INITIALIZED) throw std::runtime_error("Cannot initialize hooks");
        bool network = false, overlay = false;
        int vemuTries = 60; // two minutes without VEmu: every mod is loaded long before that, so it is not installed
        auto nextProbe = std::chrono::steady_clock::now();
        for (;;) {
            if (enabled.load()) {
                auto now = std::chrono::steady_clock::now();
                if (now >= nextProbe) {
                    if (vemuTries > 0 && !GuardVEmu()) --vemuTries; // first: it must not depend on the sync starting
                    if (!network) network = InstallNetworkAdapter();
                    if (!overlay) overlay = InstallOverlay();
                    nextProbe = now + std::chrono::seconds(2);
                }
            } else if (!network) {
                Service().UpdateLink({});
            }
            bool active = false;
            try { active = network && NetworkTick(); } // one bad pass must not end sync for the rest of the session
            catch (const std::exception& ex) {
                static auto nextLog = std::chrono::steady_clock::now();
                if (auto now = std::chrono::steady_clock::now(); now >= nextLog) {
                    nextLog = now + std::chrono::seconds(10);
                    Log(std::string("Folder Sync network pass failed: ") + ex.what());
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(active ? 4 : 20)); // live pictures, buttons and active transfers must not wait
        }
    } catch (const std::exception& ex) { SetAdapterStatus(std::string("Folder Sync initialization failed: ") + ex.what()); }
}
}

extern "C" void folder_sync_noop();
extern "C" __declspec(dllexport) void* start_mod() {
    using namespace folder_sync::addon;
    // UE4SS/shimloader's cppmod callback object; callback slots are void in supported loader builds.
    // Process pinning keeps callbacks and hook trampolines valid until game exit.
    static std::array<void*, 256> vtable = [] { std::array<void*, 256> table{}; table.fill(reinterpret_cast<void*>(&folder_sync_noop)); return table; }();
    static void* object = vtable.data();
    static std::once_flag once;
    enabled.store(true);
    std::call_once(once, [] {
        HMODULE own{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&start_mod), &own);
        std::thread(Bootstrap).detach();
    });
    return &object;
}
extern "C" __declspec(dllexport) void uninstall_mod(void*) {
    folder_sync::addon::enabled.store(false);
    // Hooks remain resident and forward ordinary traffic. Restart the game to unload the addon.
}
