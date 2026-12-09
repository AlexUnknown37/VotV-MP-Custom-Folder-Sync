#pragma once
#include "folder_sync/files.h"
#include <array>
#include <deque>
#include <mutex>
#include <memory>
#include <functional>

namespace folder_sync {
struct Link {
    uint64_t epoch = 0;
    bool running = false, host = false;
    std::array<uint32_t, 4> peers{};
    bool operator==(const Link&) const = default;
};
struct Frame {
    int peer = 0;
    uint32_t generation = 0;
    uint64_t epoch = 0;
    std::vector<uint8_t> bytes;
};
struct Pending { uint64_t id; int peer; Entry file; };
struct Song { Entry file; bool shared = false; };
// A song that came from another player: where it landed, and which session and player it came from.
struct Received { std::string file, hash; uint64_t size = 0; std::string session, from; };
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Received, file, hash, size, session, from)
// A ROM another player is playing that I do not have. conflict: a different file of that name is here (never replaced).
struct RomOffer { int peer = 0; Entry file; bool conflict = false; };
struct Transfer { std::string path; uint64_t done = 0, size = 0; bool upload = false; };
struct View {
    Settings settings;
    bool running = false, host = false, busy = false;
    std::vector<Transfer> transfers;          // files moving now, with bytes done
    size_t queuedFiles = 0; uint64_t queuedBytes = 0; // waiting behind them
    std::string status = "Waiting for a Multivoid session";
    std::vector<Entry> roms, contributions;
    std::vector<Pending> approvals;
    std::vector<Entry> held;                  // large/unusual host files waiting for Allow or Skip
    std::vector<std::string> activity;
    std::vector<Song> music;                  // my own radio songs and whether I share them
    std::vector<Received> received, deleted;  // songs from other players; deleted ones are not fetched again
    std::vector<RomOffer> romOffers;          // waiting for Download or Just watch
};
class Runtime {
public:
    explicit Runtime(fs::path stateDirectory, std::function<void(const std::string&)> onStatus = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    void UpdateLink(const Link& link);
    bool Receive(Frame frame);
    // Called on the game's network pump; a false send leaves the frame for the next pass.
    void Drain(const std::function<bool(const Frame&)>& send, int budget = 4);
    View Snapshot();
    void Configure(Settings settings);
    void Sync();
    void RefreshContributions();
    void Push(const std::string& path);
    void FetchRom(const std::string& path);
    void Decide(uint64_t id, int peer, bool approve);
    void Allow(const std::string& path, bool allow); // answer for a held file
    // Shared music. All three also work outside a session.
    void ShareMusic(const std::vector<std::string>& paths, bool share);
    void DeleteMusic(const std::vector<std::string>& hashes); // received songs only
    void RestoreMusic(const std::string& hash);               // let a deleted song download again
    // The ROM file my console runs now (absolute path, empty when none). Offered to the others when the setting is on.
    void PlayingRom(const std::string& absolutePath);
    void AnswerRom(const std::string& hash, bool download);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
