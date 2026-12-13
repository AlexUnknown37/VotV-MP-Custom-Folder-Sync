#include "folder_sync/runtime.h"
#include "folder_sync/addon_wire.h"
#include "folder_sync/build_wire.h"
#include "folder_sync/keymap.h"
#include <iostream>
#include <fstream>
#include <thread>
#include <chrono>
#include <stdexcept>
#include <algorithm>
#include <atomic>
#include <set>

using namespace folder_sync;
using namespace std::chrono_literals;
int main() {
    const auto root = fs::absolute("native-test-data-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        fs::create_directories(root);
        auto make = [&](const char* name) { auto path = root / name; fs::create_directories(path); return path; };
        auto hostCustom = make("host/Custom"), hostEmu = make("host/VEmu"), cliCustom = make("client/Custom"), cliEmu = make("client/VEmu"), otherCustom = make("other/Custom");
        fs::create_directories(hostEmu / "cores"); fs::create_directories(hostEmu / "roms");
        for (auto dir : {hostCustom, cliCustom, otherCustom}) fs::create_directories(dir / "posters");
        std::ofstream(hostCustom / "posters/poster.txt") << "host poster";
        std::ofstream(cliCustom / "posters/poster.txt") << "client original";
        std::ofstream(cliCustom / "posters/offer.txt") << "client contribution";
        std::ofstream(hostEmu / "cores/test_libretro.dll") << "MZ synthetic core fixture; never executed";
        std::ofstream(hostEmu / "roms/game.nes") << std::string(100000, 'R');
        std::ofstream(hostCustom / "blocked.dll") << "must not share";
        Settings hostCfg{Utf8(hostCustom), Utf8(hostEmu), true, 10};
        Settings cliCfg{Utf8(cliCustom), Utf8(cliEmu), true, 10};
        Settings otherCfg{Utf8(otherCustom), "", false, 10};
        int passed = 0;
        auto check = [&](bool ok, const char* name) { if (!ok) throw std::runtime_error(name); ++passed; std::cout << "PASS " << name << std::endl; };
        const std::string zeroHash(64, '0');
        { // a guest's controls from VEmu's keymap files
            namespace km = folder_sync::keymap;
            std::map<std::string, std::string> lines;
            km::Lines("\xEF\xBB\xBFW = Stick_L_Y:-1.0\n# n64 controls\n[n64]\nLeftShift = L2\nZ = B, P2:A\nGamepad_LeftY = Stick_L_Y\nMouseX = Stick_R_X\n"
                      "[player2]\nGamepad_FaceButton_Bottom = Start\n[player1]\nX = A\n", lines);
            km::Lines("Z = Start\n", lines); // a per-game file replaces only the keys it names
            const auto layout = km::Build(lines);
            const auto find = [&](km::From from, int code) { for (const auto& b : layout.binds) if (b.from == from && b.code == code) return b; return km::Bind{km::From::Key, -1}; };
            check(find(km::From::Key, 'W').stick == 1 && find(km::From::Key, 'W').scale == -1.0f, "keymap: a key pushes a stick by its scale");
            check(find(km::From::Key, VK_LSHIFT).button == 12 && find(km::From::Key, 'Z').button == 3, "keymap: buttons by name, a per-game line replaces the system's");
            check(layout.binds.size() == 5 && find(km::From::Button, XINPUT_GAMEPAD_A).code == -1 && find(km::From::Key, 'X').button == 8,
                "keymap: other players' lines, P2: actions and unknown keys are left out; [player1] and a file's UTF-8 mark are fine");
            check(find(km::From::Axis, 1).stick == 1 && layout.stickBound, "keymap: a bound left stick is a stick, not the D-pad");
            std::map<std::string, std::string> snes;
            km::Lines(km::Defaults("snes"), snes);
            const auto plain = km::Build(snes);
            check(!plain.stickBound && plain.binds.size() == 30, "keymap: the usual layout leaves the left stick to the D-pad");
            check(km::SystemOf(L"C:\\x\\VEmu\\roms\\n64\\Super Mario 64 (USA).n64") == "n64" && km::SystemOf(L"D:\\games\\Mario.Z64") == "n64"
                && km::SystemOf(L"D:\\x\\roms\\con\\a.sfc") == "snes" && km::SystemOf(L"D:\\x\\game") == "" && km::SystemOf(L"Mario.z64") == "n64"
                && km::SystemOf(L"D:\\x\\roms\\n64\\USA\\Mario.zip") == "n64" && km::SystemOf(L"D:\\games\\Mario.zip") == "", "keymap: a ROM's system from its roms folder, else its extension");
            check(km::SafeGame("Super Mario 64 (USA)") && !km::SafeGame("..\\x") && !km::SafeGame("a/b") && km::SafeSystem("n64")
                && !km::SafeSystem("con") && !km::SafeSystem("com1") && !km::SafeSystem("N64"), "keymap: names from another player only pick a safe file");
        }
        using namespace folder_sync::addon_wire;
        auto hello = Encode(Kind::Hello, 123, 0);
        check(Decode(hello).has_value() && Decode(hello)->kind == Kind::Hello, "addon handshake envelope is independent of Multivoid framing");
        auto malformed = hello; malformed[16] = 99;
        check(IsOurs(malformed) && !Decode(malformed), "unknown addon version is recognized and refused before game parsing");
        malformed = hello; malformed.resize(20);
        check(IsOurs(malformed) && !Decode(malformed), "truncated addon envelope is refused");
        check(!IsOurs(std::vector<uint8_t>(256, 0x45)), "ordinary game traffic is not classified as addon content");
        auto bound = Encode(Kind::Data, 123, 456, std::vector<uint8_t>{0, 1, 2});
        check(Decode(bound)->sender == 123 && Decode(bound)->receiver == 456 && Decode(bound)->body.size() == 3,
            "content envelope carries both connection nonces and exact payload length");
        malformed = bound; malformed[28] = malformed[29] = 0; // clear the complete receiver nonce
        for (int i = 30; i < 36; ++i) malformed[i] = 0;
        check(!Decode(malformed), "content with missing receiver nonce is refused");
        auto build = Encode(Kind::Build, 123, 456, std::vector<uint8_t>{'{', '}'});
        check(Decode(build) && Decode(build)->kind == Kind::Build, "building envelope round-trips");
        check(!Decode(Encode(Kind::Build, 123, 456, std::vector<uint8_t>{'{', '}'})).value().body.empty(), "building envelope keeps its body");
        {
            using folder_sync::build_wire::SanitizeIntent;
            std::map<std::string, int> known{{"wallA", 1}, {"frameB", 0}};
            const std::string frame = R"({"t":"up","k":"newFrame_1","c":0,"x":[1,2,3,0,0,0,1,2,0.5,3],"f":{"Shape":1,"bricks":2,"wallType":"brick","evil":"x"}})";
            auto clean = SanitizeIntent(frame, known);
            check(clean && clean->find("evil") == std::string::npos && clean->find("\"Shape\":1") != std::string::npos,
                "client may create a frame; unknown fields are dropped");
            check(!SanitizeIntent(R"({"t":"up","k":"newWall","c":1,"x":[1,2,3,0,0,0,1,1,1,1],"f":{}})", known),
                "client cannot create a finished wall");
            check(!SanitizeIntent(R"({"t":"up","k":"../etc","c":0,"x":[1,2,3,0,0,0,1,1,1,1],"f":{}})", known), "bad key refused");
            check(!SanitizeIntent(R"({"t":"up","k":"f2","c":0,"x":[1e30,2,3,0,0,0,1,1,1,1],"f":{}})", known), "out-of-range position refused");
            check(!SanitizeIntent(R"({"t":"up","k":"f3","c":0,"x":[1,2,3,0,0,0,1,1,1,999],"f":{}})", known), "oversized scale refused");
            check(!SanitizeIntent(R"({"t":"up","k":"f4","c":7,"x":[1,2,3,0,0,0,1,1,1,1],"f":{}})", known), "unknown class index refused");
            check(!SanitizeIntent(R"({"t":"rm","k":"wallA"})", known), "client cannot remove walls");
            auto health = SanitizeIntent(R"({"t":"up","k":"wallA","c":1,"x":[9,9,9,0,0,0,1,1,1,1],"f":{"health":12.5,"Shape":9}})", known);
            check(health && health->find("health") != std::string::npos && health->find("Shape") == std::string::npos
                && health->find("\"x\"") == std::string::npos, "existing wall: only health/bricks pass, transform ignored");
            check(!SanitizeIntent(R"({"t":"up","k":"wallA","c":0,"f":{"bricks":3}})", known), "class mismatch on existing key refused");
            check(!SanitizeIntent("not json", known), "garbage refused");
            check(!SanitizeIntent(R"({"t":1,"k":"wallA","c":1,"f":{"health":1}})", known), "non-string type refused without throwing");
            check(!SanitizeIntent(R"({"t":"up","k":"f5","c":0,"x":[1,2,3,0,0,0,0,1,1,1],"f":{}})", known), "zero rotation refused");
            {
                std::map<std::string, int> tombstones;
                for (size_t i = 0; i < folder_sync::build_wire::maxWalls; ++i) tombstones["gone" + std::to_string(i)] = -1;
                check(SanitizeIntent(frame, tombstones).has_value(), "removed Keys do not count toward the wall cap");
            }
            known["goneFrame"] = -1; // the host removed it
            check(!SanitizeIntent(R"({"t":"up","k":"goneFrame","c":0,"x":[1,2,3,0,0,0,1,1,1,1],"f":{}})", known),
                "a removed Key cannot be re-proposed");
            auto poster = SanitizeIntent(R"({"t":"up","k":"wp1","c":4,"x":[1,2,3,0,0,0,1,1,1,1],"f":{"Filename":"My Poster (1).png","Custom":true,"Type":2,"evil":1}})", known);
            check(poster && poster->find("My Poster (1).png") != std::string::npos && poster->find("evil") == std::string::npos,
                "client may place a wall poster; unknown fields are dropped");
            check(!SanitizeIntent(R"({"t":"up","k":"wp2","c":4,"x":[1,2,3,0,0,0,1,1,1,1],"f":{"Filename":"..\\x.png"}})", known)
                && !SanitizeIntent(R"({"t":"up","k":"wp3","c":5,"x":[1,2,3,0,0,0,1,1,1,1],"f":{}})", known),
                "decor needs a plain file name");
            known["wp1"] = 4;
            auto taken = SanitizeIntent(R"({"t":"up","k":"wp1","c":4,"f":{"removed":true,"Filename":"other.png"}})", known);
            check(taken && taken->find("removed") != std::string::npos && taken->find("other.png") == std::string::npos,
                "client may take down decor; nothing else changes");
            check(!SanitizeIntent(R"({"t":"up","k":"wallA","c":1,"f":{"removed":true}})", known), "client still cannot remove walls");
            using folder_sync::build_wire::SanitizeClientLine;
            auto tv = SanitizeClientLine(R"({"t":"media","ch":3,"ks":["tvKey1"],"id":"clip.mp4","p":true,"f":0.5,"extra":"x"})");
            check(tv && tv->find(R"("d":"c3")") != std::string::npos && tv->find("extra") == std::string::npos, "client TV request rebuilt with its channel");
            auto radio = SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"song.mp3","p":false})");
            check(radio && radio->find(R"("d":"rradioKey")") != std::string::npos, "client radio request by Key");
            check(!SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"../../x.mp3","p":true})"), "media path traversal refused");
            check(!SanitizeClientLine(R"({"t":"media","ch":16,"ks":["a"],"id":"a.mp4","p":true})"), "channel out of range refused");
            check(!SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"file:///C:/x.mp3","u":true,"p":true})"), "non-http stream refused");
            check(SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"https://radio.example/stream","u":true,"p":true})").has_value(), "https stream allowed");
            check(!SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"a.mp3","p":true,"f":2})"), "seek outside the file refused");
            check(SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"a.mp3","p":true,"f":0.5,"at":12.5})").value_or("").find("\"at\":12.5") != std::string::npos, "seek time kept");
            check(!SanitizeClientLine(R"({"t":"media","k":"radioKey","id":"a.mp3","p":true,"f":0.5,"at":"x"})"), "seek time must be a number");
            check(SanitizeClientLine(R"({"t":"flag","k":"flag1","file":"usa.png"})").has_value(), "client flag picture accepted");
            check(!SanitizeClientLine(R"({"t":"flag","k":"flag1","file":"C:\\evil.png"})"), "flag picture path refused");
            check(!SanitizeClientLine(R"({"t":"up","k":"wallA","c":1,"f":{}})"), "building lines are not client media lines");
        }
        for (const auto& path : {"Custom/../x.txt", "Custom//x.txt", "Custom/C:/x.txt", "Custom/CON.txt", "Custom/CLOCK$.txt", "Other/a.txt", "Cores/evil.dll", "Cores/nested/test_libretro.dll", "Custom/evil.dll"}) {
            bool refused = false;
            try { Validate({path, zeroHash, 0}, 1024); } catch (const std::exception&) { refused = true; }
            check(refused, path);
        }
        auto entries = Scan(hostCfg);
        check(entries.size() == 3, "manifest separates Custom, core and ROM; excludes arbitrary DLLs");
        auto guarded = cliCustom / "guard.txt";
        std::ofstream(guarded) << "keep original";
        auto stage = root / "bad.part";
        std::ofstream(stage) << "bad bytes";
        bool rejected = false;
        try { Apply(cliCfg, make("direct-state"), {"Custom/guard.txt", entries.front().hash, 9}, stage, Hash(guarded)); }
        catch (const std::exception&) { rejected = true; }
        check(rejected, "corrupt staged content refused before replacement");
        auto originalHash = Hash(guarded);
        auto valid = root / "valid.part"; std::ofstream(valid) << "replacement";
        rejected = false;
        try { Apply(cliCfg, make("direct-state"), {"Custom/guard.txt", Hash(valid), fs::file_size(valid)}, valid, ""); }
        catch (const std::exception&) { rejected = true; }
        check(rejected && Hash(guarded) == originalHash, "concurrent local edit preserved");
        rejected = false;
        try { Resolve(otherCfg, "Cores/test_libretro.dll"); } catch (const std::exception&) { rejected = true; }
        check(rejected, "core writes refused when Emulation is disabled");
        rejected = false;
        try { Validate({"Custom/large.txt", zeroHash, 1025}, 1024); } catch (const std::exception&) { rejected = true; }
        check(rejected, "per-file limit enforced before transfer");
        {
            auto staged = root / "content.part";
            auto refused = [&](const char* path, const std::string& bytes) {
                { std::ofstream out(staged, std::ios::binary); out << bytes; }
                try { CheckContent({path, zeroHash, bytes.size()}, staged); return false; } catch (const std::exception&) { return true; }
            };
            check(!refused("Custom/posters/a.png", "\x89PNG\r\n") && refused("Custom/posters/a.png", "GIF89a"), "picture must really be a PNG");
            check(refused("Custom/radio/song.mp3", std::string("MZ\x90\0program", 10)), "a program renamed to .mp3 is refused");
            check(!refused("Custom/radio/song.mp3", "ID3\x04") && !refused("Custom/tv/clip.mp4", std::string("\0\0\0\x18", 4) + "ftypmp42"), "real audio and video headers pass");
            check(!refused("Custom/radio/online.txt", "https://radio.example/a\r\n\r\nhttp://b.example/x\n")
                && refused("Custom/radio/online.txt", "file:///C:/secret.mp3\n") && refused("Custom/tv/online.txt", "\\\\evil\\share\\a.mp4\n"),
                "online.txt accepts only http(s) links");
            check(Unusual({"Custom/res.txt", zeroHash, 10}) && Unusual({"Custom/posters/big.png", zeroHash, 101ull << 20})
                && Unusual({"Custom/other/a.png", zeroHash, 10}) && !Unusual({"Custom/Posters/a.png", zeroHash, 10}), "large or out-of-place files are unusual");
        }
        fs::create_directories(hostEmu / "system");
        fs::create_directories(cliEmu / "system");
        std::ofstream(hostEmu / "system/gba_bios.bin", std::ios::binary) << "HOST_BIOS_BYTES_1234";
        std::ofstream(hostEmu / "system/REQUIRED_BIOS.txt") << "auto-generated by VEmu";
        std::ofstream(hostEmu / "system/evil.dll", std::ios::binary) << "MZ\x90\x00not a bios";
        std::ofstream(cliEmu / "system/gba_bios.bin", std::ios::binary) << "CLIENT_OLD_BIOS";
        const auto hostBiosHash = Hash(hostEmu / "system/gba_bios.bin");
        {
            const auto mzBios = make("check") / "fake_bios.bin";
            std::ofstream(mzBios, std::ios::binary) << "MZ\x90\x00exe";
            bool mzRejected = false;
            try { CheckContent({"System/gba_bios.bin", zeroHash, 7}, mzBios); } catch (const std::exception&) { mzRejected = true; }
            check(mzRejected, "a Windows program disguised as a BIOS file is refused");
        }
        std::atomic<int> otherReloads{0}, clientNetplayReady{0};
        Runtime host(make("host-state"));
        Runtime client(make("client-state"), [&](const std::string& text) { if (text == "Netplay sync ready") ++clientNetplayReady; });
        Runtime other(make("other-state"), [&](const std::string& text) { if (text == "Custom files changed") ++otherReloads; });
        host.Configure(hostCfg); client.Configure(cliCfg); other.Configure(otherCfg);
        // The paths in the last complete catalog the host sent each peer, and how many catalogs that peer got.
        std::map<int, std::set<std::string>> listing, listed; std::map<int, int> listings;
        auto pump = [&] {
            host.Drain([&](const Frame& in) {
                auto out = in; out.peer = 0; out.generation = 100; out.epoch = 1;
                if (!(in.peer == 1 ? client.Receive(std::move(out)) : other.Receive(std::move(out)))) return false;
                if (in.bytes[0] != 0) return true;
                const auto message = Json::parse(in.bytes.begin() + 1, in.bytes.end());
                const auto op = message.at("op").get<std::string>();
                if (op == "catalog-begin") listing[in.peer].clear();
                else if (op == "catalog-file") listing[in.peer].insert(message.at("file").at("path").get<std::string>());
                else if (op == "catalog-end") { listed[in.peer] = listing[in.peer]; ++listings[in.peer]; }
                return true;
            }, 16);
            client.Drain([&](const Frame& in) { auto out = in; out.peer = 1; out.generation = 11; out.epoch = 1; return host.Receive(std::move(out)); }, 16);
            other.Drain([&](const Frame& in) { auto out = in; out.peer = 2; out.generation = 22; out.epoch = 1; return host.Receive(std::move(out)); }, 16);
            std::this_thread::sleep_for(5ms);
        };
        auto wait = [&](auto predicate, const char* name, int seconds = 8) {
            auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
            while (!predicate() && std::chrono::steady_clock::now() < end) pump();
            if (!predicate()) {
                std::cerr << "HOST " << host.Snapshot().status << "\nCLIENT " << client.Snapshot().status << "\nOTHER " << other.Snapshot().status << std::endl;
                throw std::runtime_error(name);
            }
            check(true, name);
        };
        wait([&] { return host.Snapshot().settings.enableEmulation && client.Snapshot().settings.enableEmulation; }, "settings persist through worker");
        host.UpdateLink({1, true, true, {0, 11, 22, 0}});
        client.UpdateLink({1, true, false, {100, 0, 0, 0}});
        other.UpdateLink({1, true, false, {100, 0, 0, 0}});
        wait([&] { return fs::exists(cliEmu / "cores/test_libretro.dll") && fs::exists(otherCustom / "posters/poster.txt")
            && Hash(cliCustom / "posters/poster.txt") == Hash(hostCustom / "posters/poster.txt"); }, "join automatically syncs Custom and enabled cores");
        check(!fs::exists(cliEmu / "roms/game.nes"), "ROM is never downloaded automatically on join");
        check(Hash(cliEmu / "system/gba_bios.bin") != hostBiosHash, "BIOS/system file is never downloaded automatically on join");
        check(listed[1].count("System/gba_bios.bin") && !listed[1].count("System/REQUIRED_BIOS.txt") && !listed[1].count("System/evil.dll"),
            "host catalog includes BIOS files and skips REQUIRED_BIOS.txt and DLLs");
        client.RequestNetplaySync(0, "bios", "System/gba_bios.bin", hostBiosHash, 0);
        wait([&] {
            auto needs = client.Snapshot().netplayNeeds;
            return needs.size() == 1 && needs[0].kind == "bios" && needs[0].available && needs[0].replace && needs[0].path == "System/gba_bios.bin";
        }, "Netplay BIOS request appears as an explicit sync prompt with replacement warning");
        client.AnswerNetplaySync("bios", hostBiosHash, true);
        wait([&] { return Hash(cliEmu / "system/gba_bios.bin") == hostBiosHash && client.Snapshot().netplayNeeds.empty() && clientNetplayReady > 0; },
            "confirming Netplay BIOS sync replaces with exact host copy and signals retry", 15);
        bool biosBackup = false;
        for (auto& file : fs::recursive_directory_iterator(root / "client-state/backups")) if (file.path().filename() == "original") {
            std::ifstream input(file.path()); std::string value; std::getline(input, value); if (value == "CLIENT_OLD_BIOS") biosBackup = true;
        }
        check(biosBackup, "replaced client BIOS is backed up before replacement");
        wait([&] { return client.Snapshot().roms.size() == 1; }, "ROM catalog appears for client selection");
        check(other.Snapshot().roms.empty(), "Emulation opt-out excludes ROM catalog");
        bool backup = false;
        for (auto& file : fs::recursive_directory_iterator(root / "client-state/backups")) if (file.path().filename() == "original") {
            std::ifstream input(file.path()); std::string value; std::getline(input, value); if (value == "client original") backup = true;
        }
        check(backup, "replaced client original is backed up exactly");
        check(!fs::exists(cliCustom / "blocked.dll"), "non-core DLL is not transferred");
        client.FetchRom("Roms/game.nes");
        wait([&] { return fs::exists(cliEmu / "roms/game.nes"); }, "selected ROM streams in multiple chunks");
        check(Hash(cliEmu / "roms/game.nes") == Hash(hostEmu / "roms/game.nes"), "ROM hash matches the host");
        client.Push("Custom/posters/offer.txt");
        wait([&] { return !host.Snapshot().approvals.empty(); }, "client Push reaches host approval queue");
        check(!fs::exists(hostCustom / "posters/offer.txt"), "offer has no effect until approved");
        auto pending = host.Snapshot().approvals.front(); host.Decide(pending.id, pending.peer, false);
        wait([&] { return host.Snapshot().approvals.empty(); }, "host can reject a contribution");
        client.Push("Custom/posters/offer.txt");
        wait([&] { return !host.Snapshot().approvals.empty(); }, "rejected contribution can be offered again");
        pending = host.Snapshot().approvals.front(); host.Decide(pending.id, pending.peer, true);
        wait([&] { return fs::exists(hostCustom / "posters/offer.txt"); }, "approved upload becomes host content after verification");
        std::ofstream(hostCustom / "posters/periodic.txt") << "automatic update";
        wait([&] { return fs::exists(cliCustom / "posters/periodic.txt") && fs::exists(otherCustom / "posters/offer.txt"); }, "periodic checks distribute updates and approved contributions", 20);
        auto reloads = [](Runtime& r) { auto a = r.Snapshot().activity; return std::count(a.begin(), a.end(), std::string("Custom files changed")); };
        auto before = reloads(client);
        fs::create_directories(hostCustom / "meshes/printer");
        std::ofstream(hostCustom / "meshes/printer/cube.obj") << "v 0 0 0";
        wait([&] { return fs::exists(cliCustom / "meshes/printer/cube.obj"); }, "printer mesh syncs", 20);
        check(reloads(client) == before, "printer meshes (read on demand) do not ask the game to reload");
        fs::create_directories(hostCustom / "posters");
        std::ofstream(hostCustom / "posters/new.png") << "\x89PNG image bytes";
        std::ofstream(hostCustom / "posters/new2.png") << "\x89PNG more image bytes";
        wait([&] { return fs::exists(cliCustom / "posters/new2.png") && fs::exists(cliCustom / "posters/new.png") && reloads(client) > before; }, "a synced poster asks the game to reload custom files", 20);
        check(reloads(client) == before + 1, "one reload for a batch of files");
        std::ofstream(hostCustom / "odd.txt") << "outside the game's folders";
        wait([&] { auto held = client.Snapshot().held; return held.size() == 1 && held[0].path == "Custom/odd.txt"; }, "an unusual host file waits for the player's OK", 20);
        check(!fs::exists(cliCustom / "odd.txt"), "held file is not downloaded before Allow");
        client.Allow("Custom/odd.txt", true);
        wait([&] { return fs::exists(cliCustom / "odd.txt") && client.Snapshot().held.empty(); }, "Allow downloads the held file", 20);
        fs::create_directories(cliCustom / "radio");
        std::ofstream(cliCustom / "radio/online.txt") << "https://client.example/stream\n";
        client.RefreshContributions();
        wait([&] { auto c = client.Snapshot().contributions; auto has = [&](const char* p) { return std::any_of(c.begin(), c.end(), [&](const Entry& e) { return e.path == p; }); }; return has("Custom/guard.txt") && !has("Custom/radio/online.txt"); }, "client online.txt is never offered to the host");
        // Shared music: opt-in per song, merged by content, tagged with its session, easy to delete.
        auto song = [](const fs::path& path, const char* text) { std::ofstream(path, std::ios::binary) << "ID3" << text; };
        auto tag = [](Runtime& r, const std::string& file) { auto view = r.Snapshot(); for (auto& s : view.received) if (s.file == file) return s; return Received{}; };
        for (auto dir : {hostCustom, cliCustom, otherCustom}) fs::create_directories(dir / "radio");
        song(hostCustom / "radio/hostpick.mp3", "host pick"); song(hostCustom / "radio/private.mp3", "host private");
        song(hostCustom / "radio/clash.mp3", "host clash");
        song(cliCustom / "radio/mine.mp3", "host pick");     // the host's pick, already owned under another name
        song(cliCustom / "radio/clash.mp3", "client clash"); // the host's name, another song
        song(cliCustom / "radio/clientpick.mp3", "client pick"); song(cliCustom / "radio/quiet.mp3", "client private");
        const auto pickHash = Hash(hostCustom / "radio/hostpick.mp3"), clientHash = Hash(cliCustom / "radio/clientpick.mp3");
        host.ShareMusic({"Custom/radio/hostpick.mp3", "Custom/radio/clash.mp3"}, true);
        client.ShareMusic({"Custom/radio/clientpick.mp3"}, true);
        client.RefreshContributions();
        wait([&] { return fs::exists(hostCustom / "radio/clientpick.mp3"); }, "a client's picked song uploads to the host without a prompt", 20);
        check(host.Snapshot().approvals.empty() && !fs::exists(hostCustom / "radio/quiet.mp3"), "an unpicked client song is not offered");
        wait([&] { return !tag(host, "Custom/radio/clientpick.mp3").hash.empty(); }, "the host records the received song"); // the tag is written just after the file lands
        auto fromPeer = tag(host, "Custom/radio/clientpick.mp3");
        check(fromPeer.hash == clientHash && fromPeer.from == "peer 1" && fromPeer.session.size() == 16, "the host tags a received song with its session and sender");
        wait([&] { return fs::exists(otherCustom / "radio/hostpick.mp3") && fs::exists(otherCustom / "radio/clash.mp3"); }, "a song the host picked syncs", 20);
        check(listed[2].count("Custom/radio/hostpick.mp3") && !listed[2].count("Custom/radio/private.mp3") && !fs::exists(otherCustom / "radio/private.mp3"),
            "a song the host did not pick is not in its catalog");
        wait([&] { return fs::exists(otherCustom / "radio/clientpick.mp3"); }, "a client's song goes on to the other client", 20);
        check(tag(other, "Custom/radio/clientpick.mp3").from == "host" && !listed[1].count("Custom/radio/clientpick.mp3"), "a relayed song is tagged and not sent back to its owner");
        wait([&] { return fs::exists(cliCustom / "radio/clash (shared).mp3"); }, "a name clash lands as \"(shared)\"", 20);
        check(Hash(cliCustom / "radio/clash (shared).mp3") == Hash(hostCustom / "radio/clash.mp3") && Hash(cliCustom / "radio/clash.mp3") != Hash(hostCustom / "radio/clash.mp3"),
            "a received song never overwrites a file");
        check(!fs::exists(cliCustom / "radio/hostpick.mp3") && client.Snapshot().received.size() == 1, "a song already owned under another name is skipped and not tagged");
        {
            auto music = host.Snapshot().music;
            auto has = [&](const char* p, bool shared) { return std::any_of(music.begin(), music.end(), [&](const Song& s) { return s.file.path == p && s.shared == shared; }); };
            check(music.size() == 3 && has("Custom/radio/hostpick.mp3", true) && has("Custom/radio/private.mp3", false), "the picker lists my own songs, not received ones");
        }
        {
            Runtime again(root / "host-state"); // a second look at the same state folder, as after a restart
            wait([&] { return tag(again, "Custom/radio/clientpick.mp3").hash == clientHash; }, "the received list is saved");
        }
        int reloadsBefore = otherReloads;
        other.DeleteMusic({pickHash});
        wait([&] { return !fs::exists(otherCustom / "radio/hostpick.mp3") && other.Snapshot().deleted.size() == 1 && otherReloads > reloadsBefore; },
            "deleting a received song removes it and asks the game to reload");
        int seen = listings[2];
        wait([&] { return listings[2] > seen; }, "the host lists the deleted song again", 20);
        for (int i = 0; i < 60; ++i) pump();
        check(listed[2].count("Custom/radio/hostpick.mp3") && !fs::exists(otherCustom / "radio/hostpick.mp3") && !other.Snapshot().busy, "a deleted song is not downloaded again");
        other.RestoreMusic(pickHash);
        wait([&] { return fs::exists(otherCustom / "radio/hostpick.mp3") && other.Snapshot().deleted.empty(); }, "Restore lets the song download again", 20);
        client.UpdateLink({2, false, false, {}});
        host.UpdateLink({1, true, true, {0, 0, 22, 0}});
        wait([&] { return !client.Snapshot().running; }, "disconnect clears session state");
        wait([&] { return !listed[2].count("Custom/radio/clientpick.mp3"); }, "a departed client's songs leave the host catalog", 20);
        check(listed[2].count("Custom/radio/hostpick.mp3") && fs::exists(hostCustom / "radio/clientpick.mp3"), "the host keeps the departed client's songs and still shares its own");
        song(hostCustom / "radio/clientpick.mp3", "edited by hand");
        host.DeleteMusic({clientHash});
        wait([&] { return host.Snapshot().received.empty(); }, "a received song changed by hand is untracked");
        check(fs::exists(hostCustom / "radio/clientpick.mp3") && host.Snapshot().deleted.empty(), "Delete leaves a file whose content changed");
        std::cout << "PASS " << passed << " native checks" << std::endl;
    } catch (const std::exception& ex) { std::cerr << "FAIL " << ex.what() << "; fixtures kept: " << root << std::endl; return 1; }
    std::error_code ignored;
    fs::remove_all(root, ignored); // a passing run leaves nothing behind (the runtimes above are closed by now)
    return 0;
}
