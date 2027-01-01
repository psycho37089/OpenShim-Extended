-- CRSkirmish: aiCore for OpenShim's native single-player skirmish (OpenShim #1227).
--
-- OpenShim loads a stock strategy map (multstNN.bzn, MultSTMission) offline, spawns
-- the AI team's Recycler and runs its native AIP. When CR is installed, OpenShim
-- also serves Scripts/multstNN.lua (a stub that calls CRSkirmish.Install) to the
-- mission, so aiCore drives that AI team on top of the AIP. Without CR, nothing
-- here runs and the skirmish stays native-AIP only.
--
-- Modes, from openshim.ini [Skirmish] AiMode (OpenShim reads the same key):
--   "aip":             native AIP only; aiCore stays off.
--   "units" (default): the native AIP builds; aiCore only manages the units
--                      (tactical squads, special weapons, combat layer).
--   "full":            OpenShim sets no AIP; aiCore builds and manages
--                      everything (base, outposts, defenses, production, attacks).
--
-- Every AI team OpenShim spawns gets its own aiCore team. Team model
-- (OpenShim 1.1.0.152+): numeric team numbers - [Skirmish] Ai1..Ai4 hold the
-- GROUP number of the first AI and of the extra AI slots (0 = off); the engine
-- teams are fixed: first AI = 2, extra slot 0/1/2 = 3/4/5. Per-slot keys:
-- Ai2Difficulty/Ai3Difficulty/Ai4Difficulty (0..4) and Ai2Mode/Ai3Mode/Ai4Mode
-- (aip | units | full; absent or invalid follows AiMode). A team in mode
-- "aip" gets no aiCore team (the native AIP runs it). Legacy keys are still
-- read: Ai2 = "ally"/"enemy" (+ Ai2Team) enables the extra slot.
-- OpenShim sets the alliances; aiCore picks enemies by alliance.
--
-- Single player only: Install does nothing in a network game.
local aiCore = require("aiCore")
local okExu, exu = pcall(require, "exu")
if not okExu or type(exu) ~= "table" then exu = nil end
local okDiff, DiffUtils = pcall(require, "DiffUtils")
if not okDiff then DiffUtils = nil end

local CRSkirmish = {}

CRSkirmish.Mode = "units"
local MODES = { aip = true, units = true, full = true }

