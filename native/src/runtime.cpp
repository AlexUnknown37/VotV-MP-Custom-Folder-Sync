#include "folder_sync/runtime.h"
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <condition_variable>
#include <chrono>
#include <cstring>
#include <ctime>
#include <algorithm>

namespace folder_sync {
namespace {
using Clock = std::chrono::steady_clock;
uint64_t NewId() {
    uint64_t value = 0;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 || !value)
        throw std::runtime_error("Cannot generate content request ID");
    return value;
}
std::string OldHash(const fs::path& path) { return fs::exists(path) ? Hash(path) : ""; }
bool Same(const Entry& a, const Entry& b) { return a.path == b.path && a.hash == b.hash && a.size == b.size; }
bool StreamList(const Entry& e) { return PathKey(Utf8(Path(e.path).filename())) == "online.txt"; }
std::string Stamp() { // local time, e.g. 2026-12-04 14:05
    const auto now = std::time(nullptr); std::tm local{}; localtime_s(&local, &now);
    char text[32]{}; std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local); return text;
}
}
struct Runtime::Impl {
    struct Want { Entry file; std::string previous; bool approved = false; Clock::time_point requested = Clock::now(); };
    struct Upload { int peer; uint64_t id; Entry file; std::ifstream stream; uint64_t offset = 0; bool begun = false; };
    struct Download { int peer; uint64_t id; Want want; fs::path path; std::ofstream stream; uint64_t offset = 0; Clock::time_point last; };
    struct Offer { Pending view; std::string previous; Clock::time_point created; };
    struct CatalogSend { uint64_t id; bool emulation; std::vector<Entry> files; size_t sent = 0; bool begun = false; };
    using Id = std::pair<int, uint64_t>;
    fs::path state;
    std::function<void(const std::string&)> onStatus;
    Settings cfg;
    std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    bool quit = false;
    Link link, active;
    View view;
    std::deque<Frame> inbound, outbound;
    size_t incomingBytes = 0, outgoingBytes = 0;
    std::array<size_t, 4> peerBytes{}; // of outgoingBytes, what waits for each peer
    std::deque<std::function<void()>> commands;
    std::map<std::string, Entry> local, remote, assembling;
    HashCache hashCache;
    std::map<Id, Want> wants;
    std::map<Id, Entry> offered;
    std::map<Id, Offer> approvals;
    std::map<Id, Upload> uploads;
    std::map<Id, Download> downloads;
    std::map<int, CatalogSend> catalogs;
    std::deque<Entry> automatic;
    std::vector<Entry> held;                 // unusual files waiting for the player's OK
    std::set<std::string> allowed, skipped;  // path|hash decisions for this session
    uint64_t catalog = 0, catalogBytes = 0;
    size_t announced = 0;
    bool hostEmulation = false;
    bool awaitingCatalog = false;
    bool customSeen = false;
    std::string customSignature;
    Clock::time_point lastCheck{}, lastCatalog{};
    // Shared music. Picks and the received/deleted lists are kept in the state folder across sessions.
    struct Quota { size_t songs = 0; uint64_t bytes = 0; };
    std::set<std::string> shared;               // PathKey of my own songs that I share
    std::map<std::string, Received> received;   // songs from other players, by PathKey of the file
    std::map<std::string, Received> deleted;    // by hash; not fetched again until restored
    std::array<std::set<std::string>, 4> relay; // host: hashes each connected client shares this session
    std::array<Quota, 4> quota;                 // host: songs taken without a prompt, per client slot and session
    std::set<std::string> sent;                 // client: hashes already offered this session
    std::string session;                        // local start time of this Multivoid session
    bool musicChanged = true;
    // ROM on play: the ROM a console runs is offered once to each other player, who answers Download or Just watch.
    static constexpr uint64_t playLimit = 32ull * 1024 * 1024; // single-file ROMs only; disc images are too slow for now
    std::string playingPath;                    // the ROM file my console runs (absolute), as the game reported it
    std::optional<Entry> playing;               // the same as a catalog entry, when "offer the ROM I play" is on
    std::map<uint64_t, Entry> playOffers;       // client: upload ids the host may permit (kept apart from song offers)
    std::array<std::string, 4> playingBy;       // host: the hash each client says it plays
    std::array<std::set<std::string>, 4> told;  // hashes already offered to each peer this session
    std::vector<RomOffer> romOffers;            // offers waiting for my answer
    std::vector<NetplayNeed> netplayNeeds;      // exact files True Netplay asked to sync
    std::map<std::string, uint64_t> offerIds;   // host: hash -> the client's upload id
    std::set<std::string> answered;             // hashes I answered this session

    // Mine, plus (host) what a client plays once I have it: other clients can only fetch from the host.
    void OfferPlaying() {
        if (!active.running || !cfg.enableEmulation) return;
        std::vector<std::pair<Entry, int>> offers; // file, the slot it came from (-1: mine)
        if (playing) offers.emplace_back(*playing, -1);
        if (active.host) for (int from = 1; from < 4; ++from) {
            if (playingBy[from].empty()) continue;
            for (const auto& [key, file] : local) if (IsRom(file) && file.hash == playingBy[from]) { offers.emplace_back(file, from); break; }
        }
        for (int peer = 0; peer < 4; ++peer) {
            if (!active.peers[peer]) continue;
            for (const auto& [file, from] : offers) {
                if (from == peer || told[peer].count(file.hash)) continue;
                Json message{{"op", "playing"}, {"file", file}};
                if (!active.host) {
                    // The host may answer Download: that is a permit for this upload id.
                    if (playOffers.size() >= 32) playOffers.clear();
                    const auto id = NewId();
                    message["id"] = id;
                    if (!Control(peer, message)) continue;
                    playOffers.emplace(id, file);
                } else if (!Control(peer, message)) continue;
                told[peer].insert(file.hash);
            }
        }
    }

