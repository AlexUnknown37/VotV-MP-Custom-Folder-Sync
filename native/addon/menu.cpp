#include "addon.h"
#include "imgui.h"
#include <windows.h>
#include <set>
#include <map>
#include <cstring>
#include <cctype>
#include <algorithm>
namespace folder_sync::addon {
namespace {
const char* Name(const std::string& path) { return path.c_str() + (path.rfind('/') + 1); } // no '/': npos + 1 == 0
bool Matches(const char* text, const char* filter) { // ASCII case-insensitive
    auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
    const auto end = text + strlen(text);
    return !filter[0] || std::search(text, end, filter, filter + strlen(filter), same) != end;
}
}
// A line shown while the F8 menu is closed, or empty. Asked every frame, so the snapshot is refreshed twice a second.
std::string Notice() {
    static std::string text;
    static ULONGLONG next = 0;
    if (GetTickCount64() >= next) {
        next = GetTickCount64() + 500;
        const auto view = Service().Snapshot();
        text = !view.netplayNeeds.empty()
            ? "True netplay needs exact file(s) to stay in sync. Press " + keys::Name(keys::menu.load()) + " to sync them."
            : view.romOffers.empty() ? emu::Notice()
            : "A player is playing " + std::string(Name(view.romOffers.front().file.path)) + ". Press " + keys::Name(keys::menu.load()) + " to download it or just watch.";
    }
    return text;
}
void Menu() {
    auto* service = &Service();
    ImGui::TextWrapped("%s", AdapterStatus().c_str());
    auto view = service->Snapshot();
    ImGui::TextWrapped("%s", view.status.c_str());
    ImGui::SeparatorText("Custom folder sync");
    ImGui::TextWrapped("Custom sync starts when you join through Multivoid. File work runs in the background.");
    static char custom[1024]{}, emulation[1024]{};
    static bool edit = false, emulationEnabled = false, shareRomOnPlay = false;
    static int interval = 30;
    if (!edit) {
        strncpy_s(custom, view.settings.custom.c_str(), _TRUNCATE);
        strncpy_s(emulation, view.settings.emulation.c_str(), _TRUNCATE);
        emulationEnabled = view.settings.enableEmulation; interval = view.settings.interval;
        shareRomOnPlay = view.settings.shareRomOnPlay;
    }
    edit |= ImGui::InputText("Custom assets", custom, sizeof(custom));
    edit |= ImGui::Checkbox("Enable Emulation (sync core DLLs; choose ROMs)", &emulationEnabled);
    if (emulationEnabled) {
        edit |= ImGui::InputText("VEmu user data", emulation, sizeof(emulation));
        ImGui::TextWrapped("ROM folder: %s\\roms", emulation);
        ImGui::TextWrapped("Core folder: %s\\cores", emulation);
        ImGui::TextWrapped("BIOS/system folder: %s\\system (synced only when you confirm)", emulation);
        ImGui::TextWrapped("Cores are executable emulator plugins from this host. Enable this only for a host whose cores you accept.");
        edit |= ImGui::Checkbox("Offer the ROM I am playing to the other players (they choose Download or Just watch)", &shareRomOnPlay);
        if (!emu::Connected()) ImGui::TextDisabled("Install VEmu MP Video Streaming or VotV True Netplay to watch and play VEmu consoles together.");
    }
    edit |= ImGui::InputInt("Check interval (seconds)", &interval);
    ImGui::BeginDisabled(view.busy);
    if (ImGui::Button("Save settings")) {
        auto settings = view.settings; settings.custom = custom; settings.emulation = emulation;
        settings.enableEmulation = emulationEnabled; settings.interval = interval; settings.shareRomOnPlay = shareRomOnPlay;
        service->Configure(settings); edit = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Sync now")) service->Sync();
    ImGui::EndDisabled();
    keys::Draw();
    if (view.busy) {
        auto mib = [](uint64_t bytes) { return static_cast<double>(bytes) / 1048576.0; };
        if (view.transfers.empty() && !view.queuedFiles) ImGui::TextUnformatted("Checking the host's files...");
        for (const auto& t : view.transfers) {
            const float part = t.size ? static_cast<float>(static_cast<double>(t.done) / static_cast<double>(t.size)) : 0.0f;
            char label[64];
            snprintf(label, sizeof(label), "%.0f%%  %.1f / %.1f MiB", part * 100.0f, mib(t.done), mib(t.size));
            ImGui::TextWrapped("%s %s", t.upload ? "Sending" : "Receiving", t.path.c_str());
            ImGui::ProgressBar(part, ImVec2(-1, 0), label);
        }
        if (view.queuedFiles) ImGui::Text("%zu more file(s) queued, %.1f MiB", view.queuedFiles, mib(view.queuedBytes));
    }
    if (!view.host && !view.held.empty()) {
        ImGui::SeparatorText("Are you sure? These host files need your OK");
        ImGui::TextWrapped("Over 100 MiB, or outside the folders VotV reads. Content is still type-checked after download.");
        for (const auto& file : view.held) {
            ImGui::PushID(file.path.c_str());
            ImGui::Text("%s (%.1f MiB)", file.path.c_str(), static_cast<double>(file.size) / 1048576.0);
            if (ImGui::SmallButton("Allow")) service->Allow(file.path, true);
            ImGui::SameLine();
            if (ImGui::SmallButton("Skip")) service->Allow(file.path, false);
            ImGui::PopID();
        }
    }
    if (!view.romOffers.empty()) {
        ImGui::SeparatorText("A player is playing a game you do not have");
        for (const auto& offer : view.romOffers) {
            ImGui::PushID(offer.file.hash.c_str());
            ImGui::Text("%s (%.1f MiB)", Name(offer.file.path), static_cast<double>(offer.file.size) / 1048576.0);
            if (offer.conflict) ImGui::TextWrapped("A different file with this name is already in your ROM folder. It is not replaced.");
            ImGui::BeginDisabled(offer.conflict);
            if (ImGui::SmallButton("Download")) service->AnswerRom(offer.file.hash, true);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("Just watch")) service->AnswerRom(offer.file.hash, false);
            ImGui::PopID();
        }
    }
    if (!view.netplayNeeds.empty()) {
        ImGui::SeparatorText("True netplay needs exact files to stay in sync");
        ImGui::TextWrapped("To prevent desyncs, these files must match the console's owner. Nothing is downloaded without your OK; any replaced file is backed up in FolderSync\\backups.");
        size_t readyCount = 0;
        for (const auto& n : view.netplayNeeds) if (n.available && !n.busy) ++readyCount;
        if (readyCount > 1 && ImGui::Button("Sync all needed files")) {
            for (const auto& n : view.netplayNeeds) if (n.available && !n.busy) service->AnswerNetplaySync(n.kind, n.hash, true);
        }
        for (const auto& n : view.netplayNeeds) {
            ImGui::PushID((n.kind + "|" + n.hash).c_str());
            const char* label = n.kind == "core" ? "Core DLL" : n.kind == "bios" ? "BIOS / system" : "ROM";
            const std::string display = n.path.empty() ? (std::string(label) + " (" + n.hash.substr(0, 12) + "...)") : n.path;
            if (n.size) ImGui::TextWrapped("%s: %s (%.2f MiB)", label, display.c_str(), static_cast<double>(n.size) / 1048576.0);
            else ImGui::TextWrapped("%s: %s", label, display.c_str());
            if (n.busy) {
                ImGui::TextDisabled("Syncing... true netplay will retry once finished.");
            } else if (n.available) {
                if (n.kind == "core") ImGui::TextDisabled("Executable emulator plugin from this host.");
                if (n.replace) ImGui::TextWrapped("Replaces your different copy (yours is backed up in FolderSync\\backups).");
                if (ImGui::SmallButton("Sync exact file")) service->AnswerNetplaySync(n.kind, n.hash, true);
                ImGui::SameLine();
                if (ImGui::SmallButton("Skip (stay on video)")) service->AnswerNetplaySync(n.kind, n.hash, false);
            } else {
                ImGui::TextWrapped("%s", n.detail.c_str());
                if (ImGui::SmallButton("Dismiss")) service->AnswerNetplaySync(n.kind, n.hash, false);
            }
            ImGui::PopID();
        }
    }
    emu::Menu();
    if (!view.host && emulationEnabled) {
        ImGui::SeparatorText("Host ROM library - select downloads");
        static std::set<std::string> selected;
        static char filter[128]{}; ImGui::InputText("Filter ROMs", filter, sizeof(filter));
        ImGui::BeginChild("rom-list", ImVec2(0, 160), ImGuiChildFlags_Borders);
        for (const auto& file : view.roms) {
            if (filter[0] && file.path.find(filter) == std::string::npos) continue;
            ImGui::PushID(file.path.c_str());
            bool checked = selected.count(file.path) != 0;
            if (ImGui::Checkbox("##selected", &checked)) {
                if (checked) selected.insert(file.path); else selected.erase(file.path);
            }
            ImGui::SameLine(); ImGui::Text("%s (%.1f MiB)", file.path.c_str(), static_cast<double>(file.size) / 1048576.0);
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (ImGui::Button("Download selected ROMs")) {
            for (const auto& path : selected) service->FetchRom(path);
            selected.clear();
        }
    }
    ImGui::SeparatorText(view.host ? "Client contributions awaiting approval" : "My contributions");
    if (view.host) {
        for (const auto& pending : view.approvals) {
            auto id = std::to_string(pending.peer) + ":" + std::to_string(pending.id);
            ImGui::PushID(id.c_str());
            ImGui::Text("Peer %d: %s", pending.peer, pending.file.path.c_str());
            if (ImGui::Button("Approve")) service->Decide(pending.id, pending.peer, true);
            ImGui::SameLine();
            if (ImGui::Button("Reject")) service->Decide(pending.id, pending.peer, false);
            ImGui::PopID();
        }
    } else {
        if (ImGui::Button("Check my contributions")) service->RefreshContributions();
        ImGui::BeginChild("contributions", ImVec2(0, 120), ImGuiChildFlags_Borders);
        for (const auto& file : view.contributions) {
            ImGui::PushID(file.path.c_str());
            if (ImGui::SmallButton("Push")) service->Push(file.path);
            ImGui::SameLine(); ImGui::TextUnformatted(file.path.c_str());
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    if (ImGui::CollapsingHeader("Share my music")) {
        ImGui::TextWrapped("Tick the radio songs the other players get. Nothing is shared until you tick it.");
        static char songFilter[128]{}; ImGui::InputText("Filter songs", songFilter, sizeof(songFilter));
        const bool allShown = ImGui::Button("All shown");
        ImGui::SameLine();
        const bool none = ImGui::Button("None");
        ImGui::SameLine();
        if (ImGui::Button("Rescan")) service->RefreshContributions();
        ImGui::SameLine();
        ImGui::Text("%zu of %zu shared", static_cast<size_t>(std::count_if(view.music.begin(), view.music.end(), [](const Song& s) { return s.shared; })), view.music.size());
        std::vector<std::string> changed; // the songs a button applies to
        ImGui::BeginChild("song-list", ImVec2(0, 200), ImGuiChildFlags_Borders);
        for (const auto& song : view.music) {
            const auto& path = song.file.path;
            if (none) changed.push_back(path);
            if (!Matches(Name(path), songFilter)) continue;
            if (allShown) changed.push_back(path);
            ImGui::PushID(path.c_str());
            bool checked = song.shared;
            if (ImGui::Checkbox("##shared", &checked)) service->ShareMusic({path}, checked);
            ImGui::SameLine(); ImGui::TextUnformatted(Name(path));
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (!changed.empty()) service->ShareMusic(changed, allShown);
    }
    if (ImGui::CollapsingHeader("Received music")) {
        if (view.received.empty()) ImGui::TextUnformatted("No songs from other players yet.");
        std::map<std::string, std::vector<const Received*>> sessions;
        for (const auto& song : view.received) sessions[song.session].push_back(&song);
        for (auto it = sessions.rbegin(); it != sessions.rend(); ++it) { // newest session first
            ImGui::PushID(it->first.c_str());
            ImGui::SeparatorText(("Session " + it->first + " - " + std::to_string(it->second.size()) + " song(s)").c_str());
            if (ImGui::SmallButton("Delete this session")) {
                std::vector<std::string> hashes;
                for (const auto* song : it->second) hashes.push_back(song->hash);
                service->DeleteMusic(hashes);
            }
            for (const auto* song : it->second) {
                ImGui::PushID(song->hash.c_str());
                if (ImGui::SmallButton("Delete")) service->DeleteMusic({song->hash});
                ImGui::SameLine(); ImGui::Text("%s (from %s, %.1f MiB)", Name(song->file), song->from.c_str(), static_cast<double>(song->size) / 1048576.0);
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        if (!view.deleted.empty()) ImGui::SeparatorText("Deleted songs - Restore lets one download again");
        for (const auto& song : view.deleted) {
            ImGui::PushID(song.hash.c_str());
            if (ImGui::SmallButton("Restore")) service->RestoreMusic(song.hash);
            ImGui::SameLine(); ImGui::Text("%s (%s)", Name(song.file), song.session.c_str());
            ImGui::PopID();
        }
    }
    ImGui::TextWrapped("Replaced files are backed up. Client-only files remain. Refresh VotV assets after media downloads; VEmu may need a rescan or restart for new cores.");
    if (ImGui::CollapsingHeader("Activity"))
        for (auto it = view.activity.rbegin(); it != view.activity.rend(); ++it) ImGui::TextWrapped("%s", it->c_str());
}
}
