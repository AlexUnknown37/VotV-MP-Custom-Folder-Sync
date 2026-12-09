#pragma once
// Building sync: JSON lines exchanged with the BuildSync Lua mod and carried in Kind::Build envelopes.
// The host trusts its own Lua; everything a client sends passes SanitizeIntent first.
#include <nlohmann/json.hpp>
#include <cctype>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace folder_sync::build_wire {
// Index order is the wire contract with the Lua mod's CLASSES table.
inline constexpr const char* classes[] = {"customWall_unfinished_C", "customWall_C", "customWall_wetConcrete_C", "customWall_rad_C",
    "poster_c", "rug_c"};
inline constexpr int frameClass = 0;
inline constexpr int firstDecor = 4; // posters stuck on walls and rugs laid on floors: Multivoid does not sync them
inline constexpr int lastClass = 5;
inline constexpr size_t maxWalls = 5000;

inline bool ValidKey(const nlohmann::json& key) {
    if (!key.is_string()) return false;
    const auto& text = key.get_ref<const std::string&>();
    if (text.empty() || text.size() > 64) return false;
    for (char c : text) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-')) return false;
    return true;
}
inline bool Number(const nlohmann::json& value, double low, double high) {
    if (!value.is_number()) return false;
    double v = value.get<double>();
    return std::isfinite(v) && v >= low && v <= high;
}
inline bool Integer(const nlohmann::json& value, int low, int high) {
    return value.is_number_integer() && value.get<int64_t>() >= low && value.get<int64_t>() <= high;
}
inline bool WallType(const nlohmann::json& value) {
    if (!value.is_string() || value.get_ref<const std::string&>().size() > 64) return false;
    for (char c : value.get_ref<const std::string&>()) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ' ')) return false;
    return true;
}

// A custom file name as the game stores it (looked up in the game's own lists, never opened as a path).
inline bool FileName(const nlohmann::json& value) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    if (text.empty() || text.size() > 128) return false;
    for (unsigned char c : text) if (c < 0x20 || std::string_view("/\\:*?\"<>|").find(static_cast<char>(c)) != std::string_view::npos) return false;
    return true;
}

// A stream link from online.txt: http(s) only, no spaces or control characters. The host's Lua opens a link only
// when it is byte-equal to an entry in the host's own list, so this only bounds what reaches it.
inline bool StreamUrl(const nlohmann::json& value) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    if (text.size() > 2048 || !(text.rfind("http://", 0) == 0 || text.rfind("https://", 0) == 0)) return false;
    for (unsigned char c : text) if (c <= 0x20 || c == 0x7f) return false;
    return true;
}

// A client's media request ({"t":"media"}: another file, play/pause or a seek on a TV channel or an internet radio)
// or flag picture ({"t":"flag"}). Rebuilt from checked values only; anything else is refused.
inline std::optional<std::string> SanitizeClientLine(std::string_view line) {
    auto in = nlohmann::json::parse(line, nullptr, false);
    if (!in.is_object()) return {};
    if (in["t"] == "flag") {
        if (!ValidKey(in["k"]) || !FileName(in["file"])) return {};
        return nlohmann::json{{"t", "flag"}, {"k", in["k"]}, {"file", in["file"]}}.dump();
    }
    if (in["t"] != "media" || !in["p"].is_boolean()) return {};
    const bool url = in.contains("u") && in["u"] == true;
    if (url ? !StreamUrl(in["id"]) : !FileName(in["id"])) return {};
    nlohmann::json out{{"t", "media"}, {"id", in["id"]}, {"p", in["p"]}};
    if (url) out["u"] = true;
    if (in.contains("ch")) { // a TV channel, with the Keys of the client's TVs on it
        if (!Integer(in["ch"], 0, 15) || !in["ks"].is_array() || in["ks"].empty() || in["ks"].size() > 8) return {};
        for (const auto& key : in["ks"]) if (!ValidKey(key)) return {};
        out["ch"] = in["ch"]; out["ks"] = in["ks"]; out["d"] = "c" + std::to_string(in["ch"].get<int>());
    } else { // an internet radio, by its Key
        if (!ValidKey(in["k"])) return {};
        out["k"] = in["k"]; out["d"] = "r" + in["k"].get<std::string>();
    }
    if (in.contains("f")) { if (!Number(in["f"], 0, 1)) return {}; out["f"] = in["f"]; }
    if (in.contains("at")) { if (!Number(in["at"], 0, 1e9)) return {}; out["at"] = in["at"]; } // when f was read, host clock
    return out.dump();
}

