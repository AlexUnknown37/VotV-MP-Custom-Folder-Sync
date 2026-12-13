// Host side of the plain-C ABI (emu_host_api.h) between VotV Folder Sync and VotV True Netplay.
// When VotV True Netplay is also installed, it locates `folder_sync_host_connect` in-process and plugs into
// Folder Sync's single Multivoid GNS hook, single DX11/ImGui F8 menu, and exact-file sync prompts.
// When VotV True Netplay is NOT installed, every emu::* function here is a cheap no-op.
#include "addon.h"
#include "folder_sync/emu_host_api.h"
#include "folder_sync/emu_ui.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace folder_sync::addon::emu {
namespace {
std::mutex connectMutex;
std::atomic<bool> connected{false};
emu_host_api::Plugin pluginTable{};

size_t CopyWide(wchar_t* out, size_t count, const std::wstring& text) {
    if (!out || !count || text.size() >= count) return 0;
    wmemcpy(out, text.c_str(), text.size() + 1);
    return text.size();
}
size_t CopyUtf8(char* out, size_t count, const std::string& text) {
    if (!out || !count) return 0;
    const size_t n = std::min(text.size(), count - 1);
    std::memcpy(out, text.data(), n);
    out[n] = 0;
    return n;
}

const emu_host_api::Host hostTable{
    [](const char* text) { try { Log(text ? text : ""); } catch (...) {} },
    [](wchar_t* out, size_t count) -> size_t {
        try { return CopyWide(out, count, StateDirectory().wstring()); } catch (...) { return 0; }
    },
    [](wchar_t* out, size_t count) -> size_t {
        try { return CopyWide(out, count, Path(Service().Snapshot().settings.emulation).wstring()); } catch (...) { return 0; }
    },
    [](const wchar_t* file, char* out65) {
        try {
            if (!file || !out65) return false;
            const std::string h = Hash(fs::path(file));
            if (h.size() != 64) return false;
            std::memcpy(out65, h.c_str(), 65);
            return true;
        } catch (...) { return false; }
    },
    [](int slot, bool live, const uint8_t* data, size_t size, bool reliable) {
        try { return EmuSend(slot, live, {data, size}, reliable); } catch (...) { return false; }
    },
    [](int slot) { try { return EmuPending(slot); } catch (...) { return 0; } },
    [](char* out, size_t count) -> size_t {
        try { return CopyUtf8(out, count, LinkStatus()); } catch (...) { return 0; }
    },
    [] { return keys::menu.load(); },
    [] { return keys::seat.load(); },
    [] { return keys::pad.load(); },
    [](int combo, char* out, size_t count) -> size_t {
        try { return CopyUtf8(out, count, keys::Name(combo)); } catch (...) { return 0; }
    },
    [](int combo, bool now) { try { return keys::Held(combo, now); } catch (...) { return false; } },
    [](const char* absPath) { try { Service().PlayingRom(absPath ? absPath : ""); } catch (...) {} },
    [](const char* hash, bool download) { try { if (hash) Service().AnswerRom(hash, download); } catch (...) {} },
    [](int owner, const char* kind, const char* pathHint, const char* hash, uint64_t size) {
        try { Service().RequestNetplaySync(owner, kind ? kind : "", pathHint ? pathHint : "", hash ? hash : "", size); } catch (...) {}
    },
    [] { try { Service().ClearNetplayNeeds(); } catch (...) {} },
};
}

bool Connected() { return connected.load(std::memory_order_acquire); }

bool FromLua(const std::string& line) {
    if (Connected() && pluginTable.fromLua) return pluginTable.fromLua(line.c_str());
    // Never forward stray emu* lines as building messages if True Netplay is absent.
    const auto msg = nlohmann::json::parse(line, nullptr, false);
    return msg.is_object() && msg["t"].is_string() && msg["t"].get_ref<const std::string&>().rfind("emu", 0) == 0;
}

void Receive(int slot, bool live, std::span<const uint8_t> body) {
    if (Connected() && pluginTable.receive) pluginTable.receive(slot, live, body.data(), body.size());
}

void Tick(bool host, const std::vector<int>& peers) {
    if (Connected() && pluginTable.tick) pluginTable.tick(host, peers.data(), static_cast<int>(peers.size()));
}

void Present(::ID3D11DeviceContext* context) {
    if (Connected() && pluginTable.present) pluginTable.present(context);
}

void Menu() {
    if (!Connected() || !pluginTable.uiState || !pluginTable.uiAction) return;
    emu_host_api::UiState state{};
    pluginTable.uiState(&state);
    emu_host_api::DrawConsolesUi(state, keys::Name(keys::seat.load()), keys::pad.load(), true,
        [](emu_host_api::UiAction action, int arg) {
            if (pluginTable.uiAction) pluginTable.uiAction(static_cast<int>(action), arg);
        });
}

std::string Notice() {
    if (!Connected() || !pluginTable.notice) return {};
    char buf[256]{};
    return std::string(buf, pluginTable.notice(buf, sizeof(buf)));
}

bool SeatKey() { return Connected() && pluginTable.seatKey && pluginTable.seatKey(); }
bool PadKey(int key) { return Connected() && pluginTable.padKey && pluginTable.padKey(key); }
bool Busy() { return Connected() && pluginTable.busy && pluginTable.busy(); }
bool HasPendingVideo(int slot) { return Connected() && pluginTable.hasPendingVideo && pluginTable.hasPendingVideo(slot); }
void RescanRoms() { if (Connected() && pluginTable.rescanRoms) pluginTable.rescanRoms(); }
void RetryNetplay() { if (Connected() && pluginTable.retryNetplay) pluginTable.retryNetplay(); }

int Connect(int version, const emu_host_api::Plugin* plugin, emu_host_api::Host* host) {
    if (!enabled.load()) return 0; // Folder Sync is disabled or has not had start_mod() called yet
    if (version != emu_host_api::Version) return emu_host_api::Version;
    if (!plugin || !host) return 0;
    std::lock_guard lock(connectMutex);
    if (connected.load(std::memory_order_acquire)) return 0; // Already paired with another VEmu mod
    pluginTable = *plugin;
    *host = hostTable;
    connected.store(true, std::memory_order_release);
    Log("VEmu console mod paired with Folder Sync");
    return emu_host_api::Version;
}
}

extern "C" __declspec(dllexport) int folder_sync_host_connect(int version, const emu_host_api::Plugin* plugin, emu_host_api::Host* host) {
    return folder_sync::addon::emu::Connect(version, plugin, host);
}
