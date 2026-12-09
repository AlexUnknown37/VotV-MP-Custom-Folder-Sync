// Bridge between the BuildSync Lua mod and the network adapter: two append-only JSONL files.
// build-out.jsonl is written by Lua and read here; build-in.jsonl is written here and read by Lua.
#include "addon.h"
#include "folder_sync/build_wire.h"
#include <fstream>
#include <mutex>

namespace folder_sync::addon::build {
namespace {
std::string role;
std::streamoff outOffset = 0;
std::map<std::string, int> known;          // host: Key -> class index, from its own Lua
std::map<std::string, std::string> latest; // host: Key -> last upsert line, replayed to joiners
fs::path File(const char* name) { return StateDirectory() / name; }
}

void Start() {
    fs::create_directories(StateDirectory());
    std::ofstream(File("build-in.jsonl"), std::ios::trunc);
    std::ofstream(File("build-out.jsonl"), std::ios::trunc);
    outOffset = 0;
}

void ToLua(const std::string& line) {
    static std::mutex mutex; // called from the network thread and the sync worker
    std::lock_guard lock(mutex);
    std::ofstream(File("build-in.jsonl"), std::ios::app | std::ios::binary) << line << '\n';
}

void SetRole(const std::string& next) {
    if (role == next) return;
    if (role == "host") { known.clear(); latest.clear(); }
    role = next;
    ToLua(nlohmann::json{{"t", "role"}, {"r", role}}.dump());
    Log("Building sync role: " + role);
}

std::vector<std::string> TakeLua() {
    std::vector<std::string> lines;
    std::ifstream input(File("build-out.jsonl"), std::ios::binary);
    if (!input) return lines;
    input.seekg(0, std::ios::end);
    const auto size = static_cast<std::streamoff>(input.tellg());
    if (size < outOffset) outOffset = 0; // truncated by a restart
    input.seekg(outOffset);
    std::string line;
    while (std::getline(input, line)) {
        if (input.eof()) break; // no trailing newline yet: Lua is mid-write; read it next pass
        outOffset += static_cast<std::streamoff>(line.size()) + 1;
        if (!line.empty() && line.size() <= 32000) lines.push_back(line);
    }
    return lines;
}

void Track(const std::string& line) {
    auto message = nlohmann::json::parse(line, nullptr, false);
    if (!message.is_object() || !build_wire::ValidKey(message["k"])) return;
    const auto key = message["k"].get<std::string>();
    // A removed Key stays known as class -1 so a late client intent cannot bring the wall back.
    if (message["t"] == "rm") { known[key] = -1; latest.erase(key); return; }
    if (message["t"] != "up" || !message["c"].is_number_integer()) return;
    known[key] = message["c"].get<int>();
    latest[key] = line;
}

const std::map<std::string, int>& Known() { return known; }

// An accepted new frame owns its Key at once, so a repeated intent cannot spawn it twice
// before the host's Lua reports the spawned actor.
void Reserve(const std::string& key, int cls) { known.try_emplace(key, cls); }

std::vector<std::string> Snapshot() {
    std::vector<std::string> lines{R"({"t":"snap"})"};
    for (const auto& [_, line] : latest) lines.push_back(line);
    lines.push_back(R"({"t":"snapEnd"})");
    return lines;
}
}