// Returns the line the host's Lua may apply, rebuilt from checked values only, or nothing.
// known maps each wall Key the host has to its class index. A client may create only a new
// frame (the wall builder's first step); on an existing wall it may report only bricks and health.
// Decor (wall posters, floor rugs) a client may place and take down; the host still checks every field.
inline std::optional<std::string> SanitizeIntent(std::string_view line, const std::map<std::string, int>& known) {
    auto in = nlohmann::json::parse(line, nullptr, false);
    if (!in.is_object() || in["t"] != "up" || !ValidKey(in["k"]) || !Integer(in["c"], 0, lastClass)) return {};
    const auto key = in["k"].get<std::string>();
    const int cls = in["c"].get<int>();
    const auto& fields = in.contains("f") && in["f"].is_object() ? in["f"] : nlohmann::json::object();
    nlohmann::json out{{"t", "up"}, {"k", key}, {"c", cls}, {"f", nlohmann::json::object()}};
    auto existing = known.find(key);
    if (existing != known.end()) {
        if (existing->second != cls) return {};
        if (cls >= firstDecor) {
            if (fields.contains("removed") && fields["removed"] == true) { out["f"]["removed"] = true; return out.dump(); }
            return {};
        }
        if (fields.contains("bricks") && Integer(fields["bricks"], 0, 100000)) out["f"]["bricks"] = fields["bricks"];
        if (fields.contains("health") && Number(fields["health"], 0, 1e7)) out["f"]["health"] = fields["health"];
        if (out["f"].empty()) return {};
        return out.dump();
    }
    size_t live = 0; // removed Keys stay in known as class -1 and do not count
    for (const auto& [_, c] : known) live += c >= 0;
    if ((cls != frameClass && cls < firstDecor) || live >= maxWalls) return {};
    const auto& x = in["x"];
    if (!x.is_array() || x.size() != 10) return {};
    for (int i = 0; i < 3; ++i) if (!Number(x[i], -1e7, 1e7)) return {};
    for (int i = 3; i < 7; ++i) if (!Number(x[i], -1.01, 1.01)) return {};
    for (int i = 7; i < 10; ++i) if (!Number(x[i], 0.01, 50)) return {};
    double norm = 0;
    for (int i = 3; i < 7; ++i) norm += x[i].get<double>() * x[i].get<double>();
    if (norm < 0.9 || norm > 1.1) return {}; // the rotation must be a unit quaternion
    out["x"] = x;
    if (cls >= firstDecor) {
        if (!fields.contains("Filename") || !FileName(fields["Filename"])) return {};
        out["f"]["Filename"] = fields["Filename"];
        if (fields.contains("Custom") && fields["Custom"].is_boolean()) out["f"]["Custom"] = fields["Custom"];
        for (const char* name : {"Type", "Index", "skin"}) if (fields.contains(name) && Integer(fields[name], -1, 10000)) out["f"][name] = fields[name];
        for (const char* name : {"Size X", "Size Y", "Size", "Height", "lift"}) if (fields.contains(name) && Number(fields[name], -10000, 10000)) out["f"][name] = fields[name];
        return out.dump();
    }
    if (fields.contains("Shape") && Integer(fields["Shape"], 0, 255)) out["f"]["Shape"] = fields["Shape"];
    if (fields.contains("Material") && Integer(fields["Material"], 0, 255)) out["f"]["Material"] = fields["Material"];
    if (fields.contains("wallType") && WallType(fields["wallType"])) out["f"]["wallType"] = fields["wallType"];
    if (fields.contains("bricks") && Integer(fields["bricks"], 0, 100000)) out["f"]["bricks"] = fields["bricks"];
    return out.dump();
}
}
