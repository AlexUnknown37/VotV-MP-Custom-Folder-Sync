-- Lab-only command runner for tools/test-build-sync.ps1. Not shipped.
-- Reads test-cmd.jsonl ({"id":n,"step":"...","args":{...}}) from the Folder Sync state folder and
-- appends one result per command to test-out.jsonl ({"id":n,"ok":bool,"data":...,"err":"..."}).
-- Steps drive the game's own code the way a player's actions do: the wall builder's addWall places
-- the frame, the gamemode's spawnPropThroughGamemode makes bricks, the frame's overlap counts them.
local B = BuildSyncInternals
local FindAllOf, FindFirstOf = B.FindAllOf, B.FindFirstOf -- the fast ones; UE4SS's own hitch the game
local CMD, OUTF = B.DIR .. "\\test-cmd.jsonl", B.DIR .. "\\test-out.jsonl"
local offset = 0
do -- skip commands left over from an earlier session (replaying old probes can crash the game)
    local f = io.open(CMD, "rb")
    if f then offset = f:seek("end"); f:close() end
end
local busy = false
local activeId = nil
local timers = {}
local labAssets = false -- lab games read their own Assets copy (see useLabAssets)

local function reply(id, ok, data, err)
    local f = io.open(OUTF, "ab")
    if f then f:write(B.encode({ id = id, ok = ok, data = data, err = err }), "\n"); f:close() end
    B.log("selftest " .. tostring(id) .. " " .. (ok and "ok" or ("FAILED " .. tostring(err))))
    activeId = nil
    busy = false
end

