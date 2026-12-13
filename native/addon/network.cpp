#include "addon.h"
#include "folder_sync/addon_wire.h"
#include "folder_sync/build_wire.h"
#include <windows.h>
#include <psapi.h>
#include <bcrypt.h>
#include "MinHook.h"
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>
#include <map>
#include <set>
#include <deque>
#include <chrono>
#include <cstring>

namespace folder_sync::addon {
namespace {
using Clock = std::chrono::steady_clock;
using namespace addon_wire;
ISteamNetworkingSockets* sockets = nullptr;
ISteamNetworkingUtils* utils = nullptr;
using RecvFn = int(__fastcall*)(ISteamNetworkingSockets*, uint32, SteamNetworkingMessage_t**, int);
using ConfigureFn = EResult(__fastcall*)(ISteamNetworkingSockets*, HSteamNetConnection, int, const int*, const uint16*);
using CloseFn = bool(__fastcall*)(ISteamNetworkingSockets*, HSteamNetConnection, int, const char*, bool);
RecvFn receiveConnection = nullptr, receivePoll = nullptr;
ConfigureFn configure = nullptr;
CloseFn closeConnection = nullptr;
using InitFn = bool(*)(const SteamNetworkingIdentity*, SteamNetworkingErrMsg&);
InitFn initialize = nullptr;
std::recursive_mutex installMutex;
// lanes > 0: Multivoid configured the connection's lanes (its admission edge)
struct Event { HSteamNetConnection connection; int lanes; std::vector<uint8_t> bytes; };
std::mutex eventMutex;
std::deque<Event> events;
size_t queuedBytes = 0;
bool queueOverflow = false;
struct Peer {
    HSteamNetConnection connection;
    int slot, lanes;
    int64 connectionUserData;
    bool host, active = false;
    uint32_t generation;
    uint64_t localNonce, remoteNonce = 0;
    Clock::time_point lastHello{};
    int hellos = 0;
    bool hasSync = true; // false when peer runs standalone True Netplay without Folder Sync
    std::deque<std::string> buildQueue; // building lines waiting for send-buffer room
    double buildTokens = 40;            // host: client intents allowed now (20/s, burst 40)
    int buildFrames = 0;                // host: new frames this client created this session
    Clock::time_point buildRefill = Clock::now();
};
std::map<HSteamNetConnection, Peer> peers;
std::mutex linkStatusMutex;
std::string linkStatusText;
uint64_t epoch = 1;
uint32_t generation = 1;
std::atomic<bool> attached{false};
// Stock builds whose admission edge (FinishPeerConnected -> ConfigureConnectionLanes) and lanes were checked.
struct Build { const char* hash; const char* name; };
constexpr Build supportedBuilds[] = {
    {"c4b30e1b3ca6a5582c8f4592673c8e48f48836197269f96c493de89639e08cc4", "b208"},
    {"a304d30b1bb9e84161b1e8a16de57597359f14892812ff7badead507f6e3b396", "b292"},
};
const char* SupportedBuild(const std::string& hash) {
    for (const auto& build : supportedBuilds) if (hash == build.hash) return build.name;
    return nullptr;
}
uint64_t Nonce() {
    uint64_t value{};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 || !value)
        throw std::runtime_error("Cannot mint addon session nonce");
    return value;
}
void Queue(Event event) {
    std::lock_guard lock(eventMutex);
    if (events.size() >= 4096 || queuedBytes + event.bytes.size() > 16 * 1024 * 1024) { queueOverflow = true; return; }
    queuedBytes += event.bytes.size(); events.push_back(std::move(event));
}
int Filter(SteamNetworkingMessage_t** messages, int count) {
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        auto* message = messages[i];
        if (message && message->m_pData && message->m_cbSize >= 0 &&
            IsOurs({static_cast<const uint8_t*>(message->m_pData), static_cast<size_t>(message->m_cbSize)})) {
            if (enabled.load() && message->m_cbSize <= static_cast<int>(headerSize + 33000)) {
                const auto* begin = static_cast<const uint8_t*>(message->m_pData);
                Queue({message->m_conn, 0, {begin, begin + message->m_cbSize}});
            }
            message->Release(); // We own only our messages. Ordinary messages remain in their original order.
        } else messages[kept++] = message;
    }
    for (int i = kept; i < count; ++i) messages[i] = nullptr;
    return kept;
}
int __fastcall ReceiveConnection(ISteamNetworkingSockets* self, uint32 connection, SteamNetworkingMessage_t** messages, int max) {
    auto count = receiveConnection(self, connection, messages, max);
    return self == sockets && count > 0 ? Filter(messages, count) : count;
}
int __fastcall ReceivePoll(ISteamNetworkingSockets* self, uint32 poll, SteamNetworkingMessage_t** messages, int max) {
    auto count = receivePoll(self, poll, messages, max);
    return self == sockets && count > 0 ? Filter(messages, count) : count;
}
EResult __fastcall Configure(ISteamNetworkingSockets* self, HSteamNetConnection conn, int lanes, const int* priorities, const uint16* weights) {
    auto result = configure(self, conn, lanes, priorities, weights);
    // In the supported build this edge occurs in FinishPeerConnected, after game admission.
    // Do not call GNS or the file worker from inside a transport callback.
    if (self == sockets && result == k_EResultOK && enabled.load()) Queue({conn, lanes, {}});
    return result;
}
bool __fastcall Close(ISteamNetworkingSockets* self, HSteamNetConnection conn, int reason, const char* text, bool linger) {
    auto result = closeConnection(self, conn, reason, text, linger);
    if (self == sockets) Queue({conn, -1, {}});
    return result;
}
// Connection-wide pending bytes (reliable + unreliable) and Multivoid's current paced send rate.
bool LinkPending(const Peer& peer, int& pending, int& sendRate) {
    SteamNetConnectionRealTimeStatus_t status{};
    if (sockets->GetConnectionRealTimeStatus(peer.connection, &status, 0, nullptr) != k_EResultOK
        || status.m_eState != k_ESteamNetworkingConnectionState_Connected) return false;
    pending = status.m_cbPendingReliable + status.m_cbPendingUnreliable;
    sendRate = status.m_nSendRateBytesPerSecond;
    return true;
}
bool Send(Peer& peer, Kind kind, std::span<const uint8_t> body = {}, bool reliable = true) {
    // Multivoid's SendRateControl samples connection-wide pending bytes at 10 Hz and holds the link rate
    // untouched while demand < 8 KiB (kIdleDemandBytes). Because it only counts Multivoid's own queued bytes,
    // letting our addon push pending >= 8 KiB makes it read negative/zero goodput and clamp the entire
    // connection's SendRateMin/Max down to 32 KiB/s (lab, 2026-12-07). Keep projected pending strictly below
    // 8 KiB with headroom reserved for live video, audio, control and Multivoid's own packets.
    // shortcut: assumes Multivoid's SendRateControl idle threshold stays at 8 KiB; adapt these ceilings if a
    // future Multivoid build changes kIdleDemandBytes or provides a shared-traffic send path.
    // shortcut: on a lossy or slow link GNS's own resends or Multivoid's bursts can still cross 8 KiB once, and
    // nothing lifts the rate again; the link then stays at 32 KiB/s (what 0.4.0 always had). If the "rate=" log
    // value shows this in real two-PC play, restore the opening rate from here.
    const bool fileChunk = kind == Kind::Data && !body.empty() && body[0] == 1;
    if (fileChunk && emu::Busy() && emu::HasPendingVideo(peer.slot)) return false;
    int pending = 0, sendRate = 0;
    if (!LinkPending(peer, pending, sendRate)) return false;
    int limit = 6656;
    if (fileChunk) {
        limit = emu::Busy() ? std::min(3584, std::max(2560, sendRate * 25 / 1000)) : 5120;
    } else if (kind == Kind::Live && reliable) {
        limit = std::min(5120, std::max(2560, sendRate * 35 / 1000));
    } else if (kind == Kind::Emu) {
        limit = 7168;
    }
    const int own = static_cast<int>(body.size()) + static_cast<int>(headerSize) + 16;
    // The handshake (52 bytes) always goes: a refused Ack is not repeated, and a join's save stream keeps the link
    // full for longer than the client keeps asking. A message too big for its limit goes when the link is nearly
    // empty, or it would wait for ever and hold up everything behind it.
    const bool handshake = kind == Kind::Hello || kind == Kind::Ack || kind == Kind::Confirm;
    if (!handshake && pending + own > limit && (own <= limit || pending > 1024)) return false;
    auto bytes = Encode(kind, peer.localNonce, kind == Kind::Hello ? 0 : peer.remoteNonce, body);
    auto* message = utils->AllocateMessage(static_cast<int>(bytes.size()));
    if (!message) return false;
    std::memcpy(message->m_pData, bytes.data(), bytes.size());
    message->m_conn = peer.connection;
    // NoNagle flushes each 2 KiB chunk/video piece onto the wire immediately instead of sitting in
    // m_cbPendingReliable for 5 ms where Multivoid's 10 Hz sampler could see it pile up.
    message->m_nFlags = reliable ? k_nSteamNetworkingSend_ReliableNoNagle : k_nSteamNetworkingSend_UnreliableNoNagle;
    message->m_idxLane = static_cast<uint16>(peer.lanes >= 3 ? 2 : 0);
    int64 result = 0;
    sockets->SendMessages(1, &message, &result, true);
    return result > 0;
}
void QueueBuild(Peer& peer, const std::string& line) {
    if (peer.buildQueue.size() >= 20000) { peer.buildQueue.clear(); Log("Building queue overflowed for peer " + std::to_string(peer.slot) + "; rejoin to resync walls"); }
    peer.buildQueue.push_back(line);
}
void ReceiveBuild(Peer& peer, std::span<const uint8_t> body) {
    std::string line(body.begin(), body.end());
    if (!peer.host) { // from the host: authoritative, but only what a host sends. The rest of Lua's inbox (emuNet, role,
        // emuSize...) is this PC's own addon talking, which a host must not be able to fake. One line each: JSONL.
        static const std::set<std::string> hostTypes{"up", "rm", "snap", "snapEnd", "media", "rules", "flag", "pic"};
        const auto message = nlohmann::json::parse(line, nullptr, false);
        if (message.is_object() && message.contains("t") && message["t"].is_string() && hostTypes.count(message["t"].get<std::string>()))
            build::ToLua(message.dump());
        return;
    }
    auto now = Clock::now();
    peer.buildTokens = std::min(40.0, peer.buildTokens + std::chrono::duration<double>(now - peer.buildRefill).count() * 20);
    peer.buildRefill = now;
    if (peer.buildTokens < 1) return;
    peer.buildTokens -= 1;
    if (auto other = build_wire::SanitizeClientLine(line)) { build::ToLua(*other); return; } // media request or flag picture
    auto clean = build_wire::SanitizeIntent(line, build::Known());
    if (!clean) { Log("Refused a building intent from peer " + std::to_string(peer.slot)); return; }
    auto intent = nlohmann::json::parse(*clean);
    const auto key = intent["k"].get<std::string>();
    if (!build::Known().count(key)) {
        if (peer.buildFrames >= 500) { Log("Peer " + std::to_string(peer.slot) + " reached the frame limit for this session"); return; }
        ++peer.buildFrames;
        build::Reserve(key, intent["c"].get<int>());
    }
    build::ToLua(*clean);
}
void ReceiveBuildSafely(Peer& peer, std::span<const uint8_t> body) {
    // A hostile line must never end the addon thread.
    try { ReceiveBuild(peer, body); }
    catch (const std::exception& ex) { Log(std::string("Dropped a building message: ") + ex.what()); }
}
void PumpBuild() {
    const bool client = !peers.empty() && !peers.begin()->second.host;
    build::SetRole(client ? "client" : "host");
    static Clock::time_point nextRead{};
    // Lua writes at most once a second; reading every 250 ms keeps file opens off the 20 ms tick.
    if (Clock::now() >= nextRead) {
        nextRead = Clock::now() + std::chrono::milliseconds(250);
        for (auto& line : build::TakeLua()) {
            if (emu::FromLua(line)) continue;
            if (!client) build::Track(line);
            for (auto& [_, peer] : peers) if (peer.active && peer.hasSync) QueueBuild(peer, line);
        }
    }
    for (auto& [_, peer] : peers) {
        while (peer.active && peer.hasSync && !peer.buildQueue.empty()) {
            const auto& line = peer.buildQueue.front();
            if (!Send(peer, Kind::Build, {reinterpret_cast<const uint8_t*>(line.data()), line.size()})) break;
            peer.buildQueue.pop_front();
        }
    }
}
bool ExecutableIn(HMODULE module, const void* address) {
    MEMORY_BASIC_INFORMATION memory{};
    return VirtualQuery(address, &memory, sizeof(memory)) && memory.AllocationBase == module
        && memory.State == MEM_COMMIT && !(memory.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        && (memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}
bool Initialize(const SteamNetworkingIdentity* identity, SteamNetworkingErrMsg& error) {
    bool result = initialize(identity, error);
    if (result) {
        try { InstallNetworkAdapter(); }
        catch (const std::exception& ex) { SetAdapterStatus(std::string("Adapter attach failed: ") + ex.what()); }
    }
    return result;
}
void PublishLink() {
    Link link; link.epoch = epoch;
    for (auto& [_, peer] : peers) {
        if (!peer.hasSync) continue;
        link.host = peer.host;
        if (peer.active) { link.running = true; link.peers[peer.slot] = peer.generation; }
    }
    Service().UpdateLink(link);
}
}

bool EmuSend(int slot, bool live, std::span<const uint8_t> body, bool reliable) {
    for (auto& [_, peer] : peers) if (peer.active && peer.slot == slot) return Send(peer, live ? Kind::Live : Kind::Emu, body, reliable);
    return false;
}

int EmuPending(int slot) {
    int pending = 0, sendRate = 0;
    for (auto& [_, peer] : peers) if (peer.active && peer.slot == slot && LinkPending(peer, pending, sendRate)) return pending;
    return 0;
}

std::string LinkStatus() {
    std::lock_guard lock(linkStatusMutex);
    return linkStatusText;
}

bool InstallNetworkAdapter() {
    std::lock_guard lock(installMutex);
    if (attached.load()) return true;
    HMODULE modules[2048]{}; DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return false;
    for (size_t i = 0; i < std::min<size_t>(needed / sizeof(HMODULE), std::size(modules)); ++i) {
        auto module = modules[i];
        auto socketsExport = GetProcAddress(module, "SteamNetworkingSockets_LibV12");
        auto utilsExport = GetProcAddress(module, "SteamNetworkingUtils_LibV4");
        if (!socketsExport || !utilsExport || !GetProcAddress(module, "start_mod")) continue;
        wchar_t path[32768]{};
        if (!GetModuleFileNameW(module, path, 32768)) continue;
        static std::map<HMODULE, std::string> fingerprints;
        auto found = fingerprints.find(module);
        if (found == fingerprints.end()) found = fingerprints.emplace(module, HashProgram(path)).first;
        const char* build = SupportedBuild(found->second);
        if (!build) {
            SetAdapterStatus("Automatic sync unavailable: this Multivoid build needs an adapter update (" + found->second.substr(0, 12) + ")");
            return false;
        }
        if (!initialize) {
            auto initExport = GetProcAddress(module, "GameNetworkingSockets_Init");
            if (!initExport || MH_CreateHook(reinterpret_cast<void*>(initExport), reinterpret_cast<void*>(&Initialize),
                reinterpret_cast<void**>(&initialize)) != MH_OK) {
                SetAdapterStatus("Cannot observe networking startup; automatic sync disabled"); return false;
            }
            if (MH_EnableHook(reinterpret_cast<void*>(initExport)) != MH_OK) {
                MH_RemoveHook(reinterpret_cast<void*>(initExport)); initialize = nullptr;
                SetAdapterStatus("Cannot enable networking startup observer; automatic sync disabled"); return false;
            }
            SetAdapterStatus(std::string("Stock Multivoid ") + build + " detected; waiting for a multiplayer session");
        }
        sockets = reinterpret_cast<ISteamNetworkingSockets*(*)()>(socketsExport)();
        utils = reinterpret_cast<ISteamNetworkingUtils*(*)()>(utilsExport)();
        if (!sockets || !utils) return false;
        // These are the public SteamNetworkingSockets012 vtable slots, not Multivoid private offsets.
        static_assert(STEAMNETWORKINGSOCKETS_INTERFACE_VERSION[24] == '2');
        auto** table = *reinterpret_cast<void***>(sockets);
        struct Hook { int slot; void* replacement; void** original; };
        Hook hooks[] = {
            {14, reinterpret_cast<void*>(&ReceiveConnection), reinterpret_cast<void**>(&receiveConnection)},
            {27, reinterpret_cast<void*>(&ReceivePoll), reinterpret_cast<void**>(&receivePoll)},
            {20, reinterpret_cast<void*>(&Configure), reinterpret_cast<void**>(&configure)},
            {5, reinterpret_cast<void*>(&Close), reinterpret_cast<void**>(&closeConnection)}
        };
        for (const auto& hook : hooks) if (!ExecutableIn(module, table[hook.slot])) {
            SetAdapterStatus("Networking interface validation failed; automatic sync disabled"); return false;
        }
        std::vector<void*> installed;
        for (const auto& hook : hooks) {
            if (MH_CreateHook(table[hook.slot], hook.replacement, hook.original) != MH_OK) {
                for (auto* target : installed) MH_RemoveHook(target);
                SetAdapterStatus("Networking hooks could not be installed; automatic sync disabled"); return false;
            }
            installed.push_back(table[hook.slot]);
        }
        bool queued = true;
        for (auto* target : installed) queued &= MH_QueueEnableHook(target) == MH_OK;
        if (!queued || MH_ApplyQueued() != MH_OK) {
            for (auto* rollback : installed) { MH_DisableHook(rollback); MH_RemoveHook(rollback); }
            SetAdapterStatus("Networking hooks could not be enabled; automatic sync disabled"); return false;
        }
        attached.store(true);
        SetAdapterStatus(std::string("Stock Multivoid ") + build + " adapter attached. Join a session through Multivoid.");
        return true;
    }
    return false;
}

bool NetworkTick() {
    if (!attached.load()) return false;
    std::deque<Event> batch;
    bool overflow;
    { std::lock_guard lock(eventMutex); batch.swap(events); queuedBytes = 0; overflow = queueOverflow; queueOverflow = false; }
    if (!enabled.load() || overflow) {
        if (!peers.empty()) { peers.clear(); ++epoch; }
        PublishLink();
        emu::Tick(true, {});
        if (overflow) SetAdapterStatus("Folder Sync receive queue overflowed; rejoin to resume sync. Gameplay remains connected.");
        return false;
    }
    for (auto& event : batch) {
        if (event.lanes == -1) { peers.erase(event.connection); continue; }
        if (event.lanes > 0) {
            SteamNetConnectionInfo_t info{};
            if (!sockets->GetConnectionInfo(event.connection, &info)
                || info.m_eState != k_ESteamNetworkingConnectionState_Connected) continue;
            bool host = info.m_hListenSocket != k_HSteamListenSocket_Invalid;
            auto slot = host ? info.m_nUserData : 0;
            if (host && (slot < 1 || slot >= 4)) continue;
            if (!peers.empty() && peers.begin()->second.host != host) continue;
            for (auto it = peers.begin(); it != peers.end();) {
                if (it->first != event.connection && it->second.slot == slot) it = peers.erase(it);
                else ++it;
            }
            if (!peers.count(event.connection) && peers.size() < 3) {
                peers.emplace(event.connection, Peer{event.connection, static_cast<int>(slot), event.lanes, info.m_nUserData,
                    host, false, generation++, Nonce()});
                Log(std::string("Admitted Multivoid connection observed: ") + (host ? "host" : "client") + " peer " + std::to_string(slot));
            }
            continue;
        }
        auto found = peers.find(event.connection);
        if (found == peers.end()) continue; // Not admitted by Multivoid; never exposes files.
        auto& peer = found->second;
        auto packet = Decode(event.bytes);
        if (!packet) continue;
        if (packet->kind == Kind::Hello && peer.host && !peer.active) {
            if (peer.remoteNonce && peer.remoteNonce != packet->sender) continue;
            peer.remoteNonce = packet->sender;
            Send(peer, Kind::Ack);
        } else if (packet->kind == Kind::Ack && !peer.host && packet->receiver == peer.localNonce) {
            if (peer.remoteNonce && peer.remoteNonce != packet->sender) continue;
            peer.remoteNonce = packet->sender;
            if (Send(peer, Kind::Confirm)) peer.active = true;
        } else if (packet->kind == Kind::Confirm && peer.host && packet->receiver == peer.localNonce
            && packet->sender == peer.remoteNonce) {
            if (!peer.active) for (auto& line : build::Snapshot()) QueueBuild(peer, line);
            peer.active = true;
        } else if (packet->kind == Kind::Build && peer.active && packet->receiver == peer.localNonce
            && packet->sender == peer.remoteNonce) {
            ReceiveBuildSafely(peer, packet->body);
        } else if ((packet->kind == Kind::Emu || packet->kind == Kind::Live) && peer.active && packet->receiver == peer.localNonce
            && packet->sender == peer.remoteNonce) {
            if (packet->kind == Kind::Emu) {
                const auto msg = nlohmann::json::parse(packet->body.begin(), packet->body.end(), nullptr, false);
                if (msg.is_object() && msg.value("op", std::string()) == "caps" && !msg.value("sync", true)) {
                    if (peer.hasSync) {
                        peer.hasSync = false;
                        peer.buildQueue.clear();
                        Log("Peer " + std::to_string(peer.slot) + " is running standalone VotV True Netplay (skipping Folder Sync)");
                    }
                    continue;
                }
            }
            emu::Receive(peer.slot, packet->kind == Kind::Live, packet->body);
        } else if (packet->kind == Kind::Data && peer.active && peer.hasSync && packet->receiver == peer.localNonce
            && packet->sender == peer.remoteNonce) {
            PublishLink();
            if (!Service().Receive({peer.slot, peer.generation, epoch, {packet->body.begin(), packet->body.end()}})) {
                peers.erase(found);
                SetAdapterStatus("Folder Sync worker queue overflowed; rejoin to resume sync. Gameplay remains connected.");
            }
        }
    }
    for (auto it = peers.begin(); it != peers.end();) {
        SteamNetConnectionInfo_t info{};
        if (!sockets->GetConnectionInfo(it->first, &info) || info.m_eState != k_ESteamNetworkingConnectionState_Connected
            || info.m_nUserData != it->second.connectionUserData) { it = peers.erase(it); continue; }
        auto& peer = it->second;
        if (!peer.host && !peer.active && peer.hellos < 5 && Clock::now() - peer.lastHello >= std::chrono::seconds(2)) {
            if (Send(peer, Kind::Hello)) { ++peer.hellos; peer.lastHello = Clock::now(); }
        }
        ++it;
    }
    static bool hadPeers = false;
    if (hadPeers && peers.empty()) ++epoch;
    hadPeers = !peers.empty();
    PumpBuild();
    std::vector<int> slots;
    for (auto& [_, peer] : peers) if (peer.active) slots.push_back(peer.slot);
    emu::Tick(peers.empty() || peers.begin()->second.host, slots);
    PublishLink();
    bool drained = false; // sent, or refused for now: either way more waits, so the next pass must come soon
    Service().Drain([&](const Frame& frame) {
        for (auto& [_, peer] : peers) if (peer.active && peer.hasSync && peer.slot == frame.peer && peer.generation == frame.generation) {
            drained = true;
            if (!Send(peer, Kind::Data, frame.bytes)) return false;
            return true;
        }
        return false;
    }, 8);
    static Clock::time_point nextLinkLog{};
    if (Clock::now() >= nextLinkLog) {
        nextLinkLog = Clock::now() + std::chrono::milliseconds(500);
        std::string summary;
        for (const auto& [_, peer] : peers) {
            if (!peer.active) continue;
            SteamNetConnectionRealTimeStatus_t st{};
            SteamNetConnectionRealTimeLaneStatus_t lanes[8]{};
            const int count = std::min(8, std::max(peer.lanes, 1));
            if (sockets->GetConnectionRealTimeStatus(peer.connection, &st, count, lanes) != k_EResultOK) continue;
            long long qMs = st.m_usecQueueTime / 1000;
            if (qMs < 0 || qMs > 60000) qMs = -1;
            if (!summary.empty()) summary += " | ";
            summary += "p" + std::to_string(peer.slot) + " rate=" + std::to_string(st.m_nSendRateBytesPerSecond)
                + "B/s out=" + std::to_string(static_cast<int>(st.m_flOutBytesPerSec))
                + "B/s pend=" + std::to_string(st.m_cbPendingReliable) + "+" + std::to_string(st.m_cbPendingUnreliable)
                + "B unacked=" + std::to_string(st.m_cbSentUnackedReliable) + "B q=" + std::to_string(qMs) + "ms lanes=[";
            for (int i = 0; i < count; ++i) {
                if (i) summary += ",";
                summary += std::to_string(lanes[i].m_cbPendingReliable) + "/" + std::to_string(lanes[i].m_cbPendingUnreliable);
            }
            summary += "]";
        }
        std::lock_guard lock(linkStatusMutex);
        linkStatusText = std::move(summary);
    }
    bool buildPending = false;
    for (const auto& [_, peer] : peers) if (peer.active && !peer.buildQueue.empty()) buildPending = true;
    return emu::Busy() || drained || buildPending || emu::HasPendingVideo();
}
}
