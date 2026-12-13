#include "folder_sync/files.h"
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <fstream>
#include <set>
#include <algorithm>
#include <stdexcept>
#include <cctype>
#include <atomic>

namespace folder_sync {
namespace {
void Require(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
std::string Lower(std::string value) {
    for (auto& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}
bool Prefix(const std::string& value, const std::string& prefix) { return value.rfind(prefix, 0) == 0; }
bool Hex(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
void ValidatePath(const std::string& logical) {
    Require(!logical.empty() && logical.size() <= 220 && logical.find('\\') == std::string::npos, "Invalid content path");
    size_t start = 0;
    std::vector<std::string> parts;
    do {
        const size_t end = logical.find('/', start);
        auto part = logical.substr(start, end == std::string::npos ? end : end - start);
        Require(!part.empty() && part != "." && part != ".." && part.back() != '.' && part.back() != ' ', "Unsafe content path");
        Require(part.find_first_of("<>:\"|?*\\") == std::string::npos, "Invalid filename characters");
        for (unsigned char c : part) Require(c >= 32, "Control character in path");
        auto stem = Lower(part.substr(0, part.find('.')));
        Require(stem != "con" && stem != "prn" && stem != "aux" && stem != "nul" && stem != "clock$" && stem != "conin$" && stem != "conout$"
            && stem != "com¹" && stem != "com²" && stem != "com³" && stem != "lpt¹" && stem != "lpt²" && stem != "lpt³", "Windows device filename");
        Require(!(stem.size() == 4 && (Prefix(stem, "com") || Prefix(stem, "lpt")) && stem[3] >= '1' && stem[3] <= '9'), "Windows device filename");
        parts.push_back(part);
        if (end == std::string::npos) break;
        start = end + 1;
    } while (true);
    Require(parts.size() >= 2 && (parts[0] == "Custom" || parts[0] == "Cores" || parts[0] == "Roms" || parts[0] == "System"), "Unknown content root");
}
bool Allowed(const std::string& logical) {
    auto ext = Lower(Utf8(Path(logical).extension()));
    if (Prefix(logical, "Cores/"))
        return (logical.find('/', 6) == std::string::npos && Lower(logical).ends_with("_libretro.dll"))
            || (Prefix(logical, "Cores/info/") && ext == ".info");
    if (Prefix(logical, "System/")) {
        if (Lower(logical) == "system/required_bios.txt") return false;
        static const std::set<std::string> bios{
            ".rom", ".bin", ".pce", ".sms", ".gg", ".nes", ".sfc", ".smc", ".n64", ".z64", ".v64",
            ".gb", ".gbc", ".gba", ".nds", ".img", ".dat", ".pal", ".db", ".xml", ".json", ".yaml",
            ".tbl", ".zip", ".bios", ".sf2", ".col", ".ic1", ".a500", ".a600", ".a1200", ".a4000",
            ".cd32", ".cdtv", ".ext", ".lo", ".cpt", ".m4b", ".s01", ".x1t", ".v32", ".x1", ".min"
        };
        return bios.count(ext) != 0;
    }
    static const std::set<std::string> media{ ".png", ".jpg", ".jpeg", ".bmp", ".tga", ".gif", ".webp", ".wav", ".mp3", ".ogg", ".flac", ".mp4", ".webm", ".avi", ".mov", ".txt", ".json", ".obj", ".mtl" };
    static const std::set<std::string> roms{ ".nes", ".sfc", ".smc", ".gb", ".gbc", ".gba", ".sms", ".gg", ".md", ".gen", ".bin", ".cue", ".iso", ".chd", ".pce", ".n64", ".z64", ".v64", ".nds", ".rom", ".zip", ".7z", ".m3u" };
    return (Prefix(logical, "Roms/") ? roms : media).count(ext) != 0;
}
std::string CurrentHash(const fs::path& path) { return fs::exists(path) ? Hash(path) : ""; }
bool Has(const std::string& head, size_t at, std::string_view magic) { return head.compare(at, magic.size(), magic) == 0; }
// Text the game reads: no NULs; online.txt lines must be web links (a file: or \\server path would leak credentials).
void CheckText(const fs::path& staged, bool streamList) {
    std::ifstream input(staged, std::ios::binary);
    std::string line; size_t lines = 0;
    while (std::getline(input, line)) {
        Require(line.find('\0') == std::string::npos, "Text file contains binary data");
        if (!streamList) continue;
        Require(++lines <= 2000, "online.txt has too many lines");
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        const auto start = line.find_first_not_of(" \t\xEF\xBB\xBF");
        if (start == std::string::npos) continue;
        const auto link = Lower(line.substr(start));
        Require(link.size() <= 2048 && (Prefix(link, "http://") || Prefix(link, "https://"))
            && link.find_first_of(" \t\\") == std::string::npos, "online.txt lines must be http(s) links");
    }
}
}
void CheckContent(const Entry& e, const fs::path& staged) {
    std::string head(16, '\0');
    { std::ifstream input(staged, std::ios::binary); input.read(head.data(), head.size()); head.resize(static_cast<size_t>(input.gcount())); }
    const auto ext = Lower(Utf8(Path(e.path).extension()));
    if (IsCore(e)) { Require(ext != ".dll" || Has(head, 0, "MZ"), "Core is not a Windows DLL"); if (ext == ".info") CheckText(staged, false); return; }
    // Nothing but a core may be a Windows program, whatever its name says.
    Require(!Has(head, 0, "MZ"), "File is a Windows program, not content");
    if (IsRom(e) || IsSystem(e)) {
        if (ext == ".zip") Require(Has(head, 0, "PK"), "ZIP header missing");
        if (ext == ".7z") Require(Has(head, 0, "7z\xBC\xAF\x27\x1C"), "7z header missing");
        return;
    }
    bool ok = true;
    if (ext == ".png") ok = Has(head, 0, "\x89PNG");
    else if (ext == ".jpg" || ext == ".jpeg") ok = Has(head, 0, "\xFF\xD8\xFF");
    else if (ext == ".bmp") ok = Has(head, 0, "BM");
    else if (ext == ".gif") ok = Has(head, 0, "GIF8");
    else if (ext == ".webp") ok = Has(head, 0, "RIFF") && Has(head, 8, "WEBP");
    else if (ext == ".wav") ok = Has(head, 0, "RIFF") && Has(head, 8, "WAVE");
    else if (ext == ".avi") ok = Has(head, 0, "RIFF") && Has(head, 8, "AVI ");
    else if (ext == ".ogg") ok = Has(head, 0, "OggS");
    else if (ext == ".flac") ok = Has(head, 0, "fLaC");
    else if (ext == ".webm") ok = Has(head, 0, "\x1A\x45\xDF\xA3");
    else if (ext == ".mp3") ok = Has(head, 0, "ID3") || (head.size() >= 2 && static_cast<unsigned char>(head[0]) == 0xFF && (static_cast<unsigned char>(head[1]) & 0xE0) == 0xE0);
    else if (ext == ".mp4" || ext == ".mov") {
        ok = false;
        for (auto box : {"ftyp", "moov", "mdat", "wide", "free", "skip", "pnot"}) ok |= Has(head, 4, box);
    } else if (ext == ".tga") ok = head.size() >= 3 && static_cast<unsigned char>(head[1]) <= 1 && std::string_view("\x01\x02\x03\x09\x0A\x0B", 6).find(head[2]) != std::string_view::npos;
    else if (ext == ".txt" || ext == ".json" || ext == ".obj" || ext == ".mtl") CheckText(staged, Lower(Utf8(Path(e.path).filename())) == "online.txt");
    Require(ok, "File content does not match its type");
}
bool Unusual(const Entry& e) {
    if (e.size > 100ull * 1024 * 1024) return true;
    if (!Prefix(e.path, "Custom/")) return false; // cores and ROMs have their own opt-in
    static const std::set<std::string> folders{ "flags", "icons", "meshes", "paintings", "pcvid", "posters", "radio", "rec", "rugs", "stickers", "tv" };
    const auto slash = e.path.find('/', 7);
    return slash == std::string::npos || !folders.count(Lower(e.path.substr(7, slash - 7)));
}
bool IsRom(const Entry& e) { return Prefix(e.path, "Roms/"); }
bool IsCore(const Entry& e) { return Prefix(e.path, "Cores/"); }
bool IsSystem(const Entry& e) { return Prefix(e.path, "System/"); }
bool IsSongKey(const std::string& key) {
    return Prefix(key, "custom/radio/") && key.find('/', 13) == std::string::npos && key.ends_with(".mp3");
}
bool IsSong(const Entry& e) { return IsSongKey(PathKey(e.path)); }
std::string Utf8(const fs::path& path) { auto s = path.u8string(); return {s.begin(), s.end()}; }
fs::path Path(const std::string& value) { return fs::path(std::u8string(value.begin(), value.end())); }
std::string PathKey(const std::string& text) {
    auto wide = Path(text).wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return Utf8(fs::path(wide));
}
void ValidateSettings(const Settings& settings, const fs::path& state) {
    Require(settings.interval >= 10 && settings.interval <= 3600, "Check interval must be 10–3600 seconds");
    Require(settings.maxFileBytes > 0 && settings.maxFileBytes <= 1024ull * 1024 * 1024 * 1024, "File limit must be at most 1 TiB");
    std::vector<fs::path> roots{Path(settings.custom)};
    if (settings.enableEmulation) roots.push_back(Path(settings.emulation));
    if (!state.empty()) roots.push_back(state);
    std::vector<std::string> keys;
    for (const auto& root : roots) {
        Require(root.is_absolute() && root.lexically_normal().has_relative_path(), "Choose an absolute content folder, not an entire drive");
        auto native = root.native();
        std::replace(native.begin(), native.end(), L'/', L'\\');
        Require(!native.starts_with(L"\\\\?\\") && !native.starts_with(L"\\\\.\\"), "Content folders cannot use Windows device paths");
        NoLinks(root);
        auto key = PathKey(Utf8(root.lexically_normal()));
        std::replace(key.begin(), key.end(), '/', '\\');
        while (!key.empty() && key.back() == '\\') key.pop_back();
        for (const auto& other : keys)
            Require(key != other && !Prefix(key, other + "\\") && !Prefix(other, key + "\\"),
                "Custom, VEmu and Folder Sync data folders must not overlap");
        keys.push_back(std::move(key));
    }
}
void Validate(const Entry& e, uint64_t maxBytes) {
    ValidatePath(e.path);
    Require(Allowed(e.path), "File type is not shared");
    Require(e.size <= maxBytes && Hex(e.hash), "Invalid size or SHA-256");
}
void NoLinks(const fs::path& input) {
    auto path = fs::absolute(input).lexically_normal();
    while (!path.empty()) {
        auto attrs = GetFileAttributesW(path.c_str());
        Require(attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_REPARSE_POINT), "Junctions and symlinks are not shared");
        auto parent = path.parent_path();
        if (parent == path) break;
        path = parent;
    }
}
std::string Hash(const fs::path& path) {
    NoLinks(path);
    return HashProgram(path);
}
std::string HashProgram(const fs::path& path) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    Require(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0, "Cannot initialize SHA-256");
    try {
        Require(BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0, "Cannot create SHA-256");
        std::ifstream input(path, std::ios::binary);
        Require(input.is_open(), "Cannot open file for hashing");
        std::array<char, 65536> buffer{};
        while (input.read(buffer.data(), buffer.size()) || input.gcount())
            Require(BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(input.gcount()), 0) >= 0, "Cannot hash file");
        Require(input.eof(), "Cannot read file");
        std::array<unsigned char, 32> digest{};
        Require(BCryptFinishHash(hash, digest.data(), 32, 0) >= 0, "Cannot finish SHA-256");
        BCryptDestroyHash(hash); hash = nullptr;
        BCryptCloseAlgorithmProvider(algorithm, 0); algorithm = nullptr;
        static constexpr char hex[] = "0123456789abcdef";
        std::string result;
        for (auto b : digest) { result += hex[b >> 4]; result += hex[b & 15]; }
        return result;
    } catch (...) {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        throw;
    }
}
fs::path Resolve(const Settings& settings, const std::string& logical) {
    ValidatePath(logical);
    const auto slash = logical.find('/');
    fs::path root;
    if (Prefix(logical, "Custom/")) root = Path(settings.custom);
    else {
        Require(settings.enableEmulation, "Emulation sharing is disabled");
        root = Path(settings.emulation) / (Prefix(logical, "Cores/") ? "cores" : Prefix(logical, "System/") ? "system" : "roms");
    }
    Require(root.is_absolute(), "Content folder must be an absolute path");
    NoLinks(root);
    auto resolved = (root / Path(logical.substr(slash + 1))).lexically_normal();
    NoLinks(resolved);
    return resolved;
}
std::vector<Entry> Scan(const Settings& settings, HashCache* cache) {
    ValidateSettings(settings);
    std::vector<std::pair<std::string, fs::path>> roots{{"Custom", Path(settings.custom)}};
    if (settings.enableEmulation) {
        roots.emplace_back("Cores", Path(settings.emulation) / "cores");
        roots.emplace_back("Roms", Path(settings.emulation) / "roms");
        roots.emplace_back("System", Path(settings.emulation) / "system");
    }
    std::vector<Entry> result;
    HashCache refreshed;
    std::set<std::string> seen;
    uint64_t total = 0;
    for (const auto& [prefix, root] : roots) {
        Require(root.is_absolute() && root.has_relative_path(), "Choose a content folder, not an entire drive");
        NoLinks(root);
        if (!fs::is_directory(root)) {
            Require(prefix != "Custom", "Custom assets folder does not exist");
            continue;
        }
        for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
            if ((GetFileAttributesW(it->path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0) { it.disable_recursion_pending(); continue; }
            if (!it->is_regular_file()) continue;
            auto logical = prefix + "/" + Utf8(it->path().lexically_relative(root));
            std::replace(logical.begin(), logical.end(), '\\', '/');
            if (!Allowed(logical)) continue;
            auto size = it->file_size();
            Require(size <= settings.maxFileBytes, "File exceeds the configured size limit");
            auto stamp = it->last_write_time();
            auto hit = cache ? cache->find(it->path()) : HashCache::iterator{};
            std::string hash = cache && hit != cache->end() && hit->second.size == size && hit->second.stamp == stamp
                ? hit->second.hash : Hash(it->path());
            Entry entry{logical, hash, size};
            Validate(entry, settings.maxFileBytes);
            Require(it->file_size() == size && it->last_write_time() == stamp, "File changed during scan; retry");
            Require(seen.insert(PathKey(logical)).second, "Case-colliding paths");
            total += size;
            Require(result.size() < 10000 && total <= 1024ull * 1024 * 1024 * 1024, "Content exceeds 10,000 files / 1 TiB");
            if (cache) refreshed[it->path()] = {size, stamp, hash};
            result.push_back(std::move(entry));
        }
    }
    std::sort(result.begin(), result.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    if (cache) cache->swap(refreshed);
    return result;
}
void Apply(const Settings& settings, const fs::path& state, const Entry& e,
           const fs::path& staged, const std::string& expected) {
    ValidateSettings(settings, state);
    Validate(e, settings.maxFileBytes);
    Require(fs::file_size(staged) == e.size && Hash(staged) == e.hash, "Transfer hash or length mismatch");
    CheckContent(e, staged);
    auto destination = Resolve(settings, e.path);
    auto previous = CurrentHash(destination);
    Require(previous == expected, "Local file changed; compare again before replacing it");
    fs::create_directories(destination.parent_path());
    NoLinks(destination);
    const auto oldBytes = previous.empty() ? uint64_t{0} : fs::file_size(destination);
    Require(fs::space(state).available >= oldBytes + 32ull * 1024 * 1024, "Not enough space for an original-file backup");
    const bool sameDrive = destination.root_name() == state.root_name();
    Require(fs::space(destination.parent_path()).available >= e.size + (sameDrive ? oldBytes : 0) + 32ull * 1024 * 1024,
        "Not enough disk space for a safe replacement");
    if (!previous.empty()) {
        static std::atomic<uint64_t> backupSerial{0};
        auto backupDir = state / "backups" / (std::to_string(GetTickCount64()) + "-" + std::to_string(++backupSerial) + "-" + e.hash.substr(0, 12));
        fs::create_directories(backupDir); NoLinks(backupDir);
        auto backup = backupDir / "original";
        fs::copy_file(destination, backup);
        {
            std::ofstream meta(backupDir / "restore.json");
            meta << Json{{"originalPath", Utf8(destination)}, {"sha256", previous}}.dump(2);
            meta.close();
            Require(!meta.fail(), "Cannot save backup restore information");
        }
        Require(Hash(backup) == previous && CurrentHash(destination) == previous, "Backup verification failed");
    }
    auto temp = destination.parent_path() / (L".votvsync-" + std::to_wstring(GetTickCount64()) + L".tmp");
    try {
        fs::copy_file(staged, temp);
        Require(Hash(temp) == e.hash && CurrentHash(destination) == previous, "File changed while preparing replacement");
        NoLinks(destination);
        const BOOL moved = previous.empty()
            ? MoveFileExW(temp.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)
            : ReplaceFileW(destination.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr);
        Require(moved != FALSE, IsCore(e) ? "Core is in use; stop emulation and retry, or restart the game" : "Cannot replace content file");
        fs::remove(staged);
    } catch (...) { if (fs::exists(temp)) fs::remove(temp); throw; }
}
Settings Defaults() {
    wchar_t local[32768]{};
    auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    Require(n > 0 && n < 32768, "LOCALAPPDATA is unavailable");
    Settings result;
    result.custom = Utf8(fs::path(local) / "VotV" / "Assets");
    result.emulation = Utf8(fs::path(local) / "VEmu");
    // VEmu supports an install-specific data-root override. The overlay can still change it.
    wchar_t mods[32768]{};
    if (GetEnvironmentVariableW(L"SHIMLOADER_MOD_DIR", mods, 32768) > 0) {
        auto dlls = fs::path(mods) / "Moddy-VEmu" / "dlls";
        wchar_t configured[32768]{}, expanded[32768]{};
        GetPrivateProfileStringW(L"Paths", L"user_data_dir", L"", configured, 32768, (dlls / "settings.ini").c_str());
        if (configured[0]) {
            auto length = ExpandEnvironmentStringsW(configured, expanded, 32768);
            if (length > 0 && length <= 32768) {
                fs::path path(expanded);
                result.emulation = Utf8(path.is_absolute() ? path : fs::absolute(dlls / path));
            }
        }
    }
    return result;
}
}