-- Schedule delayed follow-ups in a plain Lua queue drained on the game thread, avoiding both
-- LoopAsync/ExecuteWithDelay Lua VM races and UE4SS's remove_if iterator invalidation on nested delays.
local function later(ms, fn)
    timers[#timers + 1] = { at = os.clock() + ms / 1000, fn = fn, id = activeId }
end

local function walls()
    local live = B.scan()
    local out = {}
    for key, s in pairs(live) do
        local f = B.readFields(s.actor, s.c)
        local x = B.readTransform(s.actor)
        out[key] = { c = s.c, hp = f.health, bricks = f.bricks, x = { math.floor(x[1] + 0.5), math.floor(x[2] + 0.5), math.floor(x[3] + 0.5) } }
    end
    return out
end

local function brickProps()
    local n = 0
    for _, p in ipairs(FindAllOf("prop_C") or {}) do
        local ok, name = pcall(function() return p.Name:ToString() end)
        if ok and name == "brick" and p:IsValid() then n = n + 1 end
    end
    return n
end

local function newKeys(before, class)
    local found = {}
    for key, s in pairs(B.scan()) do if not before[key] and (class == nil or s.c == class) then found[#found + 1] = key end end
    return found
end

local function spawnBricks(at, n)
    local gm = FindFirstOf("mainGamemode_C")
    local tr = { Translation = at, Rotation = { X = 0, Y = 0, Z = 0, W = 1 }, Scale3D = { X = 1, Y = 1, Z = 1 } }
    gm:spawnPropThroughGamemode(FName("brick"), tr, n, {})
end

local function spawnClass(path, x)
    local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
    local tr = { Translation = { X = x[1], Y = x[2], Z = x[3] }, Rotation = { X = 0, Y = 0, Z = 0, W = 1 }, Scale3D = { X = 1, Y = 1, Z = 1 } }
    local a = gs:BeginDeferredActorSpawnFromClass(B.pawn(), StaticFindObject(path), tr, 1, nil)
    if not a or not a:IsValid() then return nil end
    gs:FinishSpawningActor(a, tr)
    return a
end

local steps = {}

function steps.ready(id)
    local role, pending = B.status()
    -- The lab save has Custom Content off. Host only: the client must get it from the host's rule.
    if role == "host" then pcall(function() FindFirstOf("mainGameInstance_C").gameRules.customContent_31_E7C855C54B7BC2F0865B778CB31D8ED4 = true end) end
    -- Lab games stay open for hours: no hunger, no tiredness.
    pcall(function()
        local p, slot = B.pawn(), FindFirstOf("saveSlot_C")
        p.foodDraining, p.sleepDraining, slot.food, slot.sleep = 0, 0, 100, 100
    end)
    local count = 0
    for _ in pairs(B.scan()) do count = count + 1 end
    reply(id, true, { pawn = B.pawn() ~= nil, role = role, pending = pending, walls = count, assets = labAssets })
end

function steps.state(id)
    reply(id, true, { walls = walls(), bricks = brickProps() })
end

-- The wall builder places a frame at its own position (its cube), then bricks land in the frame.
function steps.build(id, a)
    local p = B.pawn()
    if not p then return reply(id, false, nil, "no pawn") end
    local l = p:K2_GetActorLocation()
    local before = B.scan()
    local target = { X = l.X + (a.dx or 300), Y = l.Y + (a.dy or 0), Z = l.Z }
    local wb = spawnClass("/Game/objects/prop_wallbuilder.prop_wallbuilder_C", { target.X, target.Y, target.Z })
    if not wb then return reply(id, false, nil, "wall builder did not spawn") end
    local ok, err = pcall(function()
        wb.cube:K2_SetWorldLocation(target, false, {}, true)
        wb:addWall()
    end)
    pcall(function() wb:K2_DestroyActor() end)
    if not ok then return reply(id, false, nil, "addWall: " .. tostring(err)) end
    later(200, function()
        local frames = newKeys(before, B.FRAME)
        if #frames ~= 1 then return reply(id, false, nil, "expected one new frame, got " .. #frames) end
        local key = frames[1]
        local frame = B.scan()[key].actor
        local need = frame.requirement
        later(a.fillDelayMs or 3000, function()
            if not frame:IsValid() then return reply(id, false, nil, "frame vanished before filling") end
            local c = frame:K2_GetActorLocation()
            spawnBricks({ X = c.X, Y = c.Y, Z = c.Z + 10 }, a.bricks or need)
            later(a.settleMs or 4000, function()
                local built = newKeys(before, nil)
                local finished = {}
                for _, k in ipairs(built) do if k ~= key then finished[#finished + 1] = k end end
                reply(id, true, { frame = key, requirement = need, newWalls = finished, frameAlive = frame:IsValid() })
            end)
        end)
    end)
end

function steps.damage(id, a)
    local s = B.scan()[a.key]
    if not s then return reply(id, false, nil, "no wall " .. tostring(a.key)) end
    local before = s.actor.health
    local l = s.actor:K2_GetActorLocation()
    local ok, err = pcall(function() s.actor:Damage(a.amount, l, { Pitch = 0, Yaw = 0, Roll = 0 }) end)
    if not ok then return reply(id, false, nil, "Damage: " .. tostring(err)) end
    reply(id, true, { before = before, after = s.actor.health })
end

-- Wet concrete placed by the test; dryTime starts near timeToDry so drying happens during the run.
function steps.wet(id, a)
    local p = B.pawn()
    if not p then return reply(id, false, nil, "no pawn") end
    local l = p:K2_GetActorLocation()
    local before = B.scan()
    local w = B.spawn(nil, 2, { l.X + (a.dx or -300), l.Y + (a.dy or 300), l.Z, 0, 0, 0, 1, 1, 0.3, 1 }, {})
    if not w then return reply(id, false, nil, "wet wall did not spawn") end
    local ok, err = pcall(function() w.dryTime = math.max(0, w.timeToDry - (a.drySeconds or 20)) end)
    reply(id, ok, { key = w.Key:ToString(), timeToDry = w.timeToDry, dryTime = w.dryTime, new = newKeys(before, nil) }, (not ok) and tostring(err) or nil)
end

function steps.destroy(id, a)
    local s = B.scan()[a.key]
    if not s then return reply(id, false, nil, "no wall " .. tostring(a.key)) end
    local before = brickProps()
    s.actor:K2_DestroyActor()
    reply(id, true, { bricksBefore = before, bricksAfter = brickProps() })
end

local function listHas(arr, name)
    local at
    arr:ForEach(function(i, e) if not at and e:get():ToString() == name then at = i end end)
    return at
end

-- Places a custom poster, rug and painting showing a.file the way the texture picker does. Waits up to
-- a.waitSec for the game to have loaded the image (the mod reloads it when the file appears).
function steps.custom(id, a)
    local gm = FindFirstOf("mainGamemode_C")
    if a.reload then gm:importAssets(); B.customReloaded() end
    local deadline = os.time() + (a.waitSec or 0)
    local function place()
        local pi, ri, hi = listHas(gm.filenames_posters, a.file), listHas(gm.filenames_rugs, a.file), listHas(gm.filenames_picsH, a.file)
        if not (pi and ri and hi) then
            if os.time() < deadline then return later(1000, place) end
            return reply(id, false, nil, "game never loaded " .. a.file)
        end
        local l = B.pawn():K2_GetActorLocation()
        local out = {}
        for _, s in ipairs({ { "/Game/objects/prop_poster_c.prop_poster_c_C", gm.posters, pi, 0 }, { "/Game/objects/prop_rug_c.prop_rug_c_C", gm.rugs, ri, 150 }, { "/Game/objects/prop_picture_h.prop_picture_h_C", gm.pics_H, hi, 300 } }) do
            local actor = spawnClass(s[1], { l.X + (a.dx or 200), l.Y + (a.dy or 0) + s[4], l.Z + 40 })
            actor:intComs_texturePickerApply(nil, s[2][s[3]], s[3] - 1, FName(a.file))
            out[#out + 1] = actor.Key:ToString()
        end
        reply(id, true, { keys = out })
    end
    place()
end

-- Custom posters/rugs/paintings in the world: Key -> { file, tex } where tex is "none" when the image is missing.
function steps.customState(id)
    local out = {}
    for _, cn in ipairs({ "prop_poster_c_C", "prop_rug_c_C", "prop_picture_h_C", "poster_c", "rug_c" }) do
        for _, a in ipairs(FindAllOf(cn) or {}) do
            if a:IsValid() then
                local tex = "none"
                pcall(function()
                    a.dynmat.TextureParameterValues:ForEach(function(i, e)
                        local v = e:get().ParameterValue
                        if v:IsValid() then tex = v:GetFName():ToString() end
                    end)
                end)
                out[a.Key:ToString()] = { file = a.Filename:ToString(), tex = tex, class = cn }
            end
        end
    end
    reply(id, true, out)
end

-- Sticks a custom poster on "the wall" and lays a custom rug the way the game's own placing does: the
-- placed actors (poster_c / rug_c) with Filename + Custom, then their setters. Multivoid never syncs these.
function steps.decor(id, a)
    local l = B.pawn():K2_GetActorLocation()
    local out = {}
    for i, s in ipairs({ { "/Game/objects/poster.poster_c", "setPoster" }, { "/Game/objects/rug.rug_c", "setSkin" } }) do
        local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
        local tr = { Translation = { X = l.X + (a.dx or 250), Y = l.Y + (a.dy or 0) + i * 150, Z = l.Z + (i == 1 and 60 or -90) },
            Rotation = { X = 0, Y = 0, Z = 0, W = 1 }, Scale3D = { X = 1, Y = 1, Z = 1 } }
        pcall(LoadAsset, s[1])
        local actor = gs:BeginDeferredActorSpawnFromClass(B.pawn(), StaticFindObject(s[1]), tr, 1, nil)
        actor.Filename = FName(a.file); actor.Custom = true
        gs:FinishSpawningActor(actor, tr)
        actor[s[2]](actor)
        out[#out + 1] = actor.Key:ToString()
    end
    reply(id, true, { keys = out })
end

-- Host: a powered TV on a.channel playing a.tv and an internet radio playing a.radio (file names in Custom/tv and
-- Custom/radio), muted. Turns on the save's Custom Content rule, without which the game plays no custom media.
function steps.media(id, a)
    local gm = FindFirstOf("mainGamemode_C")
    FindFirstOf("mainGameInstance_C").gameRules.customContent_31_E7C855C54B7BC2F0865B778CB31D8ED4 = true
    gm:importAssets(); gm:import_radio(); B.customReloaded()
    local l = B.pawn():K2_GetActorLocation()
    local paths = { "/Game/objects/prop_tv2_erie.prop_tv2_erie_C", "/Game/objects/prop_radio_internet.prop_radio_internet_C" }
    for _, p in ipairs(paths) do pcall(LoadAsset, p) end
    local tv = spawnClass(paths[1], { l.X + 250, l.Y - 200, l.Z + 30 })
    local radio = spawnClass(paths[2], { l.X + 250, l.Y + 200, l.Z + 30 })
    later(1500, function() -- after the TV's own BeginPlay (0.2 s delay) has run useChannel(-1)
        local function entry(list, name)
            local e
            list:ForEach(function(_, x) local v = x:get(); if not e and v.name_2_AFBEF17B412C528C122223A2DE2E4BF0:ToString() == name then e = v end end)
            return e
        end
        tv:useChannel(a.channel or 1)
        tv.audioVolume = 0; tv:updProperties()
        pcall(function() radio.audioVolume = 0 end)
        if not B.player(tv) then return reply(id, false, nil, "channel busy") end
        local te, re = entry(gm.tvVids, a.tv), entry(gm.radioLinks, a.radio)
        if not te or not re then return reply(id, false, nil, "not in the game's lists: " .. tostring(te ~= nil) .. "/" .. tostring(re ~= nil)) end
        tv:openLink(te, false)
        radio:openLink(re, false)
        pcall(function() radio.MediaSound:SetVolumeMultiplier(0) end)
        reply(id, true, { tv = tv.Key:ToString(), radio = radio.Key:ToString() })
    end)
end

local seekedAt = nil
-- TVs and internet radios: Key -> { ch, id, playing, pos (seconds, TVs only, nil while unknown) }.
function steps.mediaState(id)
    local gm = FindFirstOf("mainGamemode_C")
    local out = {}
    for _, cn in ipairs({ "prop_tv2_C", "prop_radio_internet_C" }) do
        for _, a in ipairs(FindAllOf(cn) or {}) do
            local m = a:IsValid() and B.player(a)
            if m then
                local e = { id = B.mediaId(m:GetUrl():ToString()), playing = m:IsPlaying() }
                if cn == "prop_tv2_C" then
                    e.ch = a.channel
                    -- not right after mediaSeek: reading presses Play, which can stall a seek still loading
                    if e.playing and os.clock() >= (seekedAt or 0) + 2 then local f, dur = B.tvPosition(gm, a); if f and dur then e.pos = f * dur end end
                end
                out[a.Key:ToString()] = e
            end
        end
    end
    reply(id, true, out)
end

-- Host: pause or resume the player of the TV/radio with this Key, as the menu's stop/play buttons do.
function steps.mediaPlay(id, a)
    for _, cn in ipairs({ "prop_tv2_C", "prop_radio_internet_C" }) do
        for _, d in ipairs(FindAllOf(cn) or {}) do
            local m = d:IsValid() and d.Key:ToString() == a.key and B.player(d)
            if m then if a.play then m:Play() else m:Pause() end; return reply(id, true, {}) end
        end
    end
    reply(id, false, nil, "no player for " .. tostring(a.key))
end

-- Play a.file on the internet radio with this Key, as picking it in the radio menu does.
function steps.mediaOpen(id, a)
    local gm = FindFirstOf("mainGamemode_C")
    for _, r in ipairs(FindAllOf("prop_radio_internet_C") or {}) do
        if r:IsValid() and r.Key:ToString() == a.key then
            local e
            gm.radioLinks:ForEach(function(_, x) local v = x:get(); if not e and v.name_2_AFBEF17B412C528C122223A2DE2E4BF0:ToString() == a.file then e = v end end)
            if not e then return reply(id, false, nil, "not in radioLinks: " .. tostring(a.file)) end
            r:openLink(e, false) -- needs Custom Content: a client follows the host's rule
            return reply(id, true, {})
        end
    end
    reply(id, false, nil, "no radio " .. tostring(a.key))
end

-- Seek the TV with this Key to fraction a.f, as dragging the menu's playback slider does.
function steps.mediaSeek(id, a)
    local gm = FindFirstOf("mainGamemode_C")
    for _, tv in ipairs(FindAllOf("prop_tv2_C") or {}) do
        if tv:IsValid() and tv.Key:ToString() == a.key and B.player(tv) then
            -- As the player does it: menu open on this TV, grab the slider (Pause), let go (setPB, Play), close.
            B.tvPosition(gm, tv) -- sets the menu's duration for this TV
            local w, m = gm.offlineTv, B.player(tv)
            local keep = w.radio
            w.radio = tv
            w:SetVisibility(0)
            m:Pause()
            later(1500, function()
                w:setPB(a.f)
                m:Play()
                seekedAt = os.clock()
                later(2500, function()
                    w:SetVisibility(1)
                    w.radio = keep
                    reply(id, true, {})
                end)
            end)
            return
        end
    end
    reply(id, false, nil, "no TV " .. tostring(a.key))
end

-- A flag showing a.file (from Custom/flags), painted the way the texture picker does. With a.key, repaints that flag.
function steps.flag(id, a)
    local gm = FindFirstOf("mainGamemode_C")
    FindFirstOf("mainGameInstance_C").gameRules.customContent_31_E7C855C54B7BC2F0865B778CB31D8ED4 = true -- lab save has it off
    local deadline = os.time() + (a.waitSec or 0)
    local function paint()
        local at = listHas(gm.filenames_flags, a.file)
        if not at then
            if os.time() < deadline then return later(1000, paint) end
            return reply(id, false, nil, "game never loaded flag " .. a.file)
        end
        local flag
        if a.key then
            for _, f in ipairs(FindAllOf("prop_flag_C") or {}) do if f:IsValid() and f.Key:ToString() == a.key then flag = f end end
            if not flag then return reply(id, false, nil, "no flag " .. a.key) end
        else
            local l = B.pawn():K2_GetActorLocation()
            pcall(LoadAsset, "/Game/objects/prop_flag.prop_flag_C")
            flag = spawnClass("/Game/objects/prop_flag.prop_flag_C", { l.X + 200, l.Y + (a.dy or 0), l.Z + 40 })
        end
        later(500, function() -- the flag makes its material 0.2 s after BeginPlay
            flag:intComs_texturePickerApply(nil, gm.flags[at], at - 1, FName(a.file))
            reply(id, true, { key = flag.Key:ToString() })
        end)
    end
    paint()
end

-- Flags: Key -> { file, tex } (tex "none" while the picture is missing).
function steps.flagState(id)
    local out = {}
    for _, f in ipairs(FindAllOf("prop_flag_C") or {}) do
        if f:IsValid() then
            local tex = "none"
            pcall(function()
                f.dynmat.TextureParameterValues:ForEach(function(_, e)
                    local v = e:get().ParameterValue
                    if v:IsValid() then tex = v:GetFName():ToString() end
                end)
            end)
            out[f.Key:ToString()] = { file = f.filename:ToString(), tex = tex }
        end
    end
    reply(id, true, out)
end

-- Removes the placed decor with this Key, as picking it off the wall does.
function steps.takeDown(id, a)
    for _, cn in ipairs({ "poster_c", "rug_c" }) do
        for _, actor in ipairs(FindAllOf(cn) or {}) do
            if actor:IsValid() and actor.Key:ToString() == a.key then actor:K2_DestroyActor(); return reply(id, true, {}) end
        end
    end
    reply(id, false, nil, "no decor " .. tostring(a.key))
end

-- Interactive probing: runs a Lua chunk in the game thread with B, steps helpers in scope; returns its value.
function steps.eval(id, a)
    local env = setmetatable({ B = B, brickProps = brickProps, walls = walls, spawnClass = spawnClass, spawnBricks = spawnBricks }, { __index = _G })
    local chunk, err = load(a.code, "eval", "t", env)
    if not chunk then return reply(id, false, nil, err) end
    local out = chunk()
    if type(out) == "userdata" then out = tostring(out) end
    reply(id, true, out)
end

-- The game builds its Assets path from the Windows user name, so both lab games would read the real
-- %LOCALAPPDATA%\VotV\Assets. Point each at its own lab copy (the folder Folder Sync syncs). The game
-- clears assetFolder again after joining/loading, so re-check on every poll.
local labPath = os.getenv("LOCALAPPDATA") .. "\\VotV\\Assets"
local function useLabAssets()
    if not B.pawn() then return end
    local gm = FindFirstOf("mainGamemode_C")
    if not gm or not gm:IsValid() or gm.assetFolder:ToString() == labPath then return end
    gm.assetFolder = labPath
    gm:importAssets()
    B.customReloaded()
    labAssets = true
    B.log("selftest: custom assets read from " .. gm.assetFolder:ToString())
end

local function poll()
    pcall(useLabAssets)
    if busy then return end
    local f = io.open(CMD, "rb")
    if not f then return end
    f:seek("set", offset)
    local data = f:read("a") or ""
    f:close()
    local nl = data:find("\n", 1, true)
    if not nl then return end -- nothing new, or the harness is mid-write
    offset = offset + nl
    local line = data:sub(1, nl - 1):gsub("\r$", "")
    if line == "" then return end
    local ok, cmd = pcall(B.decode, line)
    if not ok or type(cmd) ~= "table" or not steps[cmd.step] then
        return B.log("selftest: bad command " .. line:sub(1, 120))
    end
    busy = true
    activeId = cmd.id
    local ran, err = xpcall(steps[cmd.step], debug.traceback, cmd.id, cmd.args or {})
    if not ran then reply(cmd.id, false, nil, tostring(err)) end
end

local function pumpTimers()
    if #timers == 0 then return end
    local now, due, keep = os.clock(), {}, {}
    for _, t in ipairs(timers) do
        if now >= t.at then due[#due + 1] = t else keep[#keep + 1] = t end
    end
    timers = keep
    for _, t in ipairs(due) do
        local ran, err = xpcall(t.fn, debug.traceback)
        if not ran and t.id and activeId == t.id then reply(t.id, false, nil, tostring(err)) end
    end
end

LoopInGameThreadWithDelay(200, function()
    pcall(pumpTimers)
    pcall(poll)
    return false
end)
B.log("selftest ready; commands from " .. CMD)
