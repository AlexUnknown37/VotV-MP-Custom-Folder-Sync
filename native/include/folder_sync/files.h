#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include <map>
#include <nlohmann/json.hpp>

namespace folder_sync {
namespace fs = std::filesystem;
using Json = nlohmann::json;
struct Entry {
    std::string path, hash;
    uint64_t size = 0;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Entry, path, hash, size)
struct Settings {
    std::string custom, emulation;
    bool enableEmulation = false;
    int interval = 30;
    uint64_t maxFileBytes = 16ull * 1024 * 1024 * 1024;
    bool shareRomOnPlay = false; // offer the ROM my console is running to the other players
};
// WITH_DEFAULT: a settings.json from an older version lacks the newer fields
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Settings, custom, emulation, enableEmulation, interval, maxFileBytes, shareRomOnPlay)
bool IsRom(const Entry& e);
bool IsCore(const Entry& e);
bool IsSystem(const Entry& e);
// Top-level Custom/radio/*.mp3, the only files the game's radio plays. The key is PathKey(path).
bool IsSongKey(const std::string& key);
bool IsSong(const Entry& e);
std::string Utf8(const fs::path& path);
fs::path Path(const std::string& text);
std::string PathKey(const std::string& text);
void ValidateSettings(const Settings& settings, const fs::path& state = {});
void Validate(const Entry& e, uint64_t maxBytes);
void NoLinks(const fs::path& path);
std::string Hash(const fs::path& path);        // shared content: refuses a path that goes through a link
// A program file of this process (the game, Multivoid), only to tell its build. No link check: under Proton the
// Linux mount points (Z: itself, Z:/home) read as links, and the game and the mods live there.
std::string HashProgram(const fs::path& path);
fs::path Resolve(const Settings& settings, const std::string& logical);
struct CachedHash { uint64_t size; fs::file_time_type stamp; std::string hash; };
using HashCache = std::map<fs::path, CachedHash>;
std::vector<Entry> Scan(const Settings& settings, HashCache* cache = nullptr);
// Throws when the staged bytes are not the file type the name claims (magic bytes; online.txt must be http(s) links).
void CheckContent(const Entry& entry, const fs::path& staged);
// Big files and files outside the folders VotV reads wait for the user's OK instead of syncing silently.
bool Unusual(const Entry& entry);
void Apply(const Settings& settings, const fs::path& state, const Entry& entry,
           const fs::path& staged, const std::string& expectedOldHash);
Settings Defaults();
}
