-- VotV Build Sync: mirrors the vanilla wall builder's walls between Multivoid players.
-- Game side only. It talks to the Folder Sync addon DLL through two JSONL files in the Folder Sync
-- state folder; the DLL carries them over the Multivoid connection and the host validates clients.
-- Host-authoritative: the host's walls win. A client only proposes new frames and brick/health changes.

local VERSION = "0.5.0-test.3"
-- Index order is the wire contract with build_wire.h. 4+ is decor (posters stuck on walls, rugs laid on
-- floors): save actors Multivoid does not sync, which a client may place and take down.
local CLASSES = { [0] = "customWall_unfinished_C", "customWall_C", "customWall_wetConcrete_C", "customWall_rad_C", "poster_c", "rug_c" }
local PATHS = { [0] = "/Game/objects/customWall_unfinished.customWall_unfinished_C", "/Game/objects/customWall.customWall_C",
    "/Game/objects/customWall_wetConcrete.customWall_wetConcrete_C", "/Game/objects/customWall_rad.customWall_rad_C",
    "/Game/objects/poster.poster_c", "/Game/objects/rug.rug_c" }
local FRAME, DECOR = 0, 4
-- Synced fields per class; "i" int, "s" string, "n" name, "f" float, "b" bool.
local WALL = { Shape = "i", wallType = "s", health = "f", wasBroken = "b" }
local FIELDS = { [0] = { Shape = "i", Material = "i", wallType = "s", bricks = "i" }, WALL, WALL, WALL,
    { Filename = "n", Custom = "b", Type = "i", Index = "i" },
    { Filename = "n", Custom = "b", Type = "i", skin = "i", ["Size X"] = "i", ["Size Y"] = "i", Size = "f", Height = "f", lift = "f" } }

-- shortcut: io.open takes an ANSI path, so a non-ASCII Windows user folder breaks the bridge; move the files under the game folder if that shows up.
local DIR = os.getenv("VOTV_FOLDER_SYNC_DATA") or ((os.getenv("LOCALAPPDATA") or ".") .. "\\VotV\\FolderSync")
local IN, OUT, LOG = DIR .. "\\build-in.jsonl", DIR .. "\\build-out.jsonl", DIR .. "\\build-sync.log"

local function log(msg)
    local f = io.open(LOG, "ab")
    if f then f:write(os.date("%H:%M:%S "), msg, "\n"); f:close() end
end

---------------------------------------------------------------- finding objects
-- UE4SS's FindAllOf / FindFirstOf walk every object in the game: measured 30 ms and 15 ms a call (lab, 2026-12-04),
-- together 300-500 ms of every 1 s tick, a lag spike each second in every player's game. So found objects are
-- kept, and actors come from the engine's own per-class list (0.05 ms a call).
local slowFirst = FindFirstOf
local kept = {}
-- A kept object is trusted only while it is alive and still the same object (freed memory gets reused).
-- Nothing found: asked again `wait` seconds later at the earliest (2 for the slow walks).
local function keep(name, fetch, wait)
    local k = kept[name]
    if k and k.o and k.o:IsValid() and k.o:GetFullName() == k.full then return k.o end
    if k and k.retry and os.clock() < k.retry then return nil end
    local o = fetch()
    if o and o:IsValid() then kept[name] = { o = o, full = o:GetFullName() }; return o end
    kept[name] = { retry = os.clock() + (wait or 2) }
end
local function FindFirstOf(name) return keep(name, function() return slowFirst(name) end) end
local function statics() return keep("statics", function() return StaticFindObject("/Script/Engine.Default__GameplayStatics") end) end
-- Every actor of this class or a subclass, like UE4SS's FindAllOf. The game keeps its classes at
-- /Game/objects/<name>.<name>_C; a class that is not loaded has no actors. One kept elsewhere is learned from an
-- instance, so its first actor in a session is seen up to 2 s late.
local function FindAllOf(name)
    local pc = FindFirstOf("PlayerController")
    local cls = pc and (keep("class " .. name, function() return StaticFindObject("/Game/objects/" .. name:sub(1, -3) .. "." .. name) end, 0)
        or keep("class? " .. name, function()
            local any = slowFirst(name)
            local c = any and any:IsValid() and any:GetClass()
            while c and c:IsValid() and c:GetFName():ToString() ~= name do c = c:GetSuperStruct() end
            return c
        end))
    local out, list = {}, {}
    if cls then statics():GetAllActorsOfClass(pc, cls, out) end
    for i = 1, #out do list[i] = out[i]:get() end
    return list
end

