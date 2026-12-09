#include "folder_sync/runtime.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>

using namespace folder_sync;
using namespace std::chrono_literals;
namespace {
int passed = 0;
void Check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
    ++passed; std::cout << "PASS " << label << std::endl;
}
template<class Predicate, class Pump>
void Wait(Predicate ready, Pump pump, const char* label, int seconds = 8) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!ready() && std::chrono::steady_clock::now() < end) { pump(); std::this_thread::sleep_for(5ms); }
    Check(ready(), label);
}
std::vector<uint8_t> Control(Json json) {
    auto text = json.dump(); std::vector<uint8_t> bytes{0}; bytes.insert(bytes.end(), text.begin(), text.end()); return bytes;
}
bool HasStatus(Runtime& runtime, const std::string& text) {
    for (const auto& line : runtime.Snapshot().activity) if (line.find(text) != std::string::npos) return true;
    return false;
}
}
int main() {
    try {
        const auto root = fs::absolute("test-results/native-regressions-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        auto make = [&](const std::string& name) { auto path = root / name; fs::create_directories(path); return path; };
        auto idle = [] {};
        {
            Settings cfg{Utf8(make("validation/Custom")), "", false, 10};
            auto refuses = [&](Settings invalid) {
                try { ValidateSettings(invalid); } catch (const std::exception&) { return true; } return false;
            };
            auto invalid = cfg; invalid.maxFileBytes = UINT64_MAX;
            Check(refuses(invalid), "unbounded file limits cannot overflow disk-space checks");
            invalid = cfg; invalid.enableEmulation = true; invalid.emulation = "relative";
            Check(refuses(invalid), "emulator roots must be absolute before scanning or writing");
            invalid = cfg; invalid.custom = "\\\\?\\" + cfg.custom;
            Check(refuses(invalid), "device-path aliases cannot bypass root-overlap checks");
            Check(PathKey("Custom/Ä.txt") == PathKey("Custom/ä.txt"), "Unicode case folding matches in scans and received catalogs");
            auto first = Path(cfg.custom) / "a.txt", second = Path(cfg.custom) / "b.txt";
            std::ofstream(first) << "a"; std::ofstream(second) << "b";
            HashCache cache; Scan(cfg, &cache); fs::remove(second); Scan(cfg, &cache);
            Check(cache.size() == 1 && cache.count(first), "hash caching discards entries for files no longer shared");
        }
        {
            auto custom = make("overlap/Custom"), state = make("overlap/Custom/state");
            Runtime runtime(state);
            runtime.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return HasStatus(runtime, "overlap") || HasStatus(runtime, "Settings saved"); }, idle, "overlapping settings are processed");
            Check(!fs::exists(state / "settings.json") && runtime.Snapshot().settings.custom != Utf8(custom),
                "overlapping data roots are refused before saving settings");
        }
        {
            Runtime host(make("guards/state"));
            auto custom = make("guards/Custom");
            host.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return host.Snapshot().settings.custom == Utf8(custom); }, idle, "host settings ready");
            host.UpdateLink({1, true, true, {0, 11, 0, 0}});
            Wait([&] { return host.Snapshot().running; }, idle, "host link ready");
            Check(!host.Receive({2, 0, 1, Control({{"op", "offer"}, {"id", 1}, {"file", Entry{"Custom/x.txt", std::string(64, '0'), 0}}})}),
                "unoccupied slots cannot submit content");
            Check(!host.Receive({1, 10, 1, Control({{"op", "hello"}, {"emulation", false}})}), "stale generations are refused at ingress");
            host.UpdateLink({2, false, false, {}});
            Check(!host.Receive({1, 11, 1, Control({{"op", "hello"}, {"emulation", false}})}), "disconnected sessions refuse new frames");
        }
        {
            Runtime client(make("reconnect/state"));
            Settings cfg{Utf8(make("reconnect/Custom")), Utf8(make("reconnect/VEmu")), true, 10};
            client.Configure(cfg);
            Wait([&] { return client.Snapshot().settings.enableEmulation; }, idle, "client settings ready");
            client.UpdateLink({5, true, false, {51, 0, 0, 0}});
            auto drain = [&] { client.Drain([](const Frame&) { return true; }, 256); };
            Wait([&] { return client.Snapshot().running; }, drain, "client link ready");
            auto send = [&](Json message) { Check(client.Receive({0, 51, 5, Control(std::move(message))}), "host catalog frame accepted"); };
            send({{"op", "catalog-begin"}, {"id", 70}, {"count", 1}, {"emulation", true}});
            send({{"op", "catalog-file"}, {"id", 70}, {"file", Entry{"Roms/old.nes", std::string(64, '0'), 0}}});
            send({{"op", "catalog-end"}, {"id", 70}});
            Wait([&] { return client.Snapshot().roms.size() == 1; }, drain, "old host catalog assembled");
            client.FetchRom("Roms/old.nes");
            Wait([&] { return HasStatus(client, "ROM queued"); }, idle, "old host request queued");
            client.UpdateLink({5, true, false, {52, 0, 0, 0}});
            bool newHello = false, staleRequest = false;
            auto reconnectDrain = [&] {
                client.Drain([&](const Frame& frame) {
                    auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
                    if (frame.generation == 52) { newHello |= message.at("op") == "hello"; staleRequest |= message.at("op") == "get"; }
                    return true;
                }, 256);
            };
            Wait([&] { return newHello && client.Snapshot().roms.empty(); }, reconnectDrain,
                "replacing a host generation clears its catalog and starts a fresh comparison");
            Check(!staleRequest, "old ROM requests cannot cross to a new host");
            client.UpdateLink({6, true, false, {53, 0, 0, 0}});
            Wait([&] { return HasStatus(client, "Checking the host"); }, idle, "next session initialized");
        }
        {
            Runtime client(make("catalog/state"));
            auto custom = make("catalog/Custom");
            client.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return client.Snapshot().settings.custom == Utf8(custom); }, idle, "catalog client configured");
            client.UpdateLink({7, true, false, {71, 0, 0, 0}});
            auto drain = [&] { client.Drain([](const Frame&) { return true; }, 256); };
            Wait([&] { return client.Snapshot().running; }, drain, "catalog client connected");
            auto send = [&](Json message) { return client.Receive({0, 71, 7, Control(std::move(message))}); };
            send({{"op", "catalog-begin"}, {"id", 90}, {"count", 2}, {"emulation", false}});
            send({{"op", "catalog-file"}, {"id", 90}, {"file", Entry{"Custom/a.txt", std::string(64, '0'), 0}}});
            send({{"op", "catalog-file"}, {"id", 90}, {"file", Entry{"Custom/A.txt/b.txt", std::string(64, '0'), 0}}});
            send({{"op", "catalog-end"}, {"id", 90}});
            Wait([&] { return HasStatus(client, "file conflicts with a directory") && !client.Snapshot().busy; }, drain,
                "file/directory collisions abort the catalog without leaving sync busy");
            client.Sync();
            Wait([&] { return client.Snapshot().busy; }, drain, "catalog retry starts after refusal");
            send({{"op", "catalog-begin"}, {"id", 91}, {"count", 1}, {"emulation", false}});
            send({{"op", "catalog-file"}, {"id", 91}, {"file", Entry{"Custom/a.txt", std::string(64, '0'), 0}}});
            Wait([&] { return HasStatus(client, "Catalog timed out"); }, drain, "incomplete catalogs time out and allow retry", 35);
        }
        {
            Runtime client(make("catalog-limit/state"));
            Settings cfg{Utf8(make("catalog-limit/Custom")), Utf8(make("catalog-limit/VEmu")), true, 10, 1024ull * 1024 * 1024 * 1024};
            client.Configure(cfg);
            Wait([&] { return client.Snapshot().settings.enableEmulation; }, idle, "catalog limit client configured");
            client.UpdateLink({11, true, false, {111, 0, 0, 0}});
            Wait([&] { return client.Snapshot().running; }, idle, "catalog limit client connected");
            client.Receive({0, 111, 11, Control({{"op", "catalog-begin"}, {"id", 120}, {"count", 2}, {"emulation", true}})});
            for (auto path : {"Roms/a.iso", "Roms/b.iso"})
                client.Receive({0, 111, 11, Control({{"op", "catalog-file"}, {"id", 120}, {"file", Entry{path, std::string(64, '0'), 600ull * 1024 * 1024 * 1024}}})});
            Wait([&] { return HasStatus(client, "Catalog exceeds 1 TiB") && !client.Snapshot().busy; }, idle,
                "aggregate catalog size is bounded before requesting file contents");
        }
        {
            Runtime host(make("fairness/state"));
            auto custom = make("fairness/Custom"); std::ofstream(custom / "a.txt") << "fixture";
            host.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return host.Snapshot().settings.custom == Utf8(custom); }, idle, "multi-peer host configured");
            host.UpdateLink({8, true, true, {0, 81, 82, 83}});
            Wait([&] { return host.Snapshot().running; }, idle, "multi-peer host connected");
            host.Receive({1, 81, 8, Control({{"op", "hello"}, {"emulation", false}})});
            host.Receive({2, 82, 8, Control({{"op", "hello"}, {"emulation", false}})});
            host.Receive({3, 83, 8, Control({{"op", "hello"}, {"emulation", false}})});
            bool secondFinished = false;
            auto pump = [&] {
                host.Drain([&](const Frame& frame) {
                    if (frame.peer != 3) return false;
                    secondFinished |= Json::parse(frame.bytes.begin() + 1, frame.bytes.end()).at("op") == "catalog-end"; return true;
                }, 2);
            };
            Wait([&] { return secondFinished; }, pump, "two blocked peers do not stall the third peer's catalog");
            std::vector<std::string> operations;
            host.Drain([&](const Frame& frame) { operations.push_back(Json::parse(frame.bytes.begin() + 1, frame.bytes.end()).at("op")); return true; }, 16);
            Check(operations == std::vector<std::string>{"catalog-begin", "catalog-file", "catalog-end", "catalog-begin", "catalog-file", "catalog-end"},
                "backpressure preserves each peer's message order");
        }
        {
            auto custom = make("upload-error/Custom"), state = make("upload-error/state");
            const auto changing = custom / "changing.txt", stable = custom / "stable.txt";
            std::ofstream(changing) << std::string(3 * 1024 * 1024, 'a');
            std::ofstream(stable) << std::string(3 * 1024 * 1024, 'b');
            Entry first{"Custom/changing.txt", Hash(changing), fs::file_size(changing)};
            Entry second{"Custom/stable.txt", Hash(stable), fs::file_size(stable)};
            Runtime host(state);
            host.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return host.Snapshot().settings.custom == Utf8(custom); }, idle, "upload error host configured");
            host.UpdateLink({10, true, true, {0, 101, 102, 0}});
            Wait([&] { return host.Snapshot().running; }, idle, "upload error host connected");
            host.Receive({1, 101, 10, Control({{"op", "offer"}, {"id", 110}, {"file", Entry{"Custom/pending.txt", std::string(64, '0'), 0}}})});
            host.Receive({1, 101, 10, Control({{"op", "get"}, {"id", 111}, {"file", first}})});
            host.Receive({2, 102, 10, Control({{"op", "get"}, {"id", 112}, {"file", second}})});
            std::array<bool, 4> begun{}; bool refused = false, completed = false;
            auto pump = [&] { host.Drain([&](const Frame& frame) {
                if (frame.bytes[0] == 0) {
                    auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
                    if (message.at("op") == "begin") begun[frame.peer] = true;
                    if (message.at("op") == "reject" && message.value("id", 0ull) == 111) refused = true;
                    if (message.at("op") == "end" && message.value("id", 0ull) == 112) completed = true;
                }
                return true;
            }, 256); };
            Wait([&] { return begun[1] && begun[2]; }, pump, "both uploads start before a source changes");
            std::ofstream(changing, std::ios::trunc).close();
            Wait([&] { return refused && completed; }, pump, "a changed source cancels only its own upload");
            Check(host.Snapshot().approvals.size() == 1, "an upload failure preserves unrelated contribution approvals");
            fs::create_directories(custom / "radio");
            const auto song = custom / "radio" / "mine.mp3";
            std::ofstream(song, std::ios::binary) << "ID3 a song the host never ticked";
            host.Receive({1, 101, 10, Control({{"op", "get"}, {"id", 113}, {"file", Entry{"Custom/radio/mine.mp3", Hash(song), fs::file_size(song)}}})});
            bool songRefused = false;
            Wait([&] { return songRefused; }, [&] { host.Drain([&](const Frame& frame) {
                if (frame.bytes[0] == 0) {
                    auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
                    songRefused |= message.at("op") == "reject" && message.value("id", 0ull) == 113;
                }
                return true;
            }, 256); }, "a song the host did not share is not sent, even to a client that knows its hash");
        }
        {
            Runtime host(make("large/state"));
            auto custom = make("large/Custom");
            for (int i = 0; i < 10000; ++i) {
                std::ofstream output(custom / (std::string(90, 'a') + std::to_string(i) + ".txt"));
                if (!output) throw std::runtime_error("Cannot create large-library fixture");
            }
            host.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return host.Snapshot().settings.custom == Utf8(custom); }, idle, "large library configured", 30);
            host.UpdateLink({9, true, true, {0, 91, 92, 0}});
            Wait([&] { return host.Snapshot().running; }, idle, "large library connected", 20);
            host.Receive({1, 91, 9, Control({{"op", "hello"}, {"emulation", false}})});
            host.Receive({2, 92, 9, Control({{"op", "hello"}, {"emulation", false}})});
            std::this_thread::sleep_for(100ms);
            std::array<int, 4> files{}; std::array<bool, 4> finished{};
            auto pump = [&] { host.Drain([&](const Frame& frame) {
                const auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
                if (message.at("op") == "catalog-file") ++files[frame.peer];
                if (message.at("op") == "catalog-end") finished[frame.peer] = true;
                return true;
            }, 256); };
            Wait([&] { return finished[1] && finished[2]; }, pump, "large catalogs finish for two peers under bounded queues", 25);
            Check(files[1] == 10000 && files[2] == 10000 && !HasStatus(host, "queue is full"), "both peers receive the entire large catalog");
        }
        {
            Runtime host(make("music-cap/state"));
            auto custom = make("music-cap/Custom"); fs::create_directories(custom / "radio");
            std::ofstream(custom / "radio/owned.mp3", std::ios::binary) << "ID3 the host's own, unpicked";
            host.Configure({Utf8(custom), "", false, 10});
            Wait([&] { return host.Snapshot().settings.custom == Utf8(custom); }, idle, "music cap host configured");
            host.UpdateLink({12, true, true, {0, 121, 122, 0}});
            Wait([&] { return host.Snapshot().running; }, idle, "music cap host connected");
            std::map<uint64_t, std::string> replies; std::set<std::string> catalog;
            auto pump = [&] { host.Drain([&](const Frame& frame) {
                const auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
                if (message.at("op") == "catalog-file") catalog.insert(message.at("file").at("path").get<std::string>());
                else replies[message.value("id", 0ull)] = message.at("op").get<std::string>();
                return true;
            }, 256); };
            auto say = [&](Json message) { host.Receive({1, 121, 12, Control(std::move(message))}); };
            auto offer = [&](uint64_t id, const std::string& name, std::string hash, uint64_t size) {
                hash.insert(0, 64 - hash.size(), '0');
                say({{"op", "offer"}, {"id", id}, {"file", Entry{"Custom/radio/" + name, hash, size}}});
            };
            const uint64_t limit = 100ull << 20;
            offer(900, "huge.mp3", "900", limit + 1);
            Wait([&] { return host.Snapshot().approvals.size() == 1; }, pump, "a song over 100 MiB waits for the host's approval");
            int permitted = 0;
            for (int i = 1; i <= 30; ++i) { // 30 x 100 MiB fits 3 GiB; the peer cancels each so transfer slots stay free
                offer(i, "song" + std::to_string(i) + ".mp3", std::to_string(i), limit);
                for (int tries = 0; tries < 400 && replies[i].empty(); ++tries) { pump(); std::this_thread::sleep_for(5ms); }
                permitted += replies[i] == "permit";
                say({{"op", "reject"}, {"id", i}});
            }
            Check(permitted == 30 && host.Snapshot().approvals.size() == 1, "radio songs within the cap are accepted without a prompt");
            offer(31, "song31.mp3", "31", limit);
            Wait([&] { return host.Snapshot().approvals.size() == 2; }, pump, "a song beyond the per-client cap waits for the host's approval");
            offer(32, "another-name.mp3", Hash(custom / "radio/owned.mp3"), fs::file_size(custom / "radio/owned.mp3"));
            Wait([&] { return replies[32] == "have"; }, pump, "a song the host already has is not uploaded");
            host.Receive({1, 121, 12, Control({{"op", "hello"}, {"emulation", false}})});
            host.Receive({2, 122, 12, Control({{"op", "hello"}, {"emulation", false}})});
            int ends = 0;
            auto count = [&] { host.Drain([&](const Frame& frame) {
                const auto message = Json::parse(frame.bytes.begin() + 1, frame.bytes.end());
                if (message.at("op") == "catalog-file" && frame.peer == 2) catalog.insert(message.at("file").at("path").get<std::string>());
                if (message.at("op") == "catalog-file" && frame.peer == 1) catalog.insert("to its owner");
                ends += message.at("op") == "catalog-end";
                return true;
            }, 256); };
            Wait([&] { return ends == 2; }, count, "catalogs sent after a shared song");
            Check(catalog == std::set<std::string>{"Custom/radio/owned.mp3"}, "the host's copy of a client's shared song goes to the other client only");
        }
        std::cout << "PASS " << passed << " regression checks; fixtures: " << root << std::endl;
        return 0;
    } catch (const std::exception& ex) { std::cerr << "FAIL " << ex.what() << std::endl; return 1; }
}