    explicit Impl(fs::path dir, std::function<void(const std::string&)> notify) : state(fs::absolute(dir)), onStatus(std::move(notify)) {
        NoLinks(state); fs::create_directories(state / "staging");
        cfg = Defaults();
        if (fs::exists(state / "settings.json")) {
            std::ifstream input(state / "settings.json");
            try { auto saved = Json::parse(input).get<Settings>(); ValidateSettings(saved, state); cfg = std::move(saved); }
            catch (const std::exception& ex) { view.status = std::string("Settings could not be read; using defaults: ") + ex.what(); }
        }
        view.settings = cfg;
        if (!view.status.empty() && onStatus) onStatus(view.status); // into the log too: the next status line replaces it
        std::vector<Received> songs, gone;
        Load("shared-music.json", shared); Load("received-music.json", songs); Load("deleted-music.json", gone);
        for (auto& song : songs) if (IsSong({song.file})) received.emplace(PathKey(song.file), song);
        for (auto& song : gone) deleted.emplace(song.hash, song);
        worker = std::thread([this] { Run(); });
    }
    ~Impl() {
        { std::lock_guard<std::mutex> lock(mutex); quit = true; cv.notify_all(); }
        worker.join();
        Clear();
    }
    template<class T> void Load(const char* name, T& into) {
        if (!fs::exists(state / name)) return;
        std::ifstream input(state / name);
        try { into = Json::parse(input).get<T>(); }
        catch (const std::exception& ex) { view.status = std::string(name) + " could not be read: " + ex.what(); }
    }
    void Save(const char* name, const Json& value) {
        const auto temp = state / (std::string(name) + ".tmp");
        { std::ofstream out(temp); out << value.dump(2); if (!out.good()) throw std::runtime_error(std::string("Cannot save ") + name); }
        if (!MoveFileExW(temp.c_str(), (state / name).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error(std::string("Cannot save ") + name);
    }
    void SaveMusic() {
        std::vector<Received> songs, gone;
        for (const auto& [key, song] : received) songs.push_back(song);
        for (const auto& [hash, song] : deleted) gone.push_back(song);
        Save("received-music.json", songs); Save("deleted-music.json", gone); musicChanged = true;
    }
    void ResolvePlaying() {
        playing.reset();
        if (playingPath.empty() || !cfg.enableEmulation || !cfg.shareRomOnPlay) return;
        const auto find = [&]() -> const Entry* {
            for (const auto& [key, file] : local) {
                std::error_code ec;
                if (IsRom(file) && fs::equivalent(Resolve(cfg, file.path), Path(playingPath), ec)) return &file;
            }
            return nullptr;
        };
        const Entry* found = find();
        if (!found) { RefreshLocal(); found = find(); }
        if (!found) { Note("The ROM being played is outside the VEmu ROM folder; it is not offered"); return; }
        if (found->size > playLimit) { Note("The ROM being played is over 32 MiB; it is not offered"); return; }
        playing = *found;
        Note("Offering the game being played to the other players: " + Utf8(Path(found->path).filename()));
    }
    bool Have(const std::string& hash) const {
        return std::any_of(local.begin(), local.end(), [&](const auto& item) { return item.second.hash == hash; });
    }
    // A received song never replaces a file: "name (shared).mp3", then "name (shared 2).mp3", ...
    std::string FreeSong(const std::string& path) const {
        const auto name = Path(path).filename();
        for (int n = 0; n < 1000; ++n) {
            auto free = "Custom/radio/" + Utf8(name.stem()) + (n == 0 ? "" : n == 1 ? " (shared)" : " (shared " + std::to_string(n) + ")") + Utf8(name.extension());
            if (!fs::exists(Resolve(cfg, free))) return free;
        }
        throw std::runtime_error("Too many songs share one name");
    }
    void Note(const std::string& text) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            view.status = text;
            if (view.activity.empty() || view.activity.back() != text) view.activity.push_back(text);
            if (view.activity.size() > 40) view.activity.erase(view.activity.begin());
        }
        if (onStatus) onStatus(text);
    }
    void Publish() {
        std::lock_guard<std::mutex> lock(mutex);
        view.settings = cfg; view.host = active.host; view.running = active.running;
        view.busy = !uploads.empty() || !downloads.empty() || !wants.empty() || !catalogs.empty() || !automatic.empty() || awaitingCatalog;
        view.roms.clear(); view.approvals.clear(); view.contributions.clear(); view.transfers.clear();
        for (const auto& [id, down] : downloads) view.transfers.push_back({down.want.file.path, down.offset, down.want.file.size, false});
        for (const auto& [id, want] : wants) if (!downloads.count(id)) view.transfers.push_back({want.file.path, 0, want.file.size, false});
        for (const auto& [id, up] : uploads) view.transfers.push_back({up.file.path, up.offset, up.file.size, true});
        view.queuedFiles = automatic.size(); view.queuedBytes = 0;
        for (const auto& file : automatic) view.queuedBytes += file.size;
        for (const auto& [path, entry] : remote) if (IsRom(entry)) view.roms.push_back(entry);
        for (const auto& [id, offer] : approvals) view.approvals.push_back(offer.view);
        view.held = held; view.romOffers = romOffers; view.netplayNeeds = netplayNeeds;
        if (active.running && !active.host) for (const auto& [path, file] : local) {
            if (IsSongKey(path)) continue; // songs are shared from "Share my music"
            auto found = remote.find(path);
            if ((found == remote.end() || !Same(file, found->second)) && !StreamList(file)) view.contributions.push_back(file);
        }
        if (!musicChanged) return;
        musicChanged = false; view.music.clear(); view.received.clear(); view.deleted.clear();
        for (const auto& [key, file] : local) if (IsSongKey(key) && !received.count(key)) view.music.push_back({file, shared.count(key) != 0});
        for (const auto& [key, song] : received) view.received.push_back(song);
        for (const auto& [hash, song] : deleted) view.deleted.push_back(song);
    }
    bool Emit(int peer, std::vector<uint8_t> bytes) {
        std::lock_guard<std::mutex> lock(mutex);
        if (peer < 0 || peer >= 4 || !active.running || !active.peers[peer]) return false;
        if (outgoingBytes + bytes.size() > 4 * 1024 * 1024 || outbound.size() >= 12000) return false;
        outgoingBytes += bytes.size(); peerBytes[peer] += bytes.size();
        outbound.push_back({peer, active.peers[peer], active.epoch, std::move(bytes)});
        return true;
    }
    bool Control(int peer, Json message) {
        auto text = message.dump();
        if (text.size() > 32000) throw std::runtime_error("Control packet is too large");
        std::vector<uint8_t> bytes(text.size() + 1); bytes[0] = 0;
        std::memcpy(bytes.data() + 1, text.data(), text.size());
        return Emit(peer, std::move(bytes));
    }
    void MustControl(int peer, Json message) {
        if (!Control(peer, std::move(message))) throw std::runtime_error("Content send queue is full; retry sync shortly");
    }
    void Clear() {
        uploads.clear(); catalogs.clear();
        for (auto& [id, download] : downloads) {
            download.stream.close(); std::error_code ec; fs::remove(download.path, ec);
        }
        downloads.clear(); wants.clear(); offered.clear(); approvals.clear(); automatic.clear(); held.clear();
        remote.clear(); assembling.clear(); catalog = 0; catalogBytes = 0; awaitingCatalog = false;
        std::lock_guard<std::mutex> lock(mutex);
        outbound.clear(); outgoingBytes = 0; peerBytes = {};
    }
    void RefreshLocal() {
        ValidateSettings(cfg, state);
        { std::lock_guard<std::mutex> lock(mutex); view.busy = true; }
        auto files = Scan(cfg, &hashCache);
        local.clear();
        for (auto& file : files) local.emplace(PathKey(file.path), std::move(file));
        // A received song that was removed or changed by hand is no longer tracked.
        if (std::erase_if(received, [&](const auto& item) {
            auto found = local.find(item.first); return found == local.end() || found->second.hash != item.second.hash; })) SaveMusic();
        musicChanged = true;
        RefreshNetplayNeeds(true);
        // The game loads custom images/videos once at startup; tell the game-side mod to reload when they
        // change. Wait for a whole batch of downloads so ten new files cause one reload, not ten.
        if (!downloads.empty() || !wants.empty() || !automatic.empty() || awaitingCatalog) return;
        std::string signature;
        for (const auto& [key, file] : local) {
            auto path = key; // already lower-case
            std::replace(path.begin(), path.end(), '\\', '/');
            // icons/ is a cache the game writes itself; printer meshes are read from disk when printing
            if (path.rfind("custom/", 0) == 0 && path.rfind("custom/icons/", 0) != 0 && path.rfind("custom/meshes/", 0) != 0)
                signature += path + '\n' + file.hash + '\n';
        }
        if (customSeen && signature != customSignature) Note("Custom files changed");
        customSignature = std::move(signature); customSeen = true;
    }
    void RefreshNetplayNeeds(bool notifyReady = true) {
        bool anyRemoved = false;
        for (auto it = netplayNeeds.begin(); it != netplayNeeds.end();) {
            auto& n = *it;
            bool have = false;
            if (n.kind == "rom") {
                for (const auto& [k, f] : local) if (IsRom(f) && f.hash == n.hash && (!n.size || f.size == n.size)) { have = true; break; }
            } else if (!n.path.empty()) {
                auto f = local.find(PathKey(n.path));
                if (f != local.end() && f->second.hash == n.hash) have = true;
            }
            if (have) { it = netplayNeeds.erase(it); anyRemoved = true; continue; }
            n.busy = std::any_of(automatic.begin(), automatic.end(), [&](const Entry& e) { return e.hash == n.hash; })
                || std::any_of(wants.begin(), wants.end(), [&](const auto& w) { return w.second.file.hash == n.hash; })
                || std::any_of(downloads.begin(), downloads.end(), [&](const auto& d) { return d.second.want.file.hash == n.hash; });
            n.available = false; n.replace = false; n.detail.clear();
            if (!cfg.enableEmulation) {
                n.detail = "Tick 'Enable Emulation' above and click Save settings to sync this file.";
            } else if (!active.host) {
                const Entry* match = nullptr;
                if (n.kind == "rom") {
                    for (const auto& [k, e] : remote) if (IsRom(e) && e.hash == n.hash && (!n.size || e.size == n.size)) { match = &e; break; }
                } else if (!n.path.empty()) {
                    auto found = remote.find(PathKey(n.path));
                    if (found != remote.end() && found->second.hash == n.hash) match = &found->second;
                }
                if (match) {
                    n.available = true; n.path = match->path; n.size = match->size;
                    auto existing = local.find(PathKey(match->path));
                    n.replace = existing != local.end() && existing->second.hash != match->hash;
                } else if (n.peer != 0 && n.kind == "core") {
                    n.detail = "Cores sync from the host only; ask the host to share this exact core build.";
                } else if (n.peer != 0) {
                    n.detail = "This file is on another guest; ask the host to get it first, then click Sync now.";
                } else {
                    n.detail = "Not in the host's catalog yet. Check that the host ticked Enable Emulation, then click Sync now.";
                }
            } else {
                if (n.kind == "rom") {
                    auto offer = std::find_if(romOffers.begin(), romOffers.end(), [&](const RomOffer& o) { return o.file.hash == n.hash; });
                    if (offer != romOffers.end()) {
                        n.available = true; n.path = offer->file.path; n.size = offer->file.size; n.replace = offer->conflict;
                    } else {
                        n.detail = "Ask the console's owner to enable 'Offer the ROM I am playing', or push the ROM.";
                    }
                } else if (n.kind == "core") {
                    n.detail = "Cores sync from the host only; both PCs must use the same core build.";
                } else {
                    n.detail = "Ask the console's owner to push this BIOS/system file (My contributions), then approve it.";
                }
            }
            ++it;
        }
        if (notifyReady && anyRemoved && netplayNeeds.empty() && onStatus) onStatus("Netplay sync ready");
    }
    // What a client may see in my catalog, and so fetch from me.
    bool Visible(int peer, const std::string& key, const Entry& file, bool emulation) const {
        if (IsSongKey(key)) {
            // Songs are opt-in: my picks, plus what the other connected clients shared this session.
            bool share = shared.count(key) && !received.count(key);
            for (int other = 1; other < 4 && !share; ++other) share = other != peer && relay[other].count(file.hash);
            return share;
        }
        return !(IsCore(file) || IsRom(file) || IsSystem(file)) || (cfg.enableEmulation && emulation);
    }
    void Catalog(int peer, bool emulation) {
        if (catalogs.count(peer)) return;
        RefreshLocal();
        peerEmulation[peer] = cfg.enableEmulation && emulation;
        std::vector<Entry> files;
        for (const auto& [key, file] : local) if (Visible(peer, key, file, emulation)) files.push_back(file);
        Note("Sharing " + std::to_string(files.size()) + " catalog entries with peer " + std::to_string(peer));
        catalogs.emplace(peer, CatalogSend{NewId(), cfg.enableEmulation && emulation, std::move(files)});
    }
    void PumpCatalogs() {
        for (auto it = catalogs.begin(); it != catalogs.end();) {
            auto& send = it->second;
            if (!send.begun) {
                if (!Control(it->first, {{"op", "catalog-begin"}, {"id", send.id}, {"count", send.files.size()}, {"emulation", send.emulation}})) { ++it; continue; }
                send.begun = true;
            }
            for (int budget = 16; budget > 0 && send.sent < send.files.size(); --budget) {
                if (!Control(it->first, {{"op", "catalog-file"}, {"id", send.id}, {"file", send.files[send.sent]}})) break;
                ++send.sent;
            }
            if (send.sent == send.files.size() && Control(it->first, {{"op", "catalog-end"}, {"id", send.id}})) it = catalogs.erase(it);
            else ++it;
        }
    }
    // A catalog scan is expensive: one per peer every ten seconds. An early request waits its turn; dropping it
    // left that client waiting 30 s for a catalog that never came.
    void ServeHellos() {
        for (int peer = 0; peer < static_cast<int>(hello.size()); ++peer) {
            if (!hello[peer] || catalogs.count(peer) || Clock::now() - peerCatalog[peer] < std::chrono::seconds(10)) continue;
            const bool emulation = *hello[peer];
            hello[peer].reset(); peerCatalog[peer] = Clock::now();
            Catalog(peer, emulation);
        }
    }
    void BeginSync() {
        if (!active.running) { Note("Join a Multivoid session to synchronize"); return; }
        if (!active.host && (awaitingCatalog || !wants.empty() || !automatic.empty())) return;
        lastCheck = Clock::now();
        RefreshLocal();
        if (active.host) { Note("Host catalog updated; connected clients check periodically"); return; }
        if (!active.peers[0]) return;
        MustControl(0, {{"op", "hello"}, {"emulation", cfg.enableEmulation}});
        awaitingCatalog = true;
        lastCheck = lastCatalog = Clock::now();
        Note("Checking the host's Custom folder and optional emulator catalog");
    }
    void Request(const Entry& file) {
        Validate(file, cfg.maxFileBytes);
        for (const auto& [id, want] : wants) if (want.file.path == file.path) return;
        if (wants.size() >= 4) throw std::runtime_error("Wait for current transfers before requesting more files");
        const uint64_t id = NewId();
        Want want{file, OldHash(Resolve(cfg, file.path)), false};
        MustControl(0, {{"op", "get"}, {"id", id}, {"file", file}});
        wants.emplace(Id{0, id}, std::move(want));
    }
    void OfferMusic() {
        // One picked song at a time; the host answers permit or have, or queues it for its approval list.
        if (!active.running || active.host || !active.peers[0] || !offered.empty() || !uploads.empty()) return;
        for (const auto& key : shared) {
            auto found = local.find(key);
            if (found == local.end() || !IsSongKey(key) || received.count(key) || sent.count(found->second.hash)) continue;
            const auto id = NewId();
            if (!Control(0, {{"op", "offer"}, {"id", id}, {"file", found->second}})) return;
            sent.insert(found->second.hash); offered.emplace(Id{0, id}, found->second);
            return;
        }
    }
    void StartUpload(int peer, uint64_t id, const Entry& file) {
        Validate(file, cfg.maxFileBytes);
        if (uploads.size() >= 4 || uploads.count({peer, id})) throw std::runtime_error("Transfer slots are busy");
        auto path = Resolve(cfg, file.path);
        if (fs::file_size(path) != file.size || Hash(path) != file.hash) throw std::runtime_error("Requested file changed; refresh the catalog");
        Upload upload{peer, id, file, std::ifstream(path, std::ios::binary)};
        if (!upload.stream.is_open()) throw std::runtime_error("Cannot read content file");
        uploads.emplace(Id{peer, id}, std::move(upload));
    }
    void PumpUploads() {
        // 2 KiB chunks keep GNS pending bytes below Multivoid's 8 KiB SendRateControl idle threshold and avoid
        // blocking live audio/video; capping what waits for each peer at 16 KiB stops control messages
        // (hello/catalog) from waiting behind megabytes of queued file chunks, and a slow peer from stopping
        // the uploads to the others.
        for (int pass = 0; pass < 8; ++pass) {
            bool progressed = false;
            for (auto it = uploads.begin(); it != uploads.end();) {
                auto& up = it->second;
                try {
                    if (!up.begun) {
                        if (!Control(up.peer, {{"op", "begin"}, {"id", up.id}, {"file", up.file}})) { ++it; continue; }
                        up.begun = true; progressed = true;
                    }
                    if (up.offset == up.file.size) {
                        if (!Control(up.peer, {{"op", "end"}, {"id", up.id}})) { ++it; continue; }
                        it = uploads.erase(it); progressed = true; continue;
                    }
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (peerBytes[up.peer] >= 16 * 1024) { ++it; continue; }
                    }
                    const auto count = static_cast<size_t>(std::min<uint64_t>(2048, up.file.size - up.offset));
                    std::vector<uint8_t> bytes(17 + count); bytes[0] = 1;
                    std::memcpy(bytes.data() + 1, &up.id, 8); std::memcpy(bytes.data() + 9, &up.offset, 8);
                    up.stream.seekg(static_cast<std::streamoff>(up.offset));
                    up.stream.read(reinterpret_cast<char*>(bytes.data() + 17), count);
                    if (static_cast<size_t>(up.stream.gcount()) != count) throw std::runtime_error("File changed during transfer");
                    if (Emit(up.peer, std::move(bytes))) { up.offset += count; progressed = true; }
                    ++it;
                } catch (const std::exception& ex) {
                    Note(std::string("Upload stopped: ") + ex.what());
                    Control(up.peer, {{"op", "reject"}, {"id", up.id}});
                    it = uploads.erase(it);
                }
            }
            if (!progressed) break;
        }
    }
    void OnData(const Frame& frame) {
        if (frame.bytes.size() < 17) throw std::runtime_error("Short content chunk");
        uint64_t id, offset;
        std::memcpy(&id, frame.bytes.data() + 1, 8); std::memcpy(&offset, frame.bytes.data() + 9, 8);
        auto it = downloads.find({frame.peer, id});
        if (it == downloads.end()) throw std::runtime_error("Unrequested content chunk");
        auto& down = it->second;
        auto count = frame.bytes.size() - 17;
        if (!count || offset != down.offset || count > down.want.file.size - down.offset) throw std::runtime_error("Out-of-order or oversized content chunk");
        down.stream.write(reinterpret_cast<const char*>(frame.bytes.data() + 17), count);
        if (!down.stream.good()) throw std::runtime_error("Cannot write staged content");
        down.offset += count; down.last = Clock::now();
    }
    void OnControl(const Frame& frame) {
        auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
        const auto op = message.at("op").get<std::string>();
        const auto id = message.value("id", uint64_t{0});
        const Id key{frame.peer, id};
        if (op == "hello" && active.host) {
            hello[frame.peer] = message.at("emulation").get<bool>(); ServeHellos();
        } else if (op == "catalog-begin" && !active.host && frame.peer == 0) {
            if (!wants.empty()) return;
            catalog = id; announced = message.at("count").get<size_t>();
            if (!catalog || announced > 10000) throw std::runtime_error("Invalid catalog size");
            hostEmulation = message.at("emulation").get<bool>();
            assembling.clear(); catalogBytes = 0; awaitingCatalog = true; lastCatalog = Clock::now();
        } else if (op == "catalog-file" && !active.host && frame.peer == 0 && catalog && id == catalog) {
            auto file = message.at("file").get<Entry>(); Validate(file, cfg.maxFileBytes);
            if ((IsCore(file) || IsRom(file) || IsSystem(file)) && (!cfg.enableEmulation || !hostEmulation)) throw std::runtime_error("Unconsented emulation entry");
            if (file.size > 1024ull * 1024 * 1024 * 1024 - catalogBytes) throw std::runtime_error("Catalog exceeds 1 TiB");
            if (assembling.size() >= announced || !assembling.emplace(PathKey(file.path), file).second) throw std::runtime_error("Duplicate or excess catalog entries");
            catalogBytes += file.size; lastCatalog = Clock::now();
        } else if (op == "catalog-end" && !active.host && frame.peer == 0 && catalog && id == catalog) {
            if (assembling.size() != announced) throw std::runtime_error("Incomplete content catalog");
            for (const auto& [path, file] : assembling)
                for (auto slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1))
                    if (assembling.count(path.substr(0, slash))) throw std::runtime_error("A file conflicts with a directory in the catalog");
            remote = std::move(assembling); catalog = 0; awaitingCatalog = false;
            RefreshLocal(); held.clear();
            for (const auto& [path, file] : remote) {
                auto found = local.find(path);
                // ROMs and BIOS/system files are listed but never automatically fetched on join. Songs go by content,
                // not name: one I already have anywhere, or deleted from "Received music", is not fetched.
                if (IsRom(file) || IsSystem(file) || (IsSongKey(path) ? Have(file.hash) || deleted.count(file.hash) != 0
                                                                      : found != local.end() && Same(file, found->second))) continue;
                const auto decision = path + '|' + file.hash;
                if (!Unusual(file) || allowed.count(decision)) automatic.push_back(file);
                else if (!skipped.count(decision)) held.push_back(file);
            }
            if (!held.empty()) Note(std::to_string(held.size()) + " large or unusual file(s) wait for your OK in the Folder Sync menu");
            Note("Catalog ready. Custom and enabled cores sync automatically; choose ROMs in the overlay");
        } else if (op == "get" && active.host) {
            if (!id) throw std::runtime_error("Invalid content request ID");
            auto file = message.at("file").get<Entry>(); Validate(file, cfg.maxFileBytes);
            // Only what my catalog would list for this client: knowing a file's hash must not fetch an unshared song or ROM.
            // (StartUpload checks the request's size and hash against the file itself.)
            if (!Visible(frame.peer, PathKey(file.path), file, peerEmulation[frame.peer])) throw std::runtime_error("Requested file is not shared");
            // Resolve and hash the requested file, not a path selected by the remote outside a content root.
            StartUpload(frame.peer, id, file);
        } else if (op == "offer" && active.host) {
            auto file = message.at("file").get<Entry>(); Validate(file, cfg.maxFileBytes);
            if (StreamList(file)) throw std::runtime_error("Stream link lists (online.txt) come from the host only");
            if (id && IsSong(file) && file.size <= 100ull * 1024 * 1024) {
                // Shared music needs no prompt: skip what I have or deleted, take the rest up to a per-client cap.
                const bool have = Have(file.hash);
                if (have) relay[frame.peer].insert(file.hash);
                if (have || deleted.count(file.hash)) { MustControl(frame.peer, {{"op", "have"}, {"id", id}}); return; }
                auto& used = quota[frame.peer];
                if (used.songs < 300 && used.bytes + file.size <= 3ull * 1024 * 1024 * 1024 && wants.size() < 4 && !wants.count(key)) {
                    MustControl(frame.peer, {{"op", "permit"}, {"id", id}});
                    wants.emplace(key, Want{file, "", true});
                    ++used.songs; used.bytes += file.size;
                    return;
                }
            }
            if (!id || approvals.size() >= 32 || approvals.count(key)) throw std::runtime_error("Contribution queue full or duplicate");
            for (const auto& [other, offer] : approvals)
                if (PathKey(offer.view.file.path) == PathKey(file.path)) throw std::runtime_error("Contribution path already pending");
            auto previous = OldHash(Resolve(cfg, file.path));
            approvals.emplace(key, Offer{{id, frame.peer, file}, previous, Clock::now()});
            Note("Peer " + std::to_string(frame.peer) + " offered " + file.path + "; host approval required");
        } else if (op == "playing" && (active.host || frame.peer == 0)) {
            auto file = message.at("file").get<Entry>(); Validate(file, cfg.maxFileBytes);
            if (!IsRom(file) || file.size > playLimit) throw std::runtime_error("Only single ROM files up to 32 MiB are offered on play");
            if (active.host) { if (!id) throw std::runtime_error("Invalid ROM offer"); playingBy[frame.peer] = file.hash; }
            // Without Emulation enabled here there is no ROM folder to put it in: the player can still watch.
            if (!cfg.enableEmulation || Have(file.hash) || answered.count(file.hash)) return;
            for (const auto& offer : romOffers) if (offer.file.hash == file.hash) return;
            if (romOffers.size() >= 16) return;
            romOffers.push_back({frame.peer, file, local.count(PathKey(file.path)) != 0});
            if (active.host) offerIds[file.hash] = id;
            Note("A player is playing " + Utf8(Path(file.path).filename()) + "; open the Folder Sync menu to download it or just watch");
        } else if (op == "permit" && !active.host && frame.peer == 0) {
            auto it = offered.find(key);
            if (it == offered.end()) { // the host answered Download for the ROM I play
                auto rom = playOffers.find(id);
                if (rom == playOffers.end()) throw std::runtime_error("Unknown contribution approval");
                auto file = rom->second; playOffers.erase(rom);
                StartUpload(0, id, file);
                return;
            }
            auto file = it->second; offered.erase(it);
            StartUpload(0, id, file);
        } else if (op == "have" && !active.host && frame.peer == 0) {
            offered.erase(key); // the host has this song already, or does not want it
        } else if (op == "begin") {
            auto wanted = wants.find(key);
            if (wanted == wants.end()) throw std::runtime_error("Unrequested content transfer");
            auto file = message.at("file").get<Entry>();
            if (!Same(file, wanted->second.file) || downloads.count(key) || downloads.size() >= 4) throw std::runtime_error("Transfer metadata mismatch");
            auto stage = state / "staging" / (std::to_string(frame.peer) + "-" + std::to_string(id) + ".part");
            NoLinks(stage);
            if (fs::space(stage.parent_path()).available < file.size + 32ull * 1024 * 1024)
                throw std::runtime_error("Not enough disk space to stage this file");
            if (fs::exists(stage)) throw std::runtime_error("Staging file already exists");
            Download down{frame.peer, id, wanted->second, stage, std::ofstream(stage, std::ios::binary), 0, Clock::now()};
            if (!down.stream.is_open()) throw std::runtime_error("Cannot create staged content");
            downloads.emplace(key, std::move(down));
        } else if (op == "end") {
            auto it = downloads.find(key);
            if (it == downloads.end()) throw std::runtime_error("Transfer has no begin");
            auto& down = it->second;
            if (down.offset != down.want.file.size) throw std::runtime_error("Transfer ended early");
            down.stream.close();
            auto file = down.want.file;
            // Songs go by content and never replace a file; one that arrived from someone else meanwhile is dropped.
            const bool song = IsSong(file), duplicate = song && Have(file.hash);
            if (duplicate) fs::remove(down.path);
            else if (song) {
                file.path = FreeSong(file.path);
                Apply(cfg, state, file, down.path, "");
                received[PathKey(file.path)] = {file.path, file.hash, file.size, session, active.host ? "peer " + std::to_string(frame.peer) : "host"};
                SaveMusic();
            } else Apply(cfg, state, file, down.path, down.want.previous);
            if (song && active.host) relay[frame.peer].insert(file.hash);
            if (!duplicate) Note("Synced " + file.path + (IsCore(file) ? "; restart or rescan VEmu before using this core" : "; refresh custom assets if needed"));
            downloads.erase(it); wants.erase(key);
            RefreshLocal();
        } else if (op == "reject") {
            auto down = downloads.find(key);
            if (down != downloads.end()) {
                down->second.stream.close(); std::error_code ec; fs::remove(down->second.path, ec); downloads.erase(down);
            }
            offered.erase(key); wants.erase(key);
            uploads.erase(key);
            auto sending = catalogs.find(frame.peer);
            if (sending != catalogs.end() && sending->second.id == id) catalogs.erase(sending);
            Note("Peer rejected a contribution or content request");
        } else throw std::runtime_error("Unexpected content control message");
    }
    std::array<Clock::time_point, 4> peerCatalog{};
    std::array<std::optional<bool>, 4> hello{}; // a client's catalog request not answered yet (its Emulation setting)
    std::array<bool, 4> peerEmulation{};        // cores and ROMs were in the last catalog this client got
    void Process(const Frame& frame) {
        if (!active.running || frame.epoch != active.epoch || frame.peer < 0 || frame.peer >= 4
            || !frame.generation || frame.generation != active.peers[frame.peer]) return;
        if (!active.host && frame.peer != 0) return;
        if (frame.bytes.empty() || frame.bytes.size() > 33000) throw std::runtime_error("Invalid content packet size");
        if (frame.bytes[0] == 1) OnData(frame);
        else if (frame.bytes[0] == 0) OnControl(frame);
        else throw std::runtime_error("Unknown content packet version");
    }
    void Run() {
        while (true) {
            std::deque<Frame> messages;
            std::deque<std::function<void()>> actions;
            Link next;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait_for(lock, std::chrono::milliseconds(10), [this] { return quit || !inbound.empty() || !commands.empty(); });
                if (quit) break;
                next = link;
                messages.swap(inbound); incomingBytes = 0;
                actions.swap(commands);
            }
            try {
                if (next.epoch != active.epoch || next.running != active.running || next.host != active.host
                    || (!next.host && next.peers[0] != active.peers[0])) {
                    Clear(); active = next; peerCatalog = {}; hello = {}; relay = {}; quota = {}; sent.clear();
                    playingBy = {}; told = {}; romOffers.clear(); netplayNeeds.clear(); offerIds.clear(); answered.clear(); playOffers.clear();
                    if (active.running) { session = Stamp(); RefreshLocal(); if (!active.host) BeginSync(); }
                    else Note("Waiting for a Multivoid session");
                } else {
                    for (int peer = 0; peer < 4; ++peer) if (active.peers[peer] != next.peers[peer]) {
                        // Session queues carry generations; drop all state of the previous occupant.
                        for (auto it = uploads.begin(); it != uploads.end();) it = it->first.first == peer ? uploads.erase(it) : std::next(it);
                        for (auto it = wants.begin(); it != wants.end();) it = it->first.first == peer ? wants.erase(it) : std::next(it);
                        for (auto it = offered.begin(); it != offered.end();) it = it->first.first == peer ? offered.erase(it) : std::next(it);
                        for (auto it = approvals.begin(); it != approvals.end();) it = it->first.first == peer ? approvals.erase(it) : std::next(it);
                        for (auto it = downloads.begin(); it != downloads.end();) {
                            if (it->first.first != peer) { ++it; continue; }
                            it->second.stream.close(); std::error_code ec; fs::remove(it->second.path, ec); it = downloads.erase(it);
                        }
                        peerCatalog[peer] = {}; hello[peer].reset(); peerEmulation[peer] = false;
                        catalogs.erase(peer);
                        relay[peer].clear(); // a departed client's songs are no longer passed on
                        playingBy[peer].clear(); told[peer].clear();
                        std::erase_if(romOffers, [&](const RomOffer& offer) { return offer.peer == peer; });
                        std::erase_if(netplayNeeds, [&](const NetplayNeed& need) { return need.peer == peer; });
                    }
                    active = next;
                }
                for (auto& action : actions) try { action(); } catch (const std::exception& ex) { Note(ex.what()); }
                for (const auto& message : messages) {
                    try { Process(message); }
                    catch (const std::exception& ex) {
                        Note(std::string("Transfer refused: ") + ex.what());
                        // A rejected body invalidates this transfer, not another request on the same peer.
                        uint64_t failed = 0;
                        try {
                            if (message.bytes.size() >= 9 && message.bytes[0] == 1) std::memcpy(&failed, message.bytes.data() + 1, 8);
                            else if (!message.bytes.empty() && message.bytes[0] == 0)
                                failed = Json::parse(message.bytes.begin() + 1, message.bytes.end()).value("id", uint64_t{0});
                        } catch (const Json::exception&) { }
                        if (failed) {
                            if (!active.host && message.peer == 0 && failed == catalog) {
                                catalog = 0; assembling.clear(); awaitingCatalog = false;
                            }
                            auto key = Id{message.peer, failed};
                            auto down = downloads.find(key);
                            if (down != downloads.end()) {
                                down->second.stream.close(); std::error_code ec; fs::remove(down->second.path, ec); downloads.erase(down);
                            }
                            wants.erase(key);
                            Control(message.peer, {{"op", "reject"}, {"id", failed}});
                        }
                    }
                }
                // While a player joins, Multivoid's save stream can hold the host's answer back longer than this; the
                // late catalog is still taken when it comes (catalog-begin needs no open request).
                if (awaitingCatalog && Clock::now() - lastCatalog >= std::chrono::seconds(30)) {
                    catalog = 0; assembling.clear(); awaitingCatalog = false; lastCheck = Clock::now();
                    Note("Catalog timed out; use Sync to retry");
                }
                if (active.running && !active.host && active.peers[0] && automatic.empty() && wants.empty()
                    && Clock::now() - lastCheck >= std::chrono::seconds(cfg.interval)) BeginSync();
                if (!automatic.empty() && wants.empty() && !awaitingCatalog) { auto file = automatic.front(); automatic.pop_front(); Request(file); }
                OfferMusic(); OfferPlaying();
                ServeHellos(); PumpCatalogs(); PumpUploads();
                for (auto it = downloads.begin(); it != downloads.end();) {
                    if (Clock::now() - it->second.last < std::chrono::minutes(2)) { ++it; continue; }
                    it->second.stream.close(); std::error_code ec; fs::remove(it->second.path, ec); wants.erase(it->first); it = downloads.erase(it);
                    Note("Transfer timed out; use Sync to retry");
                }
                for (auto it = wants.begin(); it != wants.end();) {
                    if (downloads.count(it->first) || Clock::now() - it->second.requested < std::chrono::minutes(2)) { ++it; continue; }
                    it = wants.erase(it); Note("Content request timed out; use Sync to retry");
                }
                Publish();
            } catch (const std::exception& ex) { Note(ex.what()); Clear(); Publish(); }
        }
    }
    void Enqueue(std::function<void()> fn, bool sessionBound = true) {
        std::lock_guard<std::mutex> lock(mutex);
        if (commands.size() >= 64) return;
        commands.push_back([this, expected = link, sessionBound, fn = std::move(fn)] {
            if (sessionBound && expected != active) { Note("Session changed; repeat the requested action"); return; }
            fn();
        }); cv.notify_all();
    }
};
Runtime::Runtime(fs::path path, std::function<void(const std::string&)> notify)
    : p(std::make_unique<Impl>(std::move(path), std::move(notify))) {}