---------------------------------------------------------------- JSON (only the shapes this mod exchanges)
local function encode(v)
    local t = type(v)
    if t == "nil" then return "null" end
    if t == "boolean" then return v and "true" or "false" end
    if t == "number" then
        if math.type(v) == "integer" then return string.format("%d", v) end
        if v ~= v or v == math.huge or v == -math.huge then return "0" end
        return string.format("%.9g", v)
    end
    if t == "string" then
        return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"'
    end
    local parts = {}
    if v[1] ~= nil then
        for i = 1, #v do parts[#parts + 1] = encode(v[i]) end
        return "[" .. table.concat(parts, ",") .. "]"
    end
    for k, x in pairs(v) do parts[#parts + 1] = encode(tostring(k)) .. ":" .. encode(x) end
    return "{" .. table.concat(parts, ",") .. "}"
end

local function decode(s)
    local i = 1
    local function ws() i = s:find("[^ \t\r\n]", i) or #s + 1 end
    local value
    local function str()
        local out = {}
        i = i + 1
        while true do
            local c = s:sub(i, i)
            if c == "" then error("unterminated string") end
            if c == '"' then i = i + 1; return table.concat(out) end
            if c == "\\" then
                local e = s:sub(i + 1, i + 1)
                if e == "u" then out[#out + 1] = utf8.char(tonumber(s:sub(i + 2, i + 5), 16)); i = i + 6
                else out[#out + 1] = ({ n = "\n", t = "\t", r = "\r", b = "\b", f = "\f" })[e] or e; i = i + 2 end
            else out[#out + 1] = c; i = i + 1 end
        end
    end
    function value()
        ws()
        local c = s:sub(i, i)
        if c == "{" then
            local o = {}; i = i + 1; ws()
            if s:sub(i, i) == "}" then i = i + 1; return o end
            while true do
                ws(); local k = str(); ws(); i = i + 1 -- ':'
                o[k] = value(); ws()
                local d = s:sub(i, i); i = i + 1
                if d == "}" then return o end
            end
        elseif c == "[" then
            local a = {}; i = i + 1; ws()
            if s:sub(i, i) == "]" then i = i + 1; return a end
            while true do
                a[#a + 1] = value(); ws()
                local d = s:sub(i, i); i = i + 1
                if d == "]" then return a end
            end
        elseif c == '"' then return str()
        elseif s:sub(i, i + 3) == "true" then i = i + 4; return true
        elseif s:sub(i, i + 4) == "false" then i = i + 5; return false
        elseif s:sub(i, i + 3) == "null" then i = i + 4; return nil
        end
        local num = s:match("^-?[%d%.eE+-]+", i)
        if not num then error("bad json at " .. i) end
        i = i + #num
        return math.tointeger(tonumber(num)) or tonumber(num)
    end
    return value()
end

---------------------------------------------------------------- file bridge
local inOffset = 0
local function readInbox()
    local f = io.open(IN, "rb")
    if not f then return {} end
    local size = f:seek("end")
    if size < inOffset then inOffset = 0 end -- the DLL truncated it on game start
    f:seek("set", inOffset)
    local data = f:read("a") or ""
    f:close()
    local msgs, consumed = {}, 0
    for line in data:gmatch("([^\n]*)\n") do
        consumed = consumed + #line + 1
        local ok, m = pcall(decode, line)
        if ok and type(m) == "table" then msgs[#msgs + 1] = m else log("bad inbox line: " .. line:sub(1, 120)) end
    end
    inOffset = inOffset + consumed -- a partial last line waits for the next pass
    return msgs
end

local outbox = {}
local function emit(msg) outbox[#outbox + 1] = encode(msg) end
local function flush() -- one file write per tick, however many walls changed
    if #outbox == 0 then return end
    local f = io.open(OUT, "ab")
    if f then f:write(table.concat(outbox, "\n"), "\n"); f:close() end
    outbox = {}
end

---------------------------------------------------------------- game access
local function classIndex(actor)
    local name = actor:GetClass():GetFName():ToString()
    for i = 0, #CLASSES do if CLASSES[i] == name then return i end end
end

local function readFields(actor, c)
    local f = {}
    for name, kind in pairs(FIELDS[c]) do
        -- UE4SS returns an invalid UObject (not nil) for a property the class lacks; keep only the expected type
        local ok, v = pcall(function()
            local raw = actor[name]
            if kind == "s" or kind == "n" then local text = raw:ToString(); return type(text) == "string" and text or nil end
            if kind == "b" then return type(raw) == "boolean" and raw or nil end
            if type(raw) ~= "number" then return nil end
            return kind == "i" and (math.tointeger(raw) or math.floor(raw)) or raw
        end)
        if ok and v ~= nil then f[name] = v end
    end
    return f
end

local function readTransform(actor)
    local t = actor:GetTransform()
    return { t.Translation.X, t.Translation.Y, t.Translation.Z, t.Rotation.X, t.Rotation.Y, t.Rotation.Z, t.Rotation.W,
        t.Scale3D.X, t.Scale3D.Y, t.Scale3D.Z }
end

local function toTransform(x)
    return { Translation = { X = x[1], Y = x[2], Z = x[3] }, Rotation = { X = x[4], Y = x[5], Z = x[6], W = x[7] },
        Scale3D = { X = x[8], Y = x[9], Z = x[10] } }
end

-- Every live wall keyed by its save Key. FindAllOf may include subclasses, so the exact class is read per actor.
-- A frame the game is tearing down after buildWall reads zero scale; it counts as gone.
local function scan()
    local live, count = {}, 0
    for i = 0, #CLASSES do
        for _, a in ipairs(FindAllOf(CLASSES[i]) or {}) do
            if a:IsValid() and a:GetActorScale3D().X > 0.001 then
                local key = a.Key:ToString()
                local c = classIndex(a)
                if c and key ~= "" and key ~= "None" and not live[key] then
                    live[key] = { actor = a, c = c }
                    count = count + 1
                elseif c and c >= DECOR and live[key] and live[key].c == c then
                    -- a second poster/rug with one Key (we and Multivoid both spawned it): taking one down would
                    -- leave the other, so keep one
                    pcall(function() a:K2_DestroyActor() end)
                    log("removed a duplicate " .. CLASSES[c] .. " " .. key)
                end
            end
        end
    end
    return live, count
end

local function signature(s)
    local x = readTransform(s.actor)
    local f = readFields(s.actor, s.c)
    local parts = { s.c }
    for i = 1, 3 do parts[#parts + 1] = string.format("%.0f", x[i]) end
    for i = 4, 10 do parts[#parts + 1] = string.format("%.3f", x[i]) end
    local names = {}
    for k in pairs(f) do names[#names + 1] = k end
    table.sort(names)
    for _, k in ipairs(names) do
        local v = f[k]
        parts[#parts + 1] = k .. "=" .. (type(v) == "number" and string.format("%.1f", v) or tostring(v))
    end
    return table.concat(parts, "|"), x, f
end

local function pawn()
    local pc = FindFirstOf("PlayerController")
    local p = pc and pc:IsValid() and pc.Pawn
    if p and p:IsValid() and not p:GetFullName():find("/Game/maps/preLoad", 1, true) then return p end
end

local function setFields(actor, c, f)
    for name, kind in pairs(FIELDS[c]) do
        local v = f[name]
        if v ~= nil then
            local ok, err = pcall(function() actor[name] = (kind == "n") and FName(v) or v end)
            if not ok then log("set " .. name .. " failed: " .. tostring(err)) end
        end
    end
end

local function refresh(actor, c)
    if c == DECOR then pcall(function() actor:setPoster() end) elseif c == DECOR + 1 then pcall(function() actor:setSkin() end)
    elseif c == FRAME then pcall(function() actor:upd() end) else pcall(function() actor:setHealthCracks() end) end
end

local function spawn(key, c, x, f)
    local owner = pawn()
    if not owner then return nil end
    local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
    local cls = StaticFindObject(PATHS[c])
    if not cls or not cls:IsValid() then pcall(LoadAsset, PATHS[c]); cls = StaticFindObject(PATHS[c]) end -- e.g. no rug placed yet this session
    if not cls or not cls:IsValid() then log("class not loaded: " .. PATHS[c]); return nil end
    local tr = toTransform(x)
    local a = gs:BeginDeferredActorSpawnFromClass(owner, cls, tr, 1, nil)
    if not a or not a:IsValid() then log("spawn failed for " .. tostring(key)); return nil end
    if key then a.Key = FName(key) end -- set before construction finishes so the game keeps the shared Key
    setFields(a, c, f)
    gs:FinishSpawningActor(a, tr)
    return a
end

local function destroy(actor)
    pcall(function() actor:K2_DestroyActor() end)
end

---------------------------------------------------------------- sync state
local role = "host"       -- the DLL says "client" while we are a Multivoid client; anything else acts as host
local known = {}          -- host: last emitted signature; client: last host-applied state
local removed = {}        -- client: Keys the host removed; their actors may linger while the game destroys them
local pending = nil       -- client: snapshot being collected { ups = {}, ready = bool }
local stableTicks, lastCount = 0, -1
local tickNo, lastVanish = 0, -100 -- client: when a host-known wall last disappeared without the host removing it
local assetsDue = nil -- tick at which to reload custom images (debounced: one reload per burst of synced files)

-- The game loads custom images into gamemode lists once (importAssets) and placed items show an
-- image only after it is applied, so items that arrive (Multivoid) or files that arrive (Folder Sync)
-- mid-game stay blank. Each row says how one class shows its image; edit rows when the game changes.
-- set = the item's own setter (looks the image up by Filename); pick = what the texture picker calls.
local CUSTOM = {
    { class = "prop_poster_c_C", names = "filenames_posters", set = "setTex" },
    { class = "prop_rug_c_C", names = "filenames_rugs", set = "setSkin" },
    { class = "poster_c", names = "filenames_posters", set = "setPoster", onlyCustom = true },
    { class = "rug_c", names = "filenames_rugs", set = "setSkin", onlyCustom = true },
    -- FindAllOf returns subclasses too; each painting size has its own lists
    { class = "prop_picture_h_C", pick = {
        prop_picture_h_C = { "filenames_picsH", "pics_H" }, prop_picture_s_C = { "filenames_picsS", "pics_S" },
        prop_picture_t_C = { "filenames_picsT", "pics_t" }, prop_picture_v_C = { "filenames_picsV", "pics_v" } } },
}
local applied = {}    -- Key -> Filename .. "#" .. generation, so each item is applied once per reload
local generation = 0
local customChecked = false

local function indexOf(list, name)
    local at
    list:ForEach(function(i, e) if not at and e:get():ToString() == name then at = i end end)
    return at
end

-- One line at startup naming what works, so a game update shows up in the log instead of as errors.
local function checkCustom(gm)
    local ok, missing = {}, {}
    if not pcall(function() assert(gm.importAssets:IsValid()) end) then missing[#missing + 1] = "importAssets" end
    for _, row in ipairs(CUSTOM) do
        local lists = {}
        if row.names then lists[1] = row.names end
        for _, p in pairs(row.pick or {}) do lists[#lists + 1] = p[1]; lists[#lists + 1] = p[2] end
        local good = true
        for _, l in ipairs(lists) do if not pcall(function() gm[l]:ForEach(function() end) end) then good = false; missing[#missing + 1] = l end end
        row.off = not good
        if good then ok[#ok + 1] = row.class end
    end
    log("custom items: ok=" .. table.concat(ok, ",") .. " missing=" .. (#missing > 0 and table.concat(missing, ",") or "none"))
end

-- nil: the item has no dynamic material (yet); false: material without a picture; true: a picture is shown
local function shows(a)
    local ok, mat = pcall(function() return a.dynmat end)
    if not ok or not mat or not mat:IsValid() then return nil end
    local tex = false
    pcall(function() mat.TextureParameterValues:ForEach(function(_, e) if e:get().ParameterValue:IsValid() then tex = true end end) end)
    return tex
end
local tries = {} -- Key -> applies that did not show yet
-- Multivoid now and then brings a host's item without its picture name (lab, 2026-12-04: 5 of 46 runs, paintings
-- and rugs), so the host says each name and a client fills in an empty one.
local pics = { sent = {}, got = {}, resendAt = 0 }
local function applyCustomItems()
    local gm = FindFirstOf("mainGamemode_C")
    if not gm or not gm:IsValid() then return end
    if not customChecked then customChecked = true; checkCustom(gm) end
    if role ~= "client" and os.clock() >= pics.resendAt then pics.sent, pics.resendAt = {}, os.clock() + 15 end -- late joiners
    for _, row in ipairs(CUSTOM) do
        if not row.off then
            for _, a in ipairs(FindAllOf(row.class) or {}) do
                local ok, err = pcall(function()
                    if not a:IsValid() or (row.onlyCustom and not a.Custom) then return end
                    local file = a.Filename:ToString()
                    local key = a.Key:ToString()
                    if role == "client" then
                        if file == "None" and pics.got[key] then
                            file = pics.got[key]
                            a.Filename = FName(file)
                            log("item " .. key .. " gets its picture name from the host: " .. file)
                        end
                    elseif file ~= "None" and pics.sent[key] ~= file then
                        emit({ t = "pic", k = key, file = file })
                        pics.sent[key] = file
                    end
                    local stamp = file .. "#" .. generation
                    if file == "None" or applied[key] == stamp then return end
                    -- items make their material a moment after spawning; painting before that is lost
                    if shows(a) == nil and (tries[key] or 0) < 20 then tries[key] = (tries[key] or 0) + 1; return end
                    if row.set then
                        if not indexOf(gm[row.names], file) then return end -- not loaded (yet): retry next tick
                        a[row.set](a)
                    else
                        local lists = row.pick[a:GetClass():GetFName():ToString()]
                        if not lists then return end
                        local at = indexOf(gm[lists[1]], file)
                        if not at then return end
                        a:intComs_texturePickerApply(nil, gm[lists[2]][at], at - 1, FName(file))
                    end
                    -- confirm next tick that it shows; retry a few times if the game dropped it
                    if shows(a) == false and (tries[key] or 0) < 20 then tries[key] = (tries[key] or 0) + 1; return end
                    applied[key], tries[key] = stamp, nil
                end)
                if not ok then row.off = true; log("custom items: disabled " .. row.class .. ": " .. tostring(err)) end
            end
        end
    end
end

local function refreshCustomAssets()
    local gm = FindFirstOf("mainGamemode_C")
    if not gm or not gm:IsValid() then return end
    local started = os.clock()
    gm:importAssets()
    generation = generation + 1
    log(string.format("custom files reloaded in %.2fs", os.clock() - started))
end
---------------------------------------------------------------- media: TVs and internet radios
-- The host's players are the truth; everyone shows what the host shows, and a client's own change (another
-- video/song, play/pause, a seek) goes to the host as an intent, which the host applies and then broadcasts.
-- TVs share 16 global players (mediaChannel_N), so they sync per channel (with the Keys of the TVs on it); an
-- internet radio owns its player and syncs by save Key. Each game looks the file up by name in its OWN lists
-- (paths differ per PC; Folder Sync brings the file) and never opens anything that is not in them.
-- FTimespan has no reflected fields, so UE4SS can neither read nor seek media time. The game's TV menu widget
-- (gm.offlineTv) does both in Blueprint: Tick writes time/duration to Slider_playback and the time to
-- txt_playback, setPB(fraction) seeks. It is borrowed only while closed, and its `radio` is put back.
-- Radios have no such widget: their song and play/pause sync, not their position.
local VID_NAME, VID_LINK = "name_2_AFBEF17B412C528C122223A2DE2E4BF0", "link_4_B66EE4124079103E5E15E7B765EF9EDE"
local CUSTOM_RULE = "customContent_31_E7C855C54B7BC2F0865B778CB31D8ED4"
local MENU_PLAY = "BndEvt__umg_onlineRadio_Button_play_K2Node_ComponentBoundEvent_0_OnButtonClickedEvent__DelegateSignature"
local MEDIA_TOL, MEDIA_COOLDOWN, MEDIA_RESEND, MEDIA_STALE = 3.0, 10.0, 3.0, 15.0 -- seconds; media time moves in ~1 s steps
local media = { sent = {}, latest = {}, dev = {}, intents = {}, pos = {}, opened = {}, offset = nil, off = false }

local function realTime() return statics():GetRealTimeSeconds(pawn()) end

local function hasTag(actor, want)
    local found = false
    pcall(function()
        actor.Tags:ForEach(function(_, e)
            if not found and e:get():ToString() == want then found = true end
        end)
    end)
    return found
end

local function setTag(actor, want, on)
    local ok, changed = pcall(function()
        local list, present = {}, false
        actor.Tags:ForEach(function(_, e)
            local name = e:get():ToString()
            if name == want then
                present = true
                if on then list[#list + 1] = FName(name) end
            else
                list[#list + 1] = FName(name)
            end
        end)
        if on == present then return false end
        if on then list[#list + 1] = FName(want) end
        actor.Tags = list
        return true
    end)
    return ok and changed
end

-- Custom media and flag pictures do nothing unless the save's Custom Content rule is on. A client keeps its own
-- rule while in the host's world (where the host's rule applies), so the rule is lifted for one synchronous call.
local function withCustomRule(fn)
    local gi = FindFirstOf("mainGameInstance_C")
    -- Clients only. (On the host `role == "client" and ...` is false too: it used to switch the host's rule off.)
    local lift = role == "client" and gi and gi:IsValid() and gi.gameRules[CUSTOM_RULE] == false
    if lift then gi.gameRules[CUSTOM_RULE] = true end
    local ok, err = pcall(fn)
    if lift then gi.gameRules[CUSTOM_RULE] = false end
    return ok, err
end

-- A client plays in the host's world, so the host's Custom Content rule applies there: the game checks it locally
-- before flag pictures, custom media or the texture picker work. The client's own value comes back when it leaves.
local ownRule = nil
local function followHostRule(value)
    local gi = FindFirstOf("mainGameInstance_C")
    if not gi or not gi:IsValid() then return end
    if ownRule == nil then ownRule = gi.gameRules[CUSTOM_RULE] end
    if gi.gameRules[CUSTOM_RULE] ~= value then gi.gameRules[CUSTOM_RULE] = value; log("custom content rule follows the host: " .. tostring(value)) end
end
local function restoreOwnRule()
    if ownRule == nil then return end
    local gi = FindFirstOf("mainGameInstance_C")
    if gi and gi:IsValid() then gi.gameRules[CUSTOM_RULE] = ownRule; log("custom content rule back to own: " .. tostring(ownRule)) end
    ownRule = nil
end

-- A device's player, or nil. Never call into a player that is not valid: that crashes the game, pcall or not.
local function player(device)
    local ok, m = pcall(function() return device.mediaPlayer end)
    if ok and m and m:IsValid() then return m end
end

-- What peers compare: a local file's name (lists hold per-PC paths), or a stream's full URL.
local function mediaId(url)
    if url == "" then return nil end
    if url:find("^file://") then return url:match("([^/\\]+)$"), false end
    return url, true
end

local function entryId(entry)
    local link = entry[VID_LINK]:ToString()
    if link == "" then return nil end
    if link:find("^https?://") or link:find("^rtmps?://") then return link, true end
    local name = entry[VID_NAME]:ToString()
    if name ~= "" then return name, false end
    return link:match("([^/\\]+)$") or link, false
end

-- SmartTV+ plays files in smarttv_host.exe so GetUrl() stays "". When openLink recorded a vanilla entry on that
-- channel, use it while the TV is tagged SmartTV.Viewer (or for a few seconds right after openLink before tagging).
local function tvMediaId(tv, m)
    local id, isUrl = mediaId(m:GetUrl():ToString())
    if id then return id, isUrl end
    local ch = tv and tv.channel
    local rec = type(ch) == "number" and ch >= 0 and media.opened["c" .. ch]
    if rec and (hasTag(tv, "SmartTV.Viewer") or realTime() - rec.at < 4) then return rec.id, rec.isUrl end
end

local function watchTvMedia()
    local cls = StaticFindObject("/Game/objects/prop_tv2.prop_tv2_C")
    if cls and cls:IsValid() then
        local at = cls:GetAddress()
        if media.tvHooked ~= at then
            media.tvHooked = at
            media.opened = {}
            local ok, err = pcall(RegisterHook, "/Game/objects/prop_tv2.prop_tv2_C:openLink", function(self, data)
                pcall(function()
                    local tv = self:get()
                    local ch = tv and tv:IsValid() and tv.channel
                    if type(ch) ~= "number" or ch < 0 then return end
                    local id, isUrl = entryId(data:get())
                    if id and id ~= "" then media.opened["c" .. ch] = { id = id, isUrl = isUrl or false, at = realTime() } end
                end)
            end)
            if not ok then log("media: cannot watch TV openLink: " .. tostring(err)) end
        end
    end
    local stv = StaticFindObject("/Game/Mods/SmartTVPlus/ModActor.ModActor_C")
    if stv and stv:IsValid() then
        local at = stv:GetAddress()
        if media.stvHooked ~= at then
            media.stvHooked = at
            -- A stream started from SmartTV+'s own panel replaces any vanilla openLink entry on that channel.
            local function clearChannel(maybeTv)
                pcall(function()
                    local tv = maybeTv and maybeTv:get()
                    if not (tv and tv:IsValid() and type(tv.channel) == "number") then
                        local gm = FindFirstOf("mainGamemode_C")
                        tv = gm and gm:IsValid() and gm.offlineTv:IsValid() and gm.offlineTv.radio
                    end
                    if tv and tv:IsValid() and type(tv.channel) == "number" and tv.channel >= 0 then
                        media.opened["c" .. tv.channel] = nil
                    end
                end)
            end
            pcall(RegisterHook, "/Game/Mods/SmartTVPlus/ModActor.ModActor_C:STV_Request", function(_, tv) clearChannel(tv) end)
            pcall(RegisterHook, "/Game/Mods/SmartTVPlus/stv_lib.stv_lib_C:STV_Submit", function(_, tv) clearChannel(tv) end)
            pcall(RegisterHook, "/Game/Mods/SmartTVPlus/stv_lib.stv_lib_C:STV_LibRow", function(_, tv) clearChannel(tv) end)
        end
    end
end

local function findEntry(list, id, isUrl)
    local found
    list:ForEach(function(_, x)
        local v = x:get()
        if not found and (isUrl and v[VID_LINK]:ToString() or v[VID_NAME]:ToString()) == id then found = v end
    end)
    return found
end

local function withMenu(gm, tv, fn)
    local w = gm.offlineTv
    if not w:IsValid() or w:GetVisibility() ~= 1 then media.menuFor = nil; return nil end -- 1 = Collapsed: the player is not using it
    local keep = w.radio
    w.radio = tv
    local ok, a, b = pcall(fn, w)
    w.radio = keep
    if ok then return a, b end
end

-- Playing TVs only: the menu's play event (Play + setDuration) is what makes its fraction right.
-- fresh: read now, not the last reading carried forward (after the player paused or seeked, that one is wrong).
-- Third result true: the video's clock is stuck. Lab, 2026-12-04, sync off: a playing video's clock stood still for
-- 3 to 24 s several times in a few minutes, then jumped to where steady play would have brought it. A stuck
-- reading is not the position; chasing it with seeks made things worse.
local function tvPosition(gm, tv, fresh)
    if not tv.powered then return nil end
    local key = "c" .. tostring(tv.channel)
    local d, now = media.dev[key], realTime()
    if d and d.settle and now < d.settle then return nil end -- our own seek or open is still landing
    -- The one menu holds one duration; between the two halves of a seek it must stay that TV's.
    local busy = media.seeking
    if busy and now < busy.untilT and busy.key ~= key then return nil end
    -- At most one real read per TV every 3 s (the host broadcasts every 3 s); in between, the last reading plus the
    -- time since.
    local last, changed = media.pos[key], d and d.settle and d.settle - 2 or -math.huge
    if not fresh and last and last.dur and now - last.read < 3 and last.t >= changed then
        if last.stuck then return last.f, last.dur, true end
        return math.min(1, last.f + (now - last.t) / last.dur), last.dur
    end
    local function clockSecs(s)
        local a, b, c = s:match("(%d+):(%d+):(%d+)")
        if a then return tonumber(a) * 3600 + tonumber(b) * 60 + tonumber(c) end
        a, b = s:match("(%d+):(%d+)")
        if a then return tonumber(a) * 60 + tonumber(b) end
    end
    local function shown(w)
        local f = w.Slider_playback:GetValue()
        local txt = w.txt_playback:GetText():ToString()
        if txt:find("LIVE") then return nil end
        local head, tail = txt:match("^(.-)/(.*)$")
        local secs = clockSecs(head or txt)
        local dur = tail and clockSecs(tail)
        if not (dur and dur >= 1) then dur = (f > 0.01 and secs and secs >= 10) and secs / f or nil end -- duration estimate, good to ~10%
        return f, dur, secs
    end
    local w, f, dur, secs = gm.offlineTv
    if w:IsValid() and w:GetVisibility() ~= 1 then
        -- The player has the menu open: on its own TV it already shows the position. Touch nothing.
        local ok, ch = pcall(function() return w.radio.channel end)
        if ok and ch == tv.channel then f, dur, secs = shown(w) end
    else
        f, dur, secs = withMenu(gm, tv, function(w)
            -- The play button is Play + setDuration (a timespan Lua cannot build). Pressed on every read: the duration
            -- is only right once the video has opened. Callers read playing TVs only, so Play changes nothing.
            w[MENU_PLAY](w)
            w:Tick({}, 0.0)
            return shown(w)
        end)
    end
    if not f then return nil end
    media.menuFor = key
    -- Stuck: still the second it showed at the last good reading (kept: it is when the clock last moved).
    if not fresh and last and secs and last.secs == secs and last.t >= changed and now - last.t >= 1.5 then
        last.read, last.stuck = now, true
        return f, dur or last.dur, true
    end
    media.pos[key] = { f = f, dur = dur, t = now, read = now, secs = secs }
    return f, dur
end

-- What this game shows: one state per TV channel in use (with the Keys of its TVs) and one per internet radio.
local function localMedia(gm, withPosition)
    local states = {}
    for _, tv in ipairs(FindAllOf("prop_tv2_C") or {}) do
        local m = tv:IsValid() and player(tv)
        local ch = m and tv.channel
        if m and type(ch) == "number" and ch >= 0 then
            local d = "c" .. ch
            local st = states[d]
            if not st then
                local id, isUrl = tvMediaId(tv, m)
                if id then
                    local playing = m:IsPlaying()
                    local paused = m:IsPaused() or (hasTag(tv, "SmartTV.Viewer") and not playing and not (media.dev[d] and media.dev[d].ending))
                    st = { t = "media", d = d, ch = ch, id = id, u = isUrl or nil, p = playing, paused = paused, ks = {} }
                    if withPosition and st.p and not isUrl then
                        local f, dur, stuck = tvPosition(gm, tv)
                        if not stuck then st.f, st.dur = f, dur end -- no position is better than a wrong one
                    end
                    states[d] = st
                end
            end
            local k = tv.Key:ToString()
            if st and #st.ks < 8 and k ~= "" and k ~= "None" then st.ks[#st.ks + 1] = k end
        end
    end
    for _, r in ipairs(FindAllOf("prop_radio_internet_C") or {}) do
        local m = r:IsValid() and player(r)
        local id, isUrl = m and mediaId(m:GetUrl():ToString())
        if id then
            local k = r.Key:ToString()
            states["r" .. k] = { t = "media", d = "r" .. k, k = k, id = id, u = isUrl or nil, p = m:IsPlaying(), paused = m:IsPaused() }
        end
    end
    return states
end

local function hostMedia(gm, t)
    for d, st in pairs(localMedia(gm, true)) do
        local sig = st.id .. "|" .. tostring(st.p) .. "|" .. table.concat(st.ks or {}, ",")
        local last, dv = media.sent[d], media.dev[d]
        if dv and dv.hush and t < dv.hush then
            -- the one-second pause of our own seek is not a pause to pass on
        elseif not last or last.sig ~= sig or t - last.at >= MEDIA_RESEND then
            st.at = t
            emit(st)
            media.sent[d] = { sig = sig, at = t }
        end
    end
end

local function byKey(class, key)
    if not key or key == "" or key == "None" then return nil end
    for _, a in ipairs(FindAllOf(class) or {}) do if a:IsValid() and a.Key:ToString() == key then return a end end
end

-- Makes this game's device show st. Returns true once it does; on a client, also the position a player seeked to
-- (a sudden jump while in time), which the caller sends to the host instead of seeking back.
local function applyMedia(gm, st, t)
    local d = media.dev[st.d] or {}
    media.dev[st.d] = d
    local device, list
    if st.ch then
        -- Multivoid brings the channel number with the TV but not the player binding; bind (or re-tune) the TVs.
        for _, k in ipairs(st.ks or {}) do
            local tv = byKey("prop_tv2_C", k)
            if tv and (tv.channel ~= st.ch or not player(tv)) and t >= (d.tune or 0) then
                d.tune = t + 10 -- a busy channel shows the player a hint; do not repeat it every tick
                pcall(function() tv:useChannel(st.ch) end)
            end
            if tv and not device and player(tv) and tv.channel == st.ch and tv.powered then device = tv end
        end
        list = gm.tvVids
    else
        device = byKey("prop_radio_internet_C", st.k)
        list = gm.radioLinks
    end
    local m = device and player(device)
    if not m then return false end
    local curId = st.ch and tvMediaId(device, m) or mediaId(m:GetUrl():ToString())
    if curId ~= st.id then
        local entry = findEntry(list, st.id, st.u)
        if not entry then
            if d.waiting ~= st.id then d.waiting = st.id; log("media: " .. st.d .. " waits for " .. st.id) end
            return false
        end
        d.waiting = nil
        local ok, err = withCustomRule(function() device:openLink(entry, not st.p) end)
        if not ok then log("media: openLink failed: " .. tostring(err)) end
        d.settle, d.last, d.seek = t + 2, nil, nil
        log("media: " .. st.d .. " plays " .. st.id)
        return false
    end
    -- Second half of our seek (first half below): paused a tick ago, now seek and play, like the game's slider.
    if d.seek then
        local s = d.seek
        d.seek, media.seeking = nil, nil
        withMenu(gm, device, function(w) w:setPB(math.min(0.99, s.f + (t - s.t) / s.dur)) end)
        if st.p then m:Play() end
        d.cool, d.settle, d.last = t + MEDIA_COOLDOWN, t + 2, nil
        return false
    end
    if t < (d.settle or 0) then return false end -- our own seek or open is still landing
    local ahead = math.max(0, t - (st.at or t) - (media.offset or 0)) -- seconds since the sender read st.f
    if st.p ~= m:IsPlaying() then
        local known = media.pos[st.d]
        if st.p and st.f and st.ch and known and known.dur and media.menuFor == st.d then
            -- Resumed, maybe somewhere else (the menu's slider pauses while dragged): go there while still paused.
            local want = st.f + ahead / known.dur
            if (1 - want) * known.dur > MEDIA_TOL then
                withMenu(gm, device, function(w) w:setPB(want) end)
                d.cool, d.last = t + MEDIA_COOLDOWN, nil
            end
        end
        if st.p then m:Play() else m:Pause() end
        d.settle = t + 2 -- our own change: not the player's
        return false
    end
    if not (st.f and st.ch and st.p) then return true end
    local f, dur, stuck = tvPosition(gm, device)
    dur = dur or st.dur
    if not f or not dur then return false end -- cannot tell yet (menu open, or the first seconds of a video)
    -- A stuck clock right after our own seek is the seek's freeze (retried once, below); any other: wait it out.
    if stuck and not (d.from and t - d.from.t >= 4) then return false end
    d.ending = (1 - f) * dur < 5
    local want = st.f + ahead / dur
    local drift = (f - want) * dur
    -- The player seeked here when our own video jumped against real time since the last reading (a second ago).
    -- Not after our own seek/open (settle clears it), not across a pause (stale reading), not at the clip's end.
    local last = d.last
    d.last = { f = f, t = t }
    if role == "client" and not stuck and last and t - last.t < 3 and math.abs((f - last.f) * dur - (t - last.t)) > 5
        and (1 - f) * dur > 5 and (1 - last.f) * dur > 5 then return true, f end
    -- A seek can leave the video frozen where it was. Check 4 s after each seek and seek once more then, rather
    -- than waiting for the cooldown.
    local stalled = d.from and t - d.from.t >= 4 and math.abs(f * dur - d.from.pos) < 1.5
    if d.from and t - d.from.t >= 4 and not stalled then d.from = nil end -- it landed
    if stuck and not stalled then return false end
    local busy = media.seeking
    if math.abs(drift) > MEDIA_TOL and (t >= (d.cool or 0) or stalled) and (1 - want) * dur > MEDIA_TOL
        and not (busy and t < busy.untilT)
        -- the play button: this TV's duration in the menu (nil while the player has the menu open: wait)
        and withMenu(gm, device, function(w) w[MENU_PLAY](w); return true end) then
        -- First half of our seek: pause now; the next tick seeks and plays, as the game's slider does. Lab,
        -- 2026-12-04, first seek of a freshly opened video: seeking while it played froze it 11 times of 24, pausing
        -- in the same frame 4 of 12, pausing a second earlier 0 of 14.
        media.menuFor = st.d
        m:Pause()
        d.seek, media.seeking = { f = want, t = t, dur = dur }, { key = st.d, untilT = t + 3 }
        d.settle, d.hush = t + 3, t + 2.5 -- our own pause: not the player's, and not one to broadcast
        d.from = not stalled and { pos = f * dur, t = t } or nil -- one hard retry per seek
        log(string.format("media: %s %sseek %.1fs -> %.1fs", st.d, stalled and "stalled; again " or "", f * dur, want * dur))
        return false
    end
    return math.abs(drift) <= MEDIA_TOL -- a seek can stall; the host keeps a client's request until it really landed
end

local function intent(st, extra)
    local msg = { t = "media", d = st.d, ch = st.ch, k = st.k, ks = st.ks, id = st.id, u = st.u, p = st.p }
    for k, v in pairs(extra or {}) do msg[k] = v end
    -- A position ages on its way: say when it was read, in the host's clock (the host's own lines taught us its offset).
    if msg.f and media.offset then msg.at = realTime() - media.offset end
    emit(msg)
end

-- Client: follow the host, except while our own change is on its way; report what the player changed here.
local function clientMedia(gm, t)
    -- First what the player changed here since the last tick (before following the host would undo it).
    for d, cur in pairs(localMedia(gm, false)) do
        local dv = media.dev[d] or {}
        media.dev[d] = dv
        local st = media.latest[d]
        local sig = cur.id .. "|" .. tostring(cur.p)
        -- What the host shows, or is about to show at our last request: a slider drag is a pause and a resume
        -- within a second or two, faster than the host answers the pause.
        local exp = dv.expect
        local ref = exp and t < exp.untilT and exp or st
        local changed = dv.seen and dv.seen ~= sig and t >= (dv.settle or 0)
            and (cur.p or cur.paused) -- stopped but not paused: the file ended, nobody pressed anything
            and not (ref and ref.id == cur.id and ref.p == cur.p)
            and not (st and st.id ~= cur.id and dv.ending) -- a file that ended and auto-advanced: the host picks
        -- A resume says where: the menu's slider pauses while dragged, then seeks and plays.
        local tv = cur.p and cur.ch and byKey("prop_tv2_C", cur.ks[1])
        local waited = dv.resumed and dv.resumed.sig == sig
        if dv.resumed and not waited then dv.resumed = nil end -- paused again meanwhile
        if changed and tv and not waited then
            -- The slider's seek lands a moment after Play. Read in the same tick, the position was still the old one
            -- and the host undid the seek (lab, 2026-12-07, 3 runs of 3): ask two seconds later, and do not follow
            -- the host until then (below).
            dv.resumed = { sig = sig, at = t }
        elseif waited and t - dv.resumed.at < 2 then
            -- still waiting for the seek to land
        elseif changed or waited then
            dv.resumed = nil
            local f = tv and tvPosition(gm, tv, true)
            intent(cur, f and { f = f })
            dv.expect = { id = cur.id, p = cur.p, untilT = t + 5 }
            if f then dv.cool, dv.last = t + 6, nil end -- give the host time to get there before correcting
            log("media: asked host for " .. d .. " " .. sig .. (f and string.format(" at %.3f", f) or ""))
        end
        dv.seen = sig
    end
    for d, st in pairs(media.latest) do
        local dv = media.dev[d]
        local exp = dv and dv.expect
        if t - st.recv > MEDIA_STALE and not (dv and dv.seek) then -- never leave our seek's pause behind
            media.latest[d] = nil -- the host stopped sending: leave the player as it is
        -- the 3 s bound: a TV that vanished during the wait must not stop this device following the host for good
        elseif (dv and dv.resumed and t - dv.resumed.at < 3) or (exp and t < exp.untilT and not (exp.id == st.id and exp.p == st.p)) then
            -- our change has not reached the host yet; do not undo it
        else
            if dv then dv.expect = nil end
            local _, seekedTo = applyMedia(gm, st, t)
            if seekedTo then
                intent(st, { f = seekedTo })
                local dv2 = media.dev[d]
                dv2.cool, dv2.last = t + 6, nil -- give the host time to seek before correcting again
                log(string.format("media: %s asked host to seek to %.3f", d, seekedTo))
            end
        end
    end
end

-- Host: apply a client's (DLL-validated) intent until this game shows it; then broadcast at once.
local function hostIntents(gm, t)
    for d, it in pairs(media.intents) do
        local dv = media.dev[d]
        if t - it.recv > 20 and not (dv and dv.seek) then -- one retry after the seek cooldown; never mid-seek
            media.intents[d] = nil
            log("media: gave up on a client request for " .. d .. " (" .. it.id .. ")")
        elseif applyMedia(gm, it, t) then
            media.intents[d], media.sent[d] = nil, nil
            log("media: done " .. d)
        end
    end
end

local function mediaTick(t)
    local gm = FindFirstOf("mainGamemode_C")
    if media.off or not gm or not gm:IsValid() then return end
    if media.checked == nil then
        media.checked = true
        local ok = pcall(function()
            assert(gm.tvVids and gm.radioLinks and gm.offlineTv:IsValid())
            assert(StaticFindObject("/Game/textures/mediaPlayers/mediaChannel_0.mediaChannel_0"):IsValid())
        end)
        log("media sync: " .. (ok and "ok" or "off (game changed: lists, TV menu or channel players missing)"))
        if not ok then media.off = true; return end
    end
    watchTvMedia()
    if role == "client" then return clientMedia(gm, t) end
    local gi = FindFirstOf("mainGameInstance_C")
    local cc = gi and gi:IsValid() and gi.gameRules[CUSTOM_RULE] == true
    if cc ~= media.rule then log("host custom content rule: " .. tostring(cc)) end
    if t >= (media.rulesAt or 0) or cc ~= media.rule then -- on change, and every 15 s for late joiners
        media.rulesAt, media.rule = t + 15, cc
        emit({ t = "rules", cc = cc })
    end
    hostIntents(gm, t)
    hostMedia(gm, t)
end

---------------------------------------------------------------- flags
-- Multivoid sends a flag prop without its picture (`filename` sits in a save slot it does not carry), so the host
-- sends each flag's picture name and a client sends the ones it paints. setTex needs the Custom Content rule.
local flags = { sent = {}, got = {}, shown = {}, seen = {}, put = {}, hold = {}, resendAt = 0 }

local function flagTick(t)
    local gm = FindFirstOf("mainGamemode_C")
    if not gm or not gm:IsValid() then return end
    if role ~= "client" and t >= flags.resendAt then flags.sent, flags.resendAt = {}, t + 15 end -- late joiners
    for _, a in ipairs(FindAllOf("prop_flag_C") or {}) do
        if a:IsValid() then
            local k, file = a.Key:ToString(), a.filename:ToString()
            -- the player repainted it here (not us): send it, and let an older picture from the other side wait
            if flags.seen[k] and flags.seen[k] ~= file and flags.put[k] ~= file and file ~= "None" and file ~= "" then
                emit({ t = "flag", k = k, file = file })
                flags.sent[k], flags.got[k], flags.put[k], flags.hold[k] = file, nil, nil, { file = file, untilT = t + 5 }
            end
            flags.seen[k] = file
            local want = flags.got[k]
            local hold = flags.hold[k]
            if hold and (t >= hold.untilT or want == hold.file) then flags.hold[k], hold = nil, nil end
            if hold and want and want ~= hold.file then
                -- our repaint has not reached the other side yet; do not undo it
            elseif want and want ~= file then
                if indexOf(gm.filenames_flags, want) then -- else the picture has not synced yet: retry next tick
                    a.filename = FName(want)
                    flags.put[k] = want
                    withCustomRule(function() a:setTex() end)
                    log("flag " .. k .. " shows " .. want)
                end
            else
                if want then flags.got[k] = nil; if role == "client" then flags.sent[k] = file end end
                if file ~= "None" and file ~= "" then
                    if flags.sent[k] ~= file then
                        emit({ t = "flag", k = k, file = file })
                        flags.sent[k] = file
                    end
                    -- show it once per file and per reload of the custom lists (the picture may arrive later)
                    local stamp = file .. "#" .. generation
                    if flags.shown[k] ~= stamp and indexOf(gm.filenames_flags, file) then
                        withCustomRule(function() a:setTex() end)
                        flags.shown[k] = stamp
                    end
                end
            end
        end
    end
end

local kept = {}           -- client: unexplained local walls already reported

local function requirement(actor)
    local ok, v = pcall(function() return actor.requirement end)
    return ok and v or nil
end

local function applyHostState(live, m)
    local s = live[m.k]
    if s and s.c ~= m.c then destroy(s.actor); s = nil end
    if s then
        if m.x then pcall(function() s.actor:K2_SetActorTransform(toTransform(m.x), false, {}, true) end) end
        setFields(s.actor, s.c, m.f or {})
        refresh(s.actor, s.c)
    elseif m.c == FRAME and known[m.k] then
        -- a frame we knew is gone: our bricks completed it (clientTick tells the host); a late host echo must not
        -- bring the empty frame back, or the host never hears it was filled
        return
    elseif m.x then
        s = { actor = spawn(m.k, m.c, m.x, m.f or {}), c = m.c }
        if not s.actor then return end
        live[m.k] = s
    else
        return
    end
    known[m.k] = { c = m.c, f = readFields(s.actor, m.c), req = m.c == FRAME and requirement(s.actor) or nil }
end

-- Host: a client's validated intent. New frames spawn; bricks only grow; a full frame builds.
local function applyIntent(live, m)
    local s = live[m.k]
    local f = m.f or {}
    if not s then
        if (m.c == FRAME or m.c >= DECOR) and m.x then
            local a = spawn(m.k, m.c, m.x, f)
            if a then refresh(a, m.c); live[m.k] = { actor = a, c = m.c }; log("placed client " .. CLASSES[m.c] .. " " .. m.k) end
        end
        return
    end
    if s.c >= DECOR then
        if f.removed then
            -- every copy with this Key, decor or item: Multivoid may also have one, and scan() keeps one per Key
            local n, classes = 0, {}
            for _, cn in ipairs({ "poster_c", "rug_c", "prop_poster_c_C", "prop_rug_c_C" }) do
                for _, a in ipairs(FindAllOf(cn) or {}) do
                    if a:IsValid() and a.Key:ToString() == m.k then destroy(a); n = n + 1; classes[#classes + 1] = cn end
                end
            end
            live[m.k] = nil
            log("client took down " .. m.k .. " (" .. table.concat(classes, ", ") .. ")")
        end
        return
    end
    if f.health then pcall(function() s.actor.health = math.min(f.health, s.actor.maxHealth) end); refresh(s.actor, s.c) end
    if s.c == FRAME and f.bricks then
        local cur, need = s.actor.bricks, s.actor.requirement
        local merged = math.min(math.max(cur, f.bricks), need)
        if merged > cur then
            s.actor.bricks = merged
            refresh(s.actor, s.c)
            if merged >= need then
                local ok, err = pcall(function() s.actor:buildWall(false) end)
                log("frame " .. m.k .. " complete; buildWall " .. (ok and "ok" or tostring(err)))
            end
        end
    end
end

local function hostTick(live)
    for key, s in pairs(live) do
        local sig, x, f = signature(s)
        if not known[key] or known[key].sig ~= sig then
            emit({ t = "up", k = key, c = s.c, x = x, f = f })
            known[key] = { sig = sig }
        end
    end
    for key in pairs(known) do
        if not live[key] then emit({ t = "rm", k = key }); known[key] = nil end
    end
end

local function applySnapshot(live)
    local stale, total = {}, 0
    for key, s in pairs(live) do
        total = total + 1
        -- A frame or decor the host lacks may be one we placed while joining; it is proposed after this.
        if not pending.ups[key] and s.c ~= FRAME and s.c < DECOR then stale[#stale + 1] = s.actor end
    end
    if #stale > 0 and #stale * 2 > total and total > 4 then
        log("snapshot would remove " .. #stale .. " of " .. total .. " walls; keeping them (world may not be the host's)")
    else
        for _, a in ipairs(stale) do destroy(a) end
    end
    for _, m in pairs(pending.ups) do applyHostState(live, m) end
    log("snapshot applied: " .. total .. " local walls, " .. #stale .. " not on host")
end

local function clientTick(live)
    if pending then
        if pending.ready and stableTicks >= 3 then
            applySnapshot(live) -- applyHostState records every host wall in known
            pending = nil
        end
        return
    end
    -- First: a host-known wall that vanished without the host's rm was changed by our own game, a frame that got
    -- its last brick and built itself, or wet concrete that dried. For a frame, tell the host it is full so the
    -- host builds the real wall. A client never removes walls itself; the host's removal arrives as rm.
    for key, k in pairs(known) do
        if not live[key] and not removed[key] and not k.gone then
            k.gone = true
            if k.c >= DECOR then
                emit({ t = "up", k = key, c = k.c, f = { removed = true } })
                log("took down " .. key .. "; told host")
            else
                lastVanish = tickNo
            end
            if k.c == FRAME and k.req then
                emit({ t = "up", k = key, c = FRAME, f = { bricks = k.req } })
                log("frame " .. key .. " completed locally; asked host to build")
            end
        end
    end
    for key, s in pairs(live) do
        local k = known[key]
        if removed[key] then
            -- the host already removed it; the game is still tearing down our copy
        elseif not k then
            if s.c == FRAME or s.c >= DECOR then
                local _, x, f = signature(s)
                emit({ t = "up", k = key, c = s.c, x = x, f = f })
                known[key] = { c = s.c, f = f, req = s.c == FRAME and requirement(s.actor) or nil }
                log("proposed " .. CLASSES[s.c] .. " " .. key)
            elseif tickNo - lastVanish <= 10 then
                -- shortcut: a finished wall appearing right after a host-known frame or wet wall vanished is our local
                -- copy of a build the host also makes; the host's copy replaces it. Destroying may drop bricks if the
                -- Blueprint does that; verify in game.
                destroy(s.actor)
            elseif not kept[key] then
                kept[key] = true -- unexplained: keep it rather than lose a player's wall
                log("keeping local wall the host has not sent: " .. key)
            end
        else
            local f = readFields(s.actor, s.c)
            local delta = {}
            if f.bricks and k.f.bricks and f.bricks > k.f.bricks then delta.bricks = f.bricks end
            if f.health and k.f.health and math.abs(f.health - k.f.health) > 0.5 then delta.health = f.health end
            if next(delta) then
                emit({ t = "up", k = key, c = s.c, f = delta })
                for n, v in pairs(delta) do k.f[n] = v end
            end
        end
    end
end

---------------------------------------------------------------- emulator (VEmu consoles)
-- The addon DLL does the heavy part (ROM offers, video, sound, buttons). This side only tells it what the game world
-- holds: which console runs a game here, and where its picture is.
-- Never load VEmu's device classes from here: VEmu remembers the class object once, and stops seeing every console
-- in this game if that class is unloaded again (lab-vemu-start-findings.md). Finding a loaded class is safe.
local EMU_BASE = "/Game/Mods/LibretroCpp/Actors/BP_LibretroDeviceBase.BP_LibretroDeviceBase_C"
local EMU_DISPENSER = "/Game/Mods/LibretroCpp/Actors/BP_CartridgeDispenser"
local EMU_NEAR, EMU_FAR = 2500, 3000 -- distance to a TV: watching starts inside the first and stops outside the second
-- cons: the other players' running consoles by slot { tv = the TV's Key, w, h }; view: the one shown here
-- cores: the core file each console was loaded with; net: the addon's request to load my game again (see emuNet)
local emu = { sent = "", rescan = nil, roms = {}, cores = {}, hooked = nil, cons = {}, view = nil, viewSent = "", net = nil }

local function text(v) -- FName or FString property, "" when missing
    local ok, s = pcall(function() return v:ToString() end)
    return ok and type(s) == "string" and s or ""
end

-- The console's Inserted* fields are only filled when a cartridge is pushed in by hand, so the ROM file is taken
-- from the call VEmu itself listens to. Registered again if the class was reloaded (a new class object).
local function watchLoads(cls)
    local at = cls:GetAddress()
    if emu.hooked == at then return end
    emu.hooked = at
    local ok, err = pcall(RegisterHook, EMU_BASE .. ":LoadCartridge", function(self, core, rom)
        local fine, name, path, with = pcall(function() return self:get():GetFullName(), rom:get():ToString(), core:get():ToString() end)
        if fine then emu.roms[name], emu.cores[name] = path, with end
    end)
    log(ok and "emu: watching cartridge loads" or ("emu: cannot watch cartridge loads: " .. tostring(err)))
end

local function consoles()
    local cls = keep("emu class", function() return StaticFindObject(EMU_BASE) end, 2)
    if cls then watchLoads(cls) end
    local pc = cls and FindFirstOf("PlayerController")
    local out, list = {}, {}
    if pc then statics():GetAllActorsOfClass(pc, cls, out) end
    for i = 1, #out do list[i] = out[i]:get() end
    return list
end

-- VEmu rereads its ROM folder when RescanManifest is called on its dispenser class. VEmu attaches to that class up
-- to 5 s after it is loaded and a call before that does nothing, so the call is made twice, 7 s apart.
local function emuRescan(cons)
    local r = emu.rescan
    if not r or tickNo < r.due or #cons == 0 then return end -- no console here: wait (see the class note above)
    local cdo = StaticFindObject(EMU_DISPENSER .. ".Default__BP_CartridgeDispenser_C")
    if cdo and cdo:IsValid() then
        cdo:RescanManifest()
        r.calls = r.calls + 1
        log("emu: asked VEmu to reread its ROM folder")
    else
        local reg = StaticFindObject("/Script/AssetRegistry.Default__AssetRegistryHelpers")
        pcall(function()
            return reg:GetAsset({ PackageName = FName(EMU_DISPENSER), AssetName = FName("BP_CartridgeDispenser_C"),
                ObjectPath = FName(EMU_DISPENSER .. ".BP_CartridgeDispenser_C") })
        end)
    end
    if r.calls >= 2 then emu.rescan = nil else r.due = tickNo + 7 end
end

-- Puts the TV's own picture back.
local function emuStop()
    local v = emu.view
    emu.view = nil
    if not v then return end
    pcall(function()
        if not v.tv:IsValid() then return end
        local mat = v.tv.dynmat
        if mat and mat:IsValid() then
            if v.tex and v.tex:IsValid() then mat:SetTextureParameterValue(FName("tex"), v.tex) end
            for name, value in pairs(v.was) do mat:SetScalarParameterValue(FName(name), value) end
        end
        if v.tagged then setTag(v.tv, "VEmu.AVInput", false) end
    end)
end

-- Another player's console: the addon says which TV shows it. Standing near that TV asks the addon for the game;
-- it paints the pictures into a texture made here, which is kept on the TV's screen every tick (the game and VEmu
-- write the same material values).
-- shortcut: the TV shows the game whether it is switched on or not, and the sound gets quieter with distance but
-- has no direction; read the TV's power and the player's facing if that is ever wanted.
local function emuViewTick()
    local p = pawn()
    local at = p:K2_GetActorLocation()
    local best, bestD, miss = nil, nil, 0
    local bits = { [0] = 1, [1] = 2, [2] = 4, [3] = 8 }
    for owner, c in pairs(emu.cons) do
        local tv = byKey("prop_tv2_C", c.tv)
        if tv then
            local l = tv:K2_GetActorLocation()
            local d = math.sqrt((l.X - at.X) ^ 2 + (l.Y - at.Y) ^ 2 + (l.Z - at.Z) ^ 2)
            local limit = (emu.view and emu.view.owner == owner) and EMU_FAR or EMU_NEAR
            if d <= limit and (not bestD or d < bestD) then best, bestD = { owner = owner, tv = tv, c = c }, d end
        elseif c.tv ~= "" and c.tv ~= "None" and bits[owner] then
            miss = miss + bits[owner]
        end
    end
    local v = emu.view
    if v and (not best or best.owner ~= v.owner or not v.tv:IsValid() or v.tv:GetAddress() ~= best.tv:GetAddress()) then
        emuStop()
        v = nil
    end
    local tex, vol = 0, 0
    if best then
        local mat = best.tv.dynmat
        if not v then
            v = { owner = best.owner, tv = best.tv, was = {} }
            emu.view = v
            -- Tell SmartTV+ (if installed) that a console is driving this screen so it stops re-applying its channel.
            if setTag(best.tv, "VEmu.AVInput", true) then v.tagged = true end
            pcall(function() v.tex = mat:K2_GetTextureParameterValue(FName("tex")) end)
            for _, name in ipairs({ "static", "active", "disconnected" }) do
                pcall(function() v.was[name] = mat:K2_GetScalarParameterValue(FName(name)) end)
            end
            log("emu: watching the console of player " .. best.owner)
        end
        local c = best.c
        if c.w and (not (v.rt and v.rt:IsValid()) or v.w ~= c.w or v.h ~= c.h) then
            local krl = keep("krl", function() return StaticFindObject("/Script/Engine.Default__KismetRenderingLibrary") end)
            v.rt = krl:CreateRenderTarget2D(p, c.w, c.h, 2, { R = 0, G = 0, B = 0, A = 1 }, false) -- 2 = RTF_RGBA8
            v.w, v.h = c.w, c.h
        end
        if v.rt and v.rt:IsValid() then
            mat:SetTextureParameterValue(FName("tex"), v.rt)
            mat:SetScalarParameterValue(FName("static"), 0)
            mat:SetScalarParameterValue(FName("active"), 1)
            mat:SetScalarParameterValue(FName("disconnected"), 0) -- or the game's NO SIGNAL card covers the picture
            tex = v.rt:GetAddress()
        end
        vol = math.floor(math.max(0, 1 - bestD / EMU_FAR) * 20 + 0.5) / 20
    end
    local sig = (best and best.owner or -1) .. "|" .. tex .. "|" .. vol .. "|" .. miss
    if sig ~= emu.viewSent then
        emu.viewSent = sig
        emit({ t = "emuView", owner = best and best.owner or -1, tex = tex, vol = vol, miss = miss })
    end
end

-- While this player holds a seat in another player's game, the keys must not also walk the character around.
local function emuPlay(on)
    local pc, p = FindFirstOf("PlayerController"), pawn()
    if not (pc and p) then return end
    if on then p:DisableInput(pc) else p:EnableInput(pc) end
    log("emu: " .. (on and "playing along, walking controls off" or "stopped playing, walking controls back"))
end

-- True netplay: the addon asks (emuNet) for my running game to be loaded again with our own core file in place of
-- VEmu's. That file passes everything on to the real core, and lets the addon write down each frame's buttons.
-- VEmu stops for good when a load follows an eject at once, so the load waits five seconds.
local function emuNetTick(con, rom, tv)
    if emu.back and con then -- the addon saw the reloaded game run: put it back where it was
        local slot = emu.back
        emu.back = nil
        pcall(function() con:LoadState(slot, {}) end)
        log("emu: asked VEmu to load the state kept in slot " .. slot)
    end
    local n = emu.net
    if not n then return end
    if not n.con then
        if con and rom ~= "" then
            n.con, n.rom, n.tv, n.at = con, rom, tv, tickNo + 5
            -- so the game can go on where it was: VEmu writes a saved state into a slot the addon found free
            if n.keep then pcall(function() con:SaveState(n.keep, {}) end) end
            -- a console whose game a script takes out forgets its cartridge: remembered here and told again after
            -- the load, or the cartridge cannot be taken out by hand and VotV saves the console as empty
            n.had = {}
            pcall(function()
                n.had.cart, n.had.id = con.InsertedCartridge, con.InsertedRomId:ToString()
                n.had.rom, n.had.core = text(con.InsertedRomPath), text(con.InsertedCorePath)
                n.had.bad, n.had.seed = text(con.InsertedCorruptPath), con.InsertedCorruptSeed
            end)
            pcall(function() con:EjectCartridge() end)
            log("emu: netplay asked; taking the cartridge out to load it through the netplay core")
        elseif tickNo > n.by then
            emu.net = nil -- no game runs any more: the request is void
        end
    elseif tickNo >= n.at then
        emu.net = nil
        if not n.con:IsValid() then return end
        local ok, err = pcall(function() n.con:LoadCartridge(n.core, n.rom, {}) end)
        local h = n.had
        -- the core named here is the cartridge's own, not ours: a VotV save must still work without this mod
        if ok and h and h.rom and h.rom ~= "" and h.cart and h.cart:IsValid() then
            local told, why = pcall(function()
                n.con.InsertedCartridge, n.con.InsertedRomId = h.cart, FName(h.id)
                n.con.InsertedRomPath, n.con.InsertedCorePath = h.rom, h.core
                if h.seed ~= nil then n.con.InsertedCorruptPath, n.con.InsertedCorruptSeed = h.bad, h.seed end -- VEmu 1.x only
            end)
            if not told then log("emu: could not tell the console its cartridge again: " .. tostring(why)) end
        end
        pcall(function() n.con:SetPoweredOn(true) end)
        local set = n.tv ~= "" and byKey("prop_tv2_C", n.tv)
        if set then pcall(function() n.con:BindTVCord(set) end) end
        log(ok and "emu: game loaded through the netplay core" or ("emu: could not load through the netplay core: " .. tostring(err)))
    end
end

local function emuTick()
    local ok, err = pcall(emuViewTick)
    if not ok then log("emu view error: " .. tostring(err)) end
    local cons = consoles()
    local k, rom, tv, tex, core, mine = "", "", "", 0, "", nil
    for _, con in ipairs(cons) do
        if con:IsValid() and con.bCartridgeLoaded and not con.bCoreCrashed then
            local frame = con.LastFrame
            k, rom, tv = text(con.Key), text(con.InsertedRomPath), text(con.BoundTVKey)
            if rom == "" then rom = emu.roms[con:GetFullName()] or "" end
            core = emu.cores[con:GetFullName()] or text(con.InsertedCorePath)
            tex = frame:IsValid() and frame:GetAddress() or 0
            mine = con
            break -- one running console per player for now
        end
    end
    local sig = k .. "|" .. rom .. "|" .. tv .. "|" .. tex .. "|" .. core
    if sig ~= emu.sent then
        emu.sent = sig
        emit({ t = "emu", k = k, rom = rom, tv = tv, tex = tex, core = core })
    end
    emuNetTick(mine, rom, tv)
    emuRescan(cons)
end

local function tick()
    local msgs = readInbox()
    local live, count = scan()
    stableTicks = (count == lastCount) and stableTicks + 1 or 0
    lastCount = count
    for _, m in ipairs(msgs) do
        if m.t == "assets" then
            assetsDue = tickNo + 2
        elseif m.t == "media" then
            if type(m.d) == "string" and type(m.id) == "string" and pawn() then
                local t = realTime()
                m.recv = t
                if role == "client" and type(m.at) == "number" then
                    -- host state; the smallest (arrival - host time) is the clock offset plus the fastest delivery
                    media.offset = math.min(media.offset or math.huge, t - m.at)
                    media.latest[m.d] = m
                elseif role ~= "client" then
                    -- a client's request (validated by the DLL); its seek target counts from when the client read it
                    m.at = type(m.at) == "number" and math.max(t - 5, math.min(t, m.at)) or t
                    media.intents[m.d] = m
                    log(string.format("media: client asks %s %s %s%s", m.d, m.id, m.p and "play" or "pause", m.f and string.format(" at %.3f", m.f) or ""))
                end
            end
        elseif m.t == "rules" then
            if role == "client" and type(m.cc) == "boolean" then followHostRule(m.cc) end
        elseif m.t == "flag" then
            if type(m.k) == "string" and type(m.file) == "string" then flags.got[m.k] = m.file end
        elseif m.t == "pic" then
            if role == "client" and type(m.k) == "string" and type(m.file) == "string" then pics.got[m.k] = m.file end
        elseif m.t == "emuRescan" then
            emu.rescan = { due = tickNo, calls = 0 }
        elseif m.t == "emuCon" then
            if type(m.owner) == "number" then
                local old = emu.cons[m.owner] -- the picture's size stays: the addon tells it only when it changes
                emu.cons[m.owner] = m.on and type(m.tv) == "string" and { tv = m.tv, w = old and old.w, h = old and old.h } or nil
            end
        elseif m.t == "emuSize" then
            local c = emu.cons[m.owner]
            if c and type(m.w) == "number" and type(m.h) == "number" then c.w, c.h = m.w, m.h end
        elseif m.t == "emuPlay" then
            pcall(emuPlay, m.on == true)
        elseif m.t == "emuNet" then
            if type(m.core) == "string" then emu.net = { core = m.core, keep = type(m.keep) == "number" and m.keep or nil, by = tickNo + 3 } end
        elseif m.t == "emuNetBack" then
            if type(m.slot) == "number" then emu.back = m.slot end
        elseif m.t == "role" then
            pics.sent, pics.got = {}, {}
            role = m.r
            if role ~= "client" then restoreOwnRule() end
            known, removed = {}, {}
            media.latest, media.sent, media.dev, media.intents, media.pos, media.opened, media.offset, media.rulesAt = {}, {}, {}, {}, {}, {}, nil, nil
            media.seeking, media.menuFor = nil, nil
            flags.sent, flags.got, flags.shown, flags.seen, flags.put, flags.hold = {}, {}, {}, {}, {}, {}
            pending = (role == "client") and { ups = {}, ready = false } or nil
            log("role " .. tostring(role))
        elseif role == "client" then
            if m.t == "snap" then pending = { ups = {}, ready = false }
            elseif m.t == "snapEnd" then if pending then pending.ready = true end
            elseif pending then
                if m.t == "up" then pending.ups[m.k] = m elseif m.t == "rm" then pending.ups[m.k] = nil end
            elseif m.t == "up" then applyHostState(live, m)
            elseif m.t == "rm" then
                if live[m.k] then destroy(live[m.k].actor); live[m.k] = nil end
                known[m.k] = nil; removed[m.k] = true
            end
        elseif m.t == "up" then
            applyIntent(live, m)
        end
    end
    if #msgs > 0 then live = scan() end -- applying may have built or removed walls
    tickNo = tickNo + 1
    if not pawn() then return end
    if assetsDue and tickNo >= assetsDue then
        assetsDue = nil
        local ok, err = pcall(refreshCustomAssets)
        if not ok then log("custom refresh error: " .. tostring(err)) end
    end
    local ok, err = pcall(applyCustomItems)
    if not ok then log("custom items error: " .. tostring(err)) end
    if role == "client" then clientTick(live) else hostTick(live) end
    local t = realTime()
    ok, err = pcall(mediaTick, t)
    if not ok then log("media error: " .. tostring(err)) end
    ok, err = pcall(flagTick, t)
    if not ok then log("flag error: " .. tostring(err)) end
    ok, err = pcall(emuTick)
    if not ok then log("emu error: " .. tostring(err)) end
end

local slowTicks = 0
local function step()
    local started = os.clock()
    local ok, err = pcall(tick)
    if not ok then log("tick error: " .. tostring(err)) end
    pcall(flush)
    -- The tick runs on the game thread: a slow one is a hitch the player feels. Say so, but not every second.
    local took = (os.clock() - started) * 1000
    if took > 50 then
        slowTicks = slowTicks + 1
        if slowTicks <= 5 or slowTicks % 60 == 0 then log(string.format("slow tick: %.0f ms (%d so far)", took, slowTicks)) end
    end
    return false
end

-- Run strictly on the game thread: UE4SS's LoopAsync shares the Lua VM with ExecuteInGameThread
-- without a lock, which corrupts the Lua stack and process heap when ticks overlap.
-- Register once at load time (never mutate UE4SS's delayed-action vector from inside a callback).
if LoopInGameThreadWithDelay then
    LoopInGameThreadWithDelay(1000, step)
else
    log("LoopInGameThreadWithDelay unavailable; falling back to LoopAsync")
    local busy = false
    LoopAsync(1000, function()
        if not busy then
            busy = true
            ExecuteInGameThread(function() step(); busy = false end)
        end
        return false
    end)
end

-- Lab only: VOTV_BUILD_SYNC_TEST loads selftest.lua (not shipped), which runs commands from tools/test-build-sync.ps1.
if os.getenv("VOTV_BUILD_SYNC_TEST") then
    BuildSyncInternals = {
        DIR = DIR, CLASSES = CLASSES, FRAME = FRAME, log = log, scan = scan, readFields = readFields,
        readTransform = readTransform, spawn = spawn, pawn = pawn, encode = encode, decode = decode,
        status = function() return role, pending ~= nil end,
        customReloaded = function() generation = generation + 1 end, -- lab: selftest reloaded the lists itself
        player = player, mediaId = mediaId, tvPosition = tvPosition, withMenu = withMenu,
        media = media, -- lab: probes set media.off to test the game's player without the sync touching it
        FindAllOf = FindAllOf, FindFirstOf = FindFirstOf, -- lab: the test's steps must not hitch the game either
        emu = emu, -- lab: the emulator tests read what is watched here
    }
    local here = (debug.getinfo(1, "S").source:match("^@(.*[\\/])") or "")
    local ok, err = pcall(dofile, here .. "selftest.lua")
    log(ok and "selftest loaded" or ("selftest failed to load: " .. tostring(err)))
end

log("Build Sync " .. VERSION .. " loaded; bridge " .. DIR)