local function ReadFile(path)
    if io and type(io.open) == "function" then
        local f = io.open(path, "rb")
        if f then
            local text = f:read("*a")
            f:close()
            return text
        end
    end
    local okLib, bzfile = pcall(require, "bzfile")
    if okLib and bzfile and type(bzfile.Open) == "function" then
        local ok, text = pcall(function()
            local h = bzfile.Open(path, "r")
            if not h then return nil end
            local chunks = {}
            while true do
                local chunk = h:Read(65536)
                if not chunk or chunk == "" then break end
                chunks[#chunks + 1] = chunk
            end
            h:Close()
            return table.concat(chunks)
        end)
        if ok then return text end
    end
    return nil
end

-- One key from an INI text: the first `key = value` inside [section]
-- (case-insensitive, `;` comments stripped). Exposed for the spec.
function CRSkirmish.IniValue(text, section, key)
    if type(text) ~= "string" then return nil end
    local inSection = false
    section, key = string.lower(section), string.lower(key)
    for line in string.gmatch(text .. "\n", "([^\r\n]*)\r?\n") do
        line = string.gsub(line, ";.*$", "")
        local name = string.match(line, "^%s*%[([^%]]+)%]")
        if name then
            inSection = string.lower(name) == section
        elseif inSection then
            local k, v = string.match(line, "^%s*([^=]-)%s*=%s*(.-)%s*$")
            if k and string.lower(k) == key then return v end
        end
    end
    return nil
end

-- openshim.ini text (<game>\openshim\ first, then the legacy root), or nil.
local function ReadIni()
    local okLib, bzfile = pcall(require, "bzfile")
    local root = (okLib and bzfile and bzfile.GetWorkingDirectory and bzfile.GetWorkingDirectory()) or "."
    for _, rel in ipairs({ "\\openshim\\openshim.ini", "\\openshim.ini" }) do
        local text = ReadFile(root .. rel)
        if text then return text end
    end
    return nil
end

-- [Skirmish] AiMode.
function CRSkirmish.ModeFromIni(text)
    local mode = string.lower(CRSkirmish.IniValue(text, "Skirmish", "AiMode") or "")
    return MODES[mode] and mode or "units"
end

-- Extra AI slots: ini keys Ai2/Ai3/Ai4 -> engine teams 3/4/5.
local EXTRA_KEYS = { "Ai2", "Ai3", "Ai4" }
local EXTRA_DIFF_KEYS = { "Ai2Difficulty", "Ai3Difficulty", "Ai4Difficulty" }
local EXTRA_MODE_KEYS = { "Ai2Mode", "Ai3Mode", "Ai4Mode" }

local function InIni(text, key)
    return CRSkirmish.IniValue(text, "Skirmish", key)
end

local function IniInt(text, key)
    local v = tonumber(InIni(text, key) or "")
    return v and math.floor(v) or nil
end

-- First AI engine team (shim skirmish.cpp aiTeam: 2..15, default 2).
local function FirstAiTeam(text)
    local t = IniInt(text, "AiTeam")
    if not t or t < 2 or t > 15 then t = 2 end
    return t
end

-- Engine team of extra slot i (1..3 -> keys Ai2/Ai3/Ai4), or nil when off.
-- Numeric group number > 0 = on (team 2 + i); the legacy words "ally"/"enemy"
-- are on too, and for slot 1 they name Ai2Team (default 3 unless taken).
local function ExtraTeamOf(text, i, aiTeam)
    local v = string.lower(InIni(text, EXTRA_KEYS[i]) or "")
    if v == "" then return nil end
    if i == 1 and (v == "ally" or v == "enemy") then
        local t = IniInt(text, "Ai2Team")
        if not t or t < 2 or t > 15 or t == aiTeam then
            t = (aiTeam == 3) and 4 or 3
        end
        return t
    end
    if v == "ally" or v == "enemy" then return 2 + i end
    local n = tonumber(v)
    if n and n > 0 then return 2 + i end
    return nil
end

-- The AI teams OpenShim spawns, resolved as skirmish.cpp LoadConfig does:
-- first AI = engine team AiTeam (2..15, default 2); extra slot i (Ai2/Ai3/Ai4
-- on) = engine team 2 + i (3/4/5); legacy Ai2 = "ally"/"enemy" (+ Ai2Team)
-- still names an extra team. TeamsFromIni keeps the old (aiTeam, ai2Team)
-- shape: ai2Team is the FIRST active extra team, nil when no extra is on.
-- text may be nil (defaults).
function CRSkirmish.TeamsFromIni(text)
    local aiTeam = FirstAiTeam(text)
    return aiTeam, ExtraTeamOf(text, 1, aiTeam)
end

-- Every engine team an AI slot can own: { [team] = true }.
function CRSkirmish.AiSlotsFromIni(text)
    local out = {}
    local aiTeam = FirstAiTeam(text)
    out[aiTeam] = true
    for i = 1, 3 do
        local t = ExtraTeamOf(text, i, aiTeam)
        if t then out[t] = true end
    end
    return out
end

-- team -> mode ("aip" | "units" | "full"). AiMode for the first AI, Ai2Mode /
-- Ai3Mode / Ai4Mode for extra slots 0/1/2 (absent or invalid follows AiMode).
function CRSkirmish.ModesFromIni(text)
    local out = {}
    local first = CRSkirmish.ModeFromIni(text)
    local aiTeam = FirstAiTeam(text)
    out[aiTeam] = first
    for i = 1, 3 do
        local t = ExtraTeamOf(text, i, aiTeam)
        if t then
            local m = string.lower(InIni(text, EXTRA_MODE_KEYS[i]) or "")
            out[t] = MODES[m] and m or first
        end
    end
    return out
end

-- team -> difficulty 0..4 from AiDifficulty (first AI) and
-- Ai2Difficulty/Ai3Difficulty/Ai4Difficulty for the extra slots 0/1/2. A team
-- without a valid difficulty key is left out (game difficulty).
function CRSkirmish.DifficultiesFromIni(text)
    local out = {}
    local aiTeam = FirstAiTeam(text)
    local function add(team, diffKey)
        local d = tonumber(InIni(text, diffKey) or "")
        if team and d and d >= 0 and d <= 4 then out[team] = math.floor(d) end
    end
    add(aiTeam, "AiDifficulty")
    for i = 1, 3 do
        local t = ExtraTeamOf(text, i, aiTeam)
        if t then add(t, EXTRA_DIFF_KEYS[i]) end
    end
    return out
end

-- [Skirmish] AiWreckers: 0 = the AI never builds Day Wreckers. Absent = on.
function CRSkirmish.WreckersFromIni(text)
    local v = tonumber(CRSkirmish.IniValue(text, "Skirmish", "AiWreckers") or "")
    return v == nil or v ~= 0
end

local FACTION_BY_PREFIX = {
    a = aiCore.Factions.NSDF,
    s = aiCore.Factions.CCA,
    c = aiCore.Factions.CRA,
    b = aiCore.Factions.BDOG,
}

-- Off in "units" mode: the native AIP owns production and base building.
local PRODUCTION_KEYS = { "autoBuild", "manageBase", "manageFactories", "manageConstructor" }

-- "full": the whole aiCore brain. Defaults leave squads/attacks (autoManage),
-- paratroopers and wreckers off, so a lone skirmish team turns them on here.
local FULL_CONFIG = {
    autoBuild = true,
    manageBase = true,
    manageFactories = true,
    manageConstructor = true,
    manageTacticalOrders = true,
    autoManage = true,              -- squads, attack waves, unit roles, retreat
    requireConstructorFirst = true, -- as the CR missions: a Constructor before units
    enableParatroopers = true,
    paratrooperChance = 20,
    -- 1.1.0.312: DiffUtils sets paratrooperInterval = 0 on Easy/Very Easy
    -- (paratroopers off there) and aiCore reads Lua 0 as truthy, so with the
    -- chance turned on above it dropped 3-8 soldiers EVERY FRAME (785 sssold
    -- in 30 s, 2026-12-31). Always give the drop a real interval.
    paratrooperInterval = 600,
    paratrooperFirstDelay = 300,
    enableWreckers = true,
    dynamicDefense = true,          -- towers/power where attacks reach the base
    forwardOutposts = true,         -- fortified point toward the enemy base
}
local FULL_STRATEGY = "Balanced"  -- aiCore rotates strategies from here every 180 s
local PERIMETER_POWERS, PERIMETER_TOWERS = 2, 2

-- teams: team -> { faction, odf, perimeterPending }. Scans keep running for
-- SCAN_WINDOW s after the first team so a second AI is picked up too.
local SCAN_WINDOW = 30.0
local S = {
    teams = {}, ready = false, nextScan = 0, firstAt = nil,
    difficulty = {}, modes = { [2] = "units" }, allowed = { [2] = true },
    fogHorizon = nil, nextFogCheck = 0.0, fogClampLogged = false,
}

local function Log(msg) print("[CRSkirmish] " .. msg) end

-- Campaign missions run Environment.lua, which clamps its final fog range to
-- the terrain horizon. Native skirmish maps do not start that system, so keep
-- their map fog from extending past the terrain renderer's VisibilityRange.
local function ReadTerrainFogHorizon()
    if type(GetMapTRNFilename) ~= "function" or type(OpenODF) ~= "function"
        or type(GetODFFloat) ~= "function" then
        return nil
    end

    local okName, name = pcall(GetMapTRNFilename)
    if not okName or type(name) ~= "string" or name == "" then return nil end
    local okTrn, trn = pcall(OpenODF, name)
    if not okTrn or not trn then return nil end

    local okRange, range = pcall(GetODFFloat, trn, "NormalView", "VisibilityRange", 0)
    if okRange then
        range = tonumber(range)
        if range and range > 1.0 then return range end
    end

    -- Match Environment.lua's fallback for maps without VisibilityRange.
    local okFog, fogEnd = pcall(GetODFFloat, trn, "NormalView", "FogEnd", 0)
    if okFog then
        fogEnd = tonumber(fogEnd)
        if fogEnd and fogEnd > 1.0 then return fogEnd end
    end
    return nil
end

local function ClampFogToTerrainHorizon()
    local now = (type(GetTime) == "function" and tonumber(GetTime())) or 0.0
    if now < S.nextFogCheck then return false end
    S.nextFogCheck = now + 1.0

    if not S.fogHorizon then
        S.fogHorizon = ReadTerrainFogHorizon()
    end
    local horizon = S.fogHorizon
    if not horizon or not exu or type(exu.GetFog) ~= "function"
        or type(exu.SetFog) ~= "function" then
        return false
    end

    local okFog, fog = pcall(exu.GetFog)
    if not okFog or type(fog) ~= "table" then return false end
    local r, g, b = tonumber(fog.r), tonumber(fog.g), tonumber(fog.b)
    local start = tonumber(fog.fogStart or fog.start)
    local ending = tonumber(fog.fogEnd or fog["end"])
    if not r or not g or not b or not start or not ending or ending <= horizon then
        return false
    end

    -- Preserve the ramp's shape while making the terrain cutoff fully fogged.
    local clampedStart = math.min(horizon * 0.99, start * horizon / ending)
    local okSet = pcall(exu.SetFog, r, g, b, clampedStart, horizon)
    if not okSet then return false end
    if not S.fogClampLogged then
        Log(string.format("fog end %.1f m exceeds terrain horizon %.1f m; clamped", ending, horizon))
        S.fogClampLogged = true
    end
    return true
end

local function OdfName(h)
    local odf = GetOdf and GetOdf(h)
    if type(odf) ~= "string" then return nil end
    return string.lower(odf)
end

-- The configured AI teams (S.allowed: AiTeam, and Ai2Team when a second AI is
-- on; a map's other pre-placed AI teams stay out) that own a non-human
-- Recycler and are not yet active, with their
-- faction from the ODF prefix (avrecy/svrecy/cvrecy/bvrecy). OpenShim spawns them
-- during native Init.
local function FindNewAiTeams()
    local found, seen = {}, {}
    for h in AllCraft() do
        local team = GetTeamNum(h)
        if S.allowed[team] and not S.teams[team] and not seen[team]
            and GetClassLabel(h) == "recycler" and not aiCore.IsHumanCraft(h) then
            local odf = OdfName(h)
            local faction = odf and FACTION_BY_PREFIX[odf:sub(1, 1)]
            if faction then
                seen[team] = true
                found[#found + 1] = { team = team, faction = faction, odf = odf }
            end
        end
    end
    table.sort(found, function(a, b) return a.team < b.team end)
    return found
end

-- 1.1.0.314 (user 2026-01-01): the difficulty row is a COST dial only. AI
-- strategy (unit caps, scavenger counts, paratroopers, wreckers, zeal,
-- tactical/strategic profiles, chance and upgrade timers) belongs to the AI
-- MODE (Dynamic / Advanced), never to the difficulty. DiffUtils'
-- ApplyAiCoreDifficulty writes all of it per difficulty, so right after it
-- this re-applies the neutral (Medium) profile, leaving the difficulty only
-- the cost/economy fields (resourceBoost + the boost's level scaling).
local NEUTRAL_STRATEGY_KEYS = {
    "pilotZeal", "thumperChance", "fieldChance", "doubleWeaponChance", "howitzerChance",
    "upgradeInterval", "wreckerInterval", "pilotTopoff", "sniperTimeout", "flankFormationRushChance",
    "scavengerCount", "minScavengers",
    "tacticalRecomputeInterval", "tacticalThreatPriority", "tacticalDistancePriority",
    "tacticalDefendBuildingsPriority", "tacticalAttackEnemyBasePriority", "tacticalPersistencePriority",
    "tacticalScriptedPriority", "tacticalMinMatchingForceRatio", "tacticalMaxMatchingForceRatio",
    "tacticalBuildingDefenseForceMin", "tacticalBuildingDefenseForceMax", "tacticalThreatRadius",
    "tacticalGoalRadius", "tacticalMinSquadUnits", "tacticalMaxSquadUnits", "tacticalDefenseBias",
    "tacticalRelaxationCycles", "tacticalRelaxationStep", "tacticalRelaxationCoefficient",
    "strategicFsmInterval", "strategicPressureThreshold", "strategicSiegeTime",
    "strategicRecoverScrapRatio", "strategicAttackRatio", "strategicRecoverRatio",
    "buildAccountBias", "buildAccountSpendDecay", "buildAccountSpendScale",
    "scrapHotspotInterval", "scrapHotspotMinValue", "scrapHotspotBattleWeight", "scrapHotspotSiloValue",
    "scrapHotspotSiloDropoffDistance", "scrapDenyRadius", "scrapHotspotExtraScavengerValue",
    "scrapHotspotExtraScavengerStep", "scrapHotspotMaxExtraScavengers",
    "unitCaps", "slotCaps", "buildingCaps",
    "enableWreckers", "enableParatroopers", "paratrooperChance", "paratrooperInterval",
    "sniperTraining", "sniperStealth",
}

local function ApplyNeutralStrategy(t)
    if not (DiffUtils and DiffUtils.Get) then return end
    local base = DiffUtils.Get(2) -- Medium: the neutral strategy profile
    if type(base) ~= "table" then return end
    for _, key in ipairs(NEUTRAL_STRATEGY_KEYS) do
        if base[key] ~= nil then t:SetConfig(key, base[key]) end
    end
end

local function Activate(team, faction, odf)
    local mode = (S.modes and S.modes[team]) or CRSkirmish.Mode
    if mode == "aip" then
        -- The native AIP owns this team; no aiCore team.
        S.teams[team] = { faction = faction, odf = odf, perimeterPending = false, mode = mode }
        Log(string.format("team %d aiCore off (mode aip: native plan)", team))
        return
    end
    local t = aiCore.AddTeam(team, faction)
    local level = S.difficulty[team]
    if level ~= nil and DiffUtils and DiffUtils.ApplyAiCoreDifficulty then
        DiffUtils.ApplyAiCoreDifficulty(t, "enemy", team, level)
    end
    ApplyNeutralStrategy(t)
    -- 1.1.0.317 (user 2026-01-01: "have the AI build more scavengers i dont
    -- want it to starve for scrap. apply it to both modes"): scavenger floor
    -- of 8 on the neutral profile (Medium gives scavengerCount 4,
    -- unitCaps.scavenger 5). unitCaps is copied - the Medium table is shared.
    do
        local cfg = t.Config
        if cfg then
            local caps = cfg.unitCaps
            if type(caps) == "table" and (tonumber(caps.scavenger) or 0) < 8 then
                local copy = {}
                for k, v in pairs(caps) do copy[k] = v end
                copy.scavenger = 8
                t:SetConfig("unitCaps", copy)
            end
            if (tonumber(cfg.scavengerCount) or 0) < 8 then t:SetConfig("scavengerCount", 8) end
            if (tonumber(cfg.minScavengers) or 0) < 4 then t:SetConfig("minScavengers", 4) end
        end
    end
    -- The difficulty's only remaining dial: the resource boost level (its
    -- amount/interval scale with the enemy/timer multipliers); nil = game.
    t.resourceBoostLevel = level
    local entry = { faction = faction, odf = odf, perimeterPending = false, mode = mode }
    if mode == "full" then
        t:SetStrategy(FULL_STRATEGY)
        for key, value in pairs(FULL_CONFIG) do t:SetConfig(key, value) end
        -- Economy first, as the native AIPs do: turrets and scouts wait for the
        -- neutral strategy profile (Medium) set by ApplyNeutralStrategy.
        t:SetConfig("minScavengers", (t.Config and t.Config.scavengerCount) or 4)
        -- Power and towers face the enemy base; planned once the Recycler is down.
        entry.perimeterPending = true
    else
        for _, key in ipairs(PRODUCTION_KEYS) do t:SetConfig(key, false) end
    end
    -- Last: the difficulty (Hard and up) and FULL_CONFIG both turn wreckers on.
    if not S.wreckers then
        t:SetConfig("enableWreckers", false)
        t:SetConfig("enableArmorySuicide", false)
    end
    S.teams[team] = entry
    Log(string.format("aiCore team %d faction %d (%s), mode %s, difficulty %s%s", team, faction, odf or "?",
        mode, level ~= nil and tostring(level) or "game", S.wreckers and "" or ", no wreckers"))
end

local function AnyAiCoreMode()
    local any = false
    for _, m in pairs(S.modes or {}) do
        if m ~= "aip" then any = true end
    end
    return any
end

function CRSkirmish.Update()
    ClampFogToTerrainHorizon()
    if not AnyAiCoreMode() then return end
    local now = GetTime()
    if (not S.ready or now - (S.firstAt or now) < SCAN_WINDOW) and now >= S.nextScan then
        S.nextScan = now + 1.0
        local found = FindNewAiTeams()
        for _, f in ipairs(found) do Activate(f.team, f.faction, f.odf) end
        if #found > 0 then
            aiCore.Bootstrap()
            S.ready = true
            S.firstAt = S.firstAt or now
        end
    end
    if not S.ready then return end
    for team, entry in pairs(S.teams) do
        if entry.perimeterPending then
            local recycler = GetRecyclerHandle(team)
            local t = aiCore.ActiveTeams and aiCore.ActiveTeams[team]
            if t and IsValid(recycler) and IsDeployed(recycler) then
                entry.perimeterPending = false
                t:PlanDefensivePerimeter(PERIMETER_POWERS, PERIMETER_TOWERS)
                Log(string.format("team %d defensive perimeter planned", team))
            end
        end
    end
    aiCore.Update()
end

function CRSkirmish.AddObject(h)
    if S.ready then aiCore.AddObject(h) end
end

function CRSkirmish.DeleteObject(h)
    if S.ready then aiCore.DeleteObject(h) end
end

function CRSkirmish.Save()
    return { teams = S.teams, ready = S.ready, mode = CRSkirmish.Mode, modes = S.modes, difficulty = S.difficulty },
        S.ready and aiCore.Save() or nil
end

function CRSkirmish.Load(state, aiData)
    state = type(state) == "table" and state or {}
    S.teams = type(state.teams) == "table" and state.teams or {}
    if state.aiTeam then  -- saves from the single-team version
        S.teams[state.aiTeam] = { faction = state.faction, perimeterPending = state.perimeterPending == true }
    end
    S.difficulty = type(state.difficulty) == "table" and state.difficulty or S.difficulty
    S.modes = type(state.modes) == "table" and state.modes or S.modes
    for team in pairs(S.teams) do S.allowed[team] = true end
    S.nextScan, S.firstAt = 0, nil
    CRSkirmish.Mode = state.mode or CRSkirmish.Mode
    for team in pairs(S.teams) do
        if not S.modes[team] then S.modes[team] = CRSkirmish.Mode end
    end
    S.ready = state.ready == true and aiData ~= nil
    if S.ready then
        aiCore.Load(aiData)
        S.firstAt = -SCAN_WINDOW  -- no new teams after a load
    else
        S.teams = {}
    end
end

-- Defines the mission callbacks. Called once from a multstNN.lua stub.
-- mode: optional override (tests); otherwise [Skirmish] AiMode.
-- iniText: optional openshim.ini text (tests); otherwise read from disk.
function CRSkirmish.Install(mode, iniText)
    if type(IsNetGame) == "function" and IsNetGame() then
        Log("network game: not installed")
        return false
    end
    local ini = iniText or ReadIni()
    CRSkirmish.Mode = (mode and MODES[mode]) and mode or (ini and CRSkirmish.ModeFromIni(ini)) or "units"
    S.difficulty = ini and CRSkirmish.DifficultiesFromIni(ini) or {}
    S.wreckers = ini and CRSkirmish.WreckersFromIni(ini) or true
    S.modes = {}
    local slots = ini and CRSkirmish.AiSlotsFromIni(ini) or nil
    if slots then
        local first = CRSkirmish.Mode
        if mode and MODES[mode] then
            -- explicit override (tests) applies to every slot
            for team in pairs(slots) do S.modes[team] = first end
        else
            S.modes = CRSkirmish.ModesFromIni(ini)
            for team in pairs(slots) do S.modes[team] = S.modes[team] or first end
        end
    else
        S.modes = { [2] = CRSkirmish.Mode }
        slots = { [2] = true }
    end
    -- Only teams aiCore actually runs are scanned; a team in mode "aip" keeps
    -- the native plan and gets no aiCore team.
    S.allowed = {}
    for team in pairs(slots) do
        if S.modes[team] ~= "aip" then S.allowed[team] = true end
    end
    function Start() ClampFogToTerrainHorizon() end
    function Update() CRSkirmish.Update() end
    function AddObject(h) CRSkirmish.AddObject(h) end
    function DeleteObject(h) CRSkirmish.DeleteObject(h) end
    function Save() return CRSkirmish.Save() end
    function Load(state, aiData) CRSkirmish.Load(state, aiData) end
    local parts = {}
    for team in pairs(S.allowed) do parts[#parts + 1] = team .. ":" .. tostring(S.modes[team]) end
    table.sort(parts)
    Log("installed, AI mode " .. CRSkirmish.Mode .. (mode and "" or (" (" .. table.concat(parts, ", ") .. ")")))
    return true
end

return CRSkirmish