Runtime::~Runtime() = default;
void Runtime::UpdateLink(const Link& link) { std::lock_guard<std::mutex> lock(p->mutex); p->link = link; p->cv.notify_all(); }
bool Runtime::Receive(Frame frame) {
    std::lock_guard<std::mutex> lock(p->mutex);
    if (!p->link.running || frame.epoch != p->link.epoch || frame.peer < 0 || frame.peer >= 4
        || !frame.generation || frame.generation != p->link.peers[frame.peer] || (!p->link.host && frame.peer != 0)
        || frame.bytes.empty() || frame.bytes.size() > 33000 || p->inbound.size() >= 4096
        || p->incomingBytes + frame.bytes.size() > 16 * 1024 * 1024) return false;
    p->incomingBytes += frame.bytes.size(); p->inbound.push_back(std::move(frame)); p->cv.notify_all(); return true;
}
void Runtime::Drain(const std::function<bool(const Frame&)>& send, int budget) {
    std::lock_guard<std::mutex> lock(p->mutex);
    std::array<bool, 4> blocked{};
    for (auto it = p->outbound.begin(); budget > 0 && it != p->outbound.end();) {
        auto& frame = *it;
        bool current = frame.epoch == p->link.epoch && frame.generation == p->link.peers[frame.peer] && p->link.running;
        if (current) {
            if (blocked[frame.peer]) { ++it; continue; }
            if (!send(frame)) { blocked[frame.peer] = true; ++it; continue; }
            --budget;
        }
        p->outgoingBytes -= frame.bytes.size(); p->peerBytes[frame.peer] -= frame.bytes.size(); it = p->outbound.erase(it);
    }
}
View Runtime::Snapshot() { std::lock_guard<std::mutex> lock(p->mutex); return p->view; }
void Runtime::Configure(Settings value) {
    p->Enqueue([this, value] {
        if (!p->uploads.empty() || !p->downloads.empty() || !p->wants.empty() || !p->automatic.empty() || !p->catalogs.empty())
            throw std::runtime_error("Wait for transfers to finish before changing settings");
        ValidateSettings(value, p->state);
        Scan(value);
        p->Save("settings.json", value);
        p->cfg = value; p->Clear(); p->local.clear(); p->musicChanged = true; p->hashCache.clear(); p->lastCheck = {};
        p->Note("Settings saved");
        p->ResolvePlaying();
        if (p->active.running) p->BeginSync();
    }, false);
}
void Runtime::Sync() { p->Enqueue([this] { p->BeginSync(); }); }
void Runtime::RefreshContributions() { p->Enqueue([this] { p->RefreshLocal(); }); }
void Runtime::FetchRom(const std::string& path) {
    p->Enqueue([this, path] {
        auto found = p->remote.find(PathKey(path));
        if (p->active.host || found == p->remote.end() || !IsRom(found->second)) throw std::runtime_error("Choose a ROM from the host catalog");
        if (std::count_if(p->automatic.begin(), p->automatic.end(), IsRom) >= 1000) throw std::runtime_error("ROM download queue is full");
        for (const auto& queued : p->automatic) if (queued.path == found->second.path) return;
        p->automatic.push_back(found->second);
        p->Note("ROM queued for download");
    });
}
void Runtime::PlayingRom(const std::string& absolutePath) {
    p->Enqueue([this, absolutePath] { p->playingPath = absolutePath; p->ResolvePlaying(); }, false);
}
void Runtime::AnswerRom(const std::string& hash, bool download) {
    p->Enqueue([this, hash, download] {
        auto it = std::find_if(p->romOffers.begin(), p->romOffers.end(), [&](const RomOffer& offer) { return offer.file.hash == hash; });
        if (it == p->romOffers.end()) return;
        const auto offer = *it;
        if (download) {
            if (offer.conflict) throw std::runtime_error("A different file with this name is already here; rename yours, then ask again");
            if (p->active.host) {
                const auto id = p->offerIds[hash];
                if (!id || p->wants.size() >= 4) throw std::runtime_error("Wait for current transfers to finish, then try again");
                p->MustControl(offer.peer, {{"op", "permit"}, {"id", id}});
                p->wants.emplace(Impl::Id{offer.peer, id}, Impl::Want{offer.file, "", true});
            } else p->Request(offer.file);
        }
        p->answered.insert(hash);
        std::erase_if(p->romOffers, [&](const RomOffer& other) { return other.file.hash == hash; });
        p->Note((download ? "Downloading " : "Just watching: ") + Utf8(Path(offer.file.path).filename()));
    });
}
void Runtime::RequestNetplaySync(int peer, const std::string& kind, const std::string& pathHint, const std::string& hash, uint64_t size) {
    p->Enqueue([this, peer, kind, pathHint, hash, size] {
        if (!p->active.running || (kind != "core" && kind != "bios" && kind != "rom") || hash.size() != 64) return;
        p->RefreshLocal(); // verify current disk state so a recently deleted/changed file is never hidden by a stale cache
        for (auto& existing : p->netplayNeeds) {
            if (existing.kind == kind && existing.hash == hash) {
                existing.peer = peer;
                if (existing.path.empty() && !pathHint.empty()) existing.path = pathHint;
                if (!existing.size && size) existing.size = size;
                p->RefreshNetplayNeeds(false);
                return;
            }
        }
        if (p->netplayNeeds.size() >= 16) return;
        p->netplayNeeds.push_back({peer, kind, pathHint, hash, size});
        p->RefreshNetplayNeeds(false);
        const bool stillNeeded = std::any_of(p->netplayNeeds.begin(), p->netplayNeeds.end(), [&](const NetplayNeed& n) { return n.kind == kind && n.hash == hash; });
        if (stillNeeded) p->Note("True netplay needs an exact " + kind + " file" + (pathHint.empty() ? std::string() : " (" + pathHint + ")") + "; open F8 to sync it");
    }, false);
}
void Runtime::AnswerNetplaySync(const std::string& kind, const std::string& hash, bool sync) {
    p->Enqueue([this, kind, hash, sync] {
        auto it = std::find_if(p->netplayNeeds.begin(), p->netplayNeeds.end(), [&](const NetplayNeed& n) { return n.kind == kind && n.hash == hash; });
        if (it == p->netplayNeeds.end()) return;
        if (!sync) {
            const auto label = it->path.empty() ? it->kind : it->path;
            p->netplayNeeds.erase(it);
            p->Note("Skipped exact sync for " + label + " (staying on video)");
            return;
        }
        if (!p->cfg.enableEmulation) throw std::runtime_error("Enable Emulation in settings first");
        p->RefreshNetplayNeeds();
        it = std::find_if(p->netplayNeeds.begin(), p->netplayNeeds.end(), [&](const NetplayNeed& n) { return n.kind == kind && n.hash == hash; });
        if (it == p->netplayNeeds.end()) return;
        if (!it->available) throw std::runtime_error(it->detail.empty() ? "Exact file is not available from the host yet" : it->detail);
        if (!p->active.host) {
            const Entry* match = nullptr;
            if (kind == "rom") {
                for (const auto& [k, e] : p->remote) if (IsRom(e) && e.hash == hash && (!it->size || e.size == it->size)) { match = &e; break; }
            } else {
                auto found = p->remote.find(PathKey(it->path));
                if (found != p->remote.end() && found->second.hash == hash) match = &found->second;
            }
            if (!match) throw std::runtime_error("Exact file is no longer in the host catalog; click Sync now");
            const bool queued = std::any_of(p->automatic.begin(), p->automatic.end(), [&](const Entry& e) { return PathKey(e.path) == PathKey(match->path) && e.hash == match->hash; });
            if (!queued) p->automatic.push_back(*match);
            it->busy = true;
            p->Note("Syncing exact " + kind + " for true netplay: " + match->path);
        } else if (kind == "rom") {
            auto offer = std::find_if(p->romOffers.begin(), p->romOffers.end(), [&](const RomOffer& o) { return o.file.hash == hash; });
            if (offer == p->romOffers.end()) throw std::runtime_error("ROM offer is no longer available");
            const auto id = p->offerIds[hash];
            if (!id || p->wants.size() >= 4) throw std::runtime_error("Wait for current transfers to finish, then try again");
            const auto prev = OldHash(Resolve(p->cfg, offer->file.path));
            p->MustControl(offer->peer, {{"op", "permit"}, {"id", id}});
            p->wants.emplace(Impl::Id{offer->peer, id}, Impl::Want{offer->file, prev, true});
            p->answered.insert(hash);
            p->romOffers.erase(offer);
            it->busy = true;
            p->Note("Syncing exact ROM for true netplay: " + it->path);
        }
    });
}
void Runtime::ClearNetplayNeeds() {
    p->Enqueue([this] { p->netplayNeeds.clear(); }, false);
}
void Runtime::Push(const std::string& path) {
    p->Enqueue([this, path] {
        if (p->active.host || !p->active.peers[0]) throw std::runtime_error("Join a host before pushing contributions");
        p->RefreshLocal();
        auto found = p->local.find(PathKey(path));
        if (found == p->local.end() || p->offered.size() >= 32) throw std::runtime_error("File unavailable or contribution queue full");
        auto id = NewId();
        p->MustControl(0, {{"op", "offer"}, {"id", id}, {"file", found->second}});
        p->offered.emplace(Impl::Id{0, id}, found->second);
        p->Note("Contribution offered; waiting for host approval");
    });
}
void Runtime::Allow(const std::string& path, bool allow) {
    p->Enqueue([this, path, allow] {
        auto it = std::find_if(p->held.begin(), p->held.end(), [&](const Entry& e) { return e.path == path; });
        if (it == p->held.end()) return;
        const auto file = *it; p->held.erase(it);
        (allow ? p->allowed : p->skipped).insert(PathKey(file.path) + '|' + file.hash);
        if (allow) p->automatic.push_back(file);
        p->Note((allow ? "Allowed " : "Skipped ") + file.path);
    });
}
void Runtime::ShareMusic(const std::vector<std::string>& paths, bool share) {
    p->Enqueue([this, paths, share] {
        for (const auto& path : paths) {
            const auto key = PathKey(path);
            if (!share) p->shared.erase(key);
            else if (IsSongKey(key) && !p->received.count(key)) p->shared.insert(key);
        }
        p->Save("shared-music.json", p->shared); p->musicChanged = true;
    }, false);
}
void Runtime::DeleteMusic(const std::vector<std::string>& hashes) {
    p->Enqueue([this, hashes] {
        if (!p->customSeen) p->RefreshLocal(); // a baseline, so the removal below asks the game to reread its lists
        size_t removed = 0; bool busy = false;
        for (const auto& hash : hashes) {
            auto it = std::find_if(p->received.begin(), p->received.end(), [&](const auto& item) { return item.second.hash == hash; });
            if (it == p->received.end()) continue;
            const auto path = Resolve(p->cfg, it->second.file);
            // Only the bytes that arrived are deleted; a file changed since is kept and no longer tracked.
            if (fs::exists(path) && Hash(path) == hash) {
                std::error_code ec;
                if (!fs::remove(path, ec)) { busy = true; continue; } // in use: the radio may be playing it
                p->deleted[hash] = it->second; ++removed;
            }
            p->received.erase(it);
        }
        p->SaveMusic();
        p->Note("Deleted " + std::to_string(removed) + " received song(s)" + (busy ? "; some are in use, try again later" : ""));
        p->RefreshLocal();
    }, false);
}
void Runtime::RestoreMusic(const std::string& hash) {
    p->Enqueue([this, hash] {
        if (!p->deleted.erase(hash)) return;
        p->SaveMusic();
        p->Note("Song restored; it downloads again when a player shares it");
    }, false);
}
void Runtime::Decide(uint64_t id, int peer, bool approve) {
    p->Enqueue([this, id, peer, approve] {
        auto key = Impl::Id{peer, id}; auto found = p->approvals.find(key);
        if (!p->active.host || found == p->approvals.end()) throw std::runtime_error("Contribution no longer pending");
        const auto file = found->second.view.file;
        if (approve) {
            if (p->wants.size() >= 4) throw std::runtime_error("Wait for current approved uploads to finish before approving another");
            auto previous = OldHash(Resolve(p->cfg, file.path));
            if (previous != found->second.previous) throw std::runtime_error("Host file changed since the offer; reject and ask for a new offer");
            p->MustControl(peer, {{"op", "permit"}, {"id", id}});
            p->wants.emplace(key, Impl::Want{file, previous, true});
        } else p->MustControl(peer, {{"op", "reject"}, {"id", id}});
        p->approvals.erase(found);
        p->Note(approve ? "Contribution approved for verified transfer" : "Contribution rejected");
    });
}
}
