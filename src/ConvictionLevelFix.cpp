// ConvictionLevelFix - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe 1.04).
//
// Fixes level bugs in the Deniable Ops modes (Hunter, Last Stand, Face-Off, Infiltration). The fixes
// are a per-map list in the INI ([<MapName>] sections), applied by actor name every time a map has
// applied its game mode, so new fixes need no code:
//   Silence  the actor's ambient sound (AmbientPlaySound / AmbientStopSound) is cleared and stopped:
//            Mafia Club section 5's mattresses play the story mode's women (moans, coughs) though the
//            women only exist in co-op story.
//   Move     the actors are moved by an offset: spawners whose weapon templates sit inside the map
//            (Mafia Club section 4's frag grenade in a wall) get them moved out of sight.
//   Disable  the actors are disabled the way the game disables actors of other modes.
//   Block    AI access nodes are made not crossable (AccessNode::SetCrossable, as level scripts do):
//            story doorways that are walls in Deniable Ops still let guards path through them.
//
// How the game works (see notes\level-fixes.md):
//   AEchelonLevelInfo vtable 0x1000FB4 slot +0x554 (0x594270) applies the game mode: every actor's
//   Availability is checked against mode [GameInfo+0x3FC] (0 SP, 1 Hunter, 2 co-op story, 3 Last
//   Stand, 4 Face-Off, 5 Infiltration), then the renderer mask is set. LoadMap calls it before the
//   level's checkpoint baseline is taken, so what this mod changes there is part of the baseline.
//   Actors are found with StaticFindObject (0x44E286) inside LevelInfo's outer. Property offsets come
//   from the UProperty objects (offset at +0x44, checked against Location 0x94 / Rotation 0xA0).
//   SetLocation is done like USEQJobSetLocation (0x8AC004); StopSound like USEQJobStopSound
//   (0x8ACF7D): GetEngine()->[+0x48] audio, vfunc +0x74(actor, sound, fade, 0).
//   Disable clears the mode's Availability bit (+0x140, bit per 0x7E07F6) so later mode passes keep
//   the actor off, then runs the game's disable (0x4CC86B) if the actor is still enabled (+0xA8 & 2).
//   Block calls AEAccessNode::SetCrossable(0) (0x86CB0E, used by USEQJobSetCrossable 0x85C7D8).
// Co-op: both PCs run the whole simulation (lockstep). The fixes depend only on the map, the mode and
// the INI (synced from the host), so both PCs apply the same ones at the same point of the load.
// Every address is checked against its expected bytes first; on any mismatch nothing is patched.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scc.h"

using scc::g_log;
using scc::IsGameProcess;
using scc::OpenLog;
using scc::Log;
using scc::CheckBytes;

namespace {

// ---------------------------------------------------------------------------------------------
// Game addresses (Conviction_game.exe, image base 0x400000, no ASLR)
// ---------------------------------------------------------------------------------------------
constexpr DWORD VT_LevelInfo = 0x01000FB4;     // AEchelonLevelInfo
constexpr DWORD SLOT_ApplyMode = 0x554;
constexpr DWORD FN_ApplyMode = 0x00594270;     // void __thiscall(levelInfo)
constexpr DWORD FN_FindObject = 0x0044E286;    // UObject* __cdecl(UClass*, UObject* outer, const char*, int exact)
constexpr DWORD FN_NameStr = 0x0045BBCC;       // const char* __thiscall(nameTable, int index)
constexpr DWORD VA_NameTable = 0x014180B0;
constexpr DWORD FN_GetEngine = 0x00792C63;     // UGameEngine* __cdecl()
constexpr DWORD FN_SetLocation = 0x007E1252;   // __thiscall(actor, const FVector*, int)
constexpr DWORD FN_ActorMoved = 0x0084B330;    // __cdecl(actor)
constexpr DWORD G_NetSession = 0x0142DFC4;     // != 0: networked lockstep session
constexpr DWORD FN_ActorDisable = 0x004CC86B;  // __thiscall(actor, 0)
constexpr DWORD FN_SetCrossable = 0x0086CB0E;  // __thiscall(accessNode, int)
constexpr DWORD VT_AccessNode = 0x010DD6E4;    // AEAccessNode

constexpr DWORD OBJ_Outer = 0x18;
constexpr DWORD OBJ_Name = 0x20;
constexpr DWORD OBJ_Class = 0x24;
constexpr DWORD FIELD_Super = 0x28;            // UStruct super
constexpr DWORD PROP_Offset = 0x44;
constexpr DWORD ACTOR_Availability = 0x140;
constexpr DWORD ACTOR_Flags = 0xA8;            // & 2: enabled
constexpr DWORD NODE_Crossable = 0x3F8;        // & 1
constexpr DWORD LI_GameInfo = 0x7FC;
constexpr DWORD GI_Mode = 0x3FC;
constexpr DWORD ACTOR_Location = 0x94;
constexpr DWORD ACTOR_Rotation = 0xA0;
constexpr DWORD ACTOR_Physics = 0x29C;
constexpr DWORD ENG_Audio = 0x48;
constexpr DWORD VSLOT_Moved = 0xE0;            // actor, after a location change
constexpr DWORD VSLOT_PhysTeleport = 0xBC;     // physics object, (1)
constexpr DWORD VSLOT_StopSound = 0x74;        // audio, (actor, sound, float fade, 0)

struct Sig {
    DWORD va;
    const char* hex;
    const char* what;
};

const Sig kSigs[] = {
    {FN_ApplyMode, "53 55 56 57 8B F1 8B 86 FC 07 00 00 33 ED 3B C5 6A 06 5B 74 25 0F B6 98 FC 03 00 00 8D BE 2C 10 00 00",
     "LevelInfo apply game mode (+0x7FC game info, +0x3FC mode)"},
    {0x005942AA, "E8 B4 E9 1F 00 8B 10 8B C8 FF 92 C0 01 00 00 50 53 E8 69 49 23 00", "SetCurrentGameMode call"},
    {FN_FindObject, "55 8B EC 51 33 C0 83 7D 0C FF 57 0F 94 C0", "StaticFindObject"},
    {FN_NameStr, "55 8B EC 56 8B F1 EB 08 6A 00 FF 15 2C 93 F2 00", "FName -> string"},
    {0x0045BBE7, "A1 7C 80 41 01", "GNames"},
    {FN_GetEngine, "83 3D 78 21 3A 01 00 75 09 A1 70 23", "GetEngine"},
    {FN_SetLocation, "53 56 8B 74 24 0C 57 6A 01 FF 74 24", "Actor SetLocation"},
    {FN_ActorMoved, "8B 44 24 04 FF B0 60 03 00 00 E8 59", "actor moved (zone update)"},
    {0x008AC00E,
     "6A 00 8D 46 3C 50 E8 39 52 F3 FF 8B 4E 38 8B 01 FF 90 E0 00 00 00 FF 76 38 E8 04 F3 F9 FF 8B 46 38 83 B8 9C 02 "
     "00 00 00 59 74 10 8B 88 9C 02 00 00 8B 01 6A 01 FF 90 BC 00 00 00",
     "USEQJobSetLocation: SetLocation, vfunc +0xE0, moved, physics +0x29C vfunc +0xBC(1)"},
    {0x008ACF8C, "E8 D2 5C EE FF D9 46 40 8B 40 48 8B 10 6A 00 51 D9 1C 24 FF 76 3C 8B C8 FF 76 38 FF 52 74",
     "USEQJobStopSound: engine +0x48 audio, vfunc +0x74"},
    {0x004CD13A,
     "56 8B F1 E8 F3 55 0C 00 66 F7 80 0C 07 00 00 00 80 74 23 FF 74 24 08 8D 8E 40 01 00 00 E8 9A 36 31 00 85 C0 6A "
     "00 8B CE 74 07 E8 BD FE FF FF EB 05 E8 FB F6 FF FF",
     "actor mode check: Availability +0x140, enable / disable (0x4CC86B)"},
    {0x007E07F6,
     "0F B6 44 24 04 83 E8 00 74 36 48 74 2C 48 74 22 48 74 18 48 74 0E 48 74 05 33 C0 40 EB 27 8B 01 D1 E8 EB 1E 8B "
     "01 C1 E8 05 EB 17 8B 01 C1 E8 02 EB 10 8B 01 C1 E8 04 EB 09 8B 01 C1 E8 03 EB 02 8B 01 83 E0 01",
     "Availability bit per mode"},
    {FN_ActorDisable, "55 8B EC 51 51 53 57 33 DB 8B F9 39 5F 30", "actor disable"},
    {0x004CC8EE, "83 A7 A8 00 00 00 FD", "actor disable: clears +0xA8 bit 2"},
    {FN_SetCrossable, "55 8B EC 83 EC 10 53 56 57 33 FF 39 7D 08 8B F1 74 12", "AccessNode SetCrossable"},
    {0x0086CB35, "8B 86 F8 03 00 00 83 E0 01", "AccessNode m_bCrossable +0x3F8"},
    {0x0085C7DB, "8B 4E 38 85 C9 74 0C 8B 46 3C 83 E0 01 50 E8 20 03 01 00", "USEQJobSetCrossable -> SetCrossable"},
};

// Availability bit of each game mode (0x7E07F6).
constexpr int kAvailBit[6] = {0, 3, 4, 2, 5, 1};

// ---------------------------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------------------------
constexpr int kMaxNames = 32;
constexpr int kMaxFixes = 64;

enum Action { A_Silence, A_Move, A_Disable, A_Block, A_Count };
const char* const kActionName[] = {"Silence", "Move", "Disable", "Block"};

struct Fix {
    char map[48];
    Action action;
    float d[3];
    int n;
    char names[kMaxNames][64];
    DWORD modes;  // bit per game mode
};

struct Config {
    bool log = true;
    int nFixes = 0;
};
Config g_cfg;
Fix g_fixes[kMaxFixes];  // zero-initialised: stays out of the file
char g_dir[MAX_PATH];
char g_ini[MAX_PATH];

constexpr DWORD kDeniableOps = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5);

// "<action> [args] name name ...", optional "@1345" game modes:
//   Silence / Disable / Block names, Move dx dy dz names.
bool ParseFix(const char* map, char* line, Fix* f) {
    memset(f, 0, sizeof(*f));
    strncpy_s(f->map, map, _TRUNCATE);
    f->modes = kDeniableOps;
    char* ctx = nullptr;
    char* tok = strtok_s(line, " \t,", &ctx);
    if (!tok) return false;
    int nums = 0;
    int a = 0;
    while (a < A_Count && _stricmp(tok, kActionName[a])) ++a;
    if (a == A_Count) return false;
    f->action = static_cast<Action>(a);
    if (f->action == A_Move) nums = 3;
    for (int i = 0; i < nums; ++i) {
        tok = strtok_s(nullptr, " \t,", &ctx);
        if (!tok) return false;
        f->d[i] = static_cast<float>(atof(tok));
    }
    while ((tok = strtok_s(nullptr, " \t,", &ctx)) != nullptr) {
        if (tok[0] == '@') {
            f->modes = 0;
            for (char* m = tok + 1; *m; ++m)
                if (*m >= '0' && *m <= '5') f->modes |= 1u << (*m - '0');
            continue;
        }
        if (f->n < kMaxNames) strncpy_s(f->names[f->n++], tok, _TRUNCATE);
    }
    return f->n > 0;
}

void LoadConfig() {
    g_cfg.log = GetPrivateProfileIntA("MAIN", "Log", 1, g_ini) != 0;
    g_cfg.nFixes = 0;
    static char sections[8192], body[16384];
    if (!GetPrivateProfileSectionNamesA(sections, sizeof(sections), g_ini)) return;
    for (const char* sec = sections; *sec; sec += strlen(sec) + 1) {
        if (!_stricmp(sec, "MAIN")) continue;
        if (!GetPrivateProfileSectionA(sec, body, sizeof(body), g_ini)) continue;
        for (char* kv = body; *kv; kv += strlen(kv) + 1) {
            char* eq = strchr(kv, '=');
            if (!eq || kv[0] == ';') continue;
            char line[1024];
            strncpy_s(line, eq + 1, _TRUNCATE);
            if (g_cfg.nFixes >= kMaxFixes) break;
            if (ParseFix(sec, line, &g_fixes[g_cfg.nFixes]))
                ++g_cfg.nFixes;
            else
                Log("[%s] %.*s: not understood, skipped", sec, static_cast<int>(eq - kv), kv);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Game calls (__thiscall called through __fastcall with a dummy edx)
// ---------------------------------------------------------------------------------------------
using ApplyModeFn = void(__fastcall*)(BYTE* li, void*);
using FindObjectFn = BYTE*(__cdecl*)(void* cls, void* outer, const char* name, int exact);
using NameStrFn = const char*(__fastcall*)(void* table, void*, int index);
using GetEngineFn = BYTE*(__cdecl*)();
using SetLocationFn = void(__fastcall*)(BYTE* actor, void*, const float* loc, int);
using ActorMovedFn = void(__cdecl*)(BYTE* actor);
using VoidFn = void(__fastcall*)(BYTE* obj, void*);
using IntArgFn = void(__fastcall*)(BYTE* obj, void*, int);
using StopSoundFn = void(__fastcall*)(BYTE* audio, void*, BYTE* actor, BYTE* sound, float fade, int);

ApplyModeFn g_origApplyMode = nullptr;

template <class T>
T& At(BYTE* p, DWORD off) {
    return *reinterpret_cast<T*>(p + off);
}

template <class Fn>
Fn VCall(BYTE* obj, DWORD slot) {
    return reinterpret_cast<Fn>((*reinterpret_cast<DWORD**>(obj))[slot / 4]);
}

BYTE* Find(void* outer, const char* name) {
    return reinterpret_cast<FindObjectFn>(FN_FindObject)(nullptr, outer, name, 0);
}

const char* NameOf(BYTE* obj, char* out, size_t n) {
    DWORD fname = At<DWORD>(obj, OBJ_Name);
    const char* s = reinterpret_cast<NameStrFn>(FN_NameStr)(*reinterpret_cast<void**>(VA_NameTable), nullptr,
                                                           static_cast<int>(fname & 0x7FFFF));
    DWORD num = fname >> 19;
    if (num) snprintf(out, n, "%s_%lu", s ? s : "?", num - 1);
    else strncpy_s(out, n, s ? s : "?", _TRUNCATE);
    return out;
}

bool Networked() { return *reinterpret_cast<volatile DWORD*>(G_NetSession) != 0; }

bool NameIs(BYTE* obj, const char* name) {
    char buf[64];
    return obj && !_stricmp(NameOf(obj, buf, sizeof(buf)), name);
}

bool IsA(BYTE* obj, const char* clsName) {
    BYTE* cls = At<BYTE*>(obj, OBJ_Class);
    for (int i = 0; cls && i < 32; ++i, cls = At<BYTE*>(cls, FIELD_Super))
        if (NameIs(cls, clsName)) return true;
    return false;
}

// ---------------------------------------------------------------------------------------------
// Property offsets
// ---------------------------------------------------------------------------------------------
int g_offPlay = -1, g_offStop = -1;
int g_availOk = 0;  // 0 not checked, 1 Availability at +0x140, -1 not

DWORD PropOffset(const char* path) {
    BYTE* p = Find(nullptr, path);
    return p ? At<DWORD>(p, PROP_Offset) : 0;
}

bool FindOffsets() {
    if (g_offPlay > 0) return true;
    DWORD loc = PropOffset("Engine.Actor.Location"), rot = PropOffset("Engine.Actor.Rotation");
    if (loc != ACTOR_Location || rot != ACTOR_Rotation) {
        Log("UProperty offset field check failed (Location %lX, Rotation %lX); Silence disabled", loc, rot);
        return false;
    }
    DWORD play = PropOffset("Engine.Actor.AmbientPlaySound"), stop = PropOffset("Engine.Actor.AmbientStopSound");
    if (play < 0x28 || play > 0x2000 || stop < 0x28 || stop > 0x2000 || play == stop) {
        Log("Actor.AmbientPlaySound / AmbientStopSound not found (%lX, %lX); Silence disabled", play, stop);
        return false;
    }
    g_offPlay = static_cast<int>(play);
    g_offStop = static_cast<int>(stop);
    Log("Actor.AmbientPlaySound +0x%X, AmbientStopSound +0x%X", g_offPlay, g_offStop);
    return true;
}

bool AvailabilityOk() {
    if (!g_availOk) {
        DWORD loc = PropOffset("Engine.Actor.Location"), av = PropOffset("Engine.Actor.Availability");
        g_availOk = loc == ACTOR_Location && av == ACTOR_Availability ? 1 : -1;
        if (g_availOk < 0) Log("Actor.Availability not at +0x140 (%lX); Disable off", av);
    }
    return g_availOk > 0;
}

// ---------------------------------------------------------------------------------------------
// Fixes
// ---------------------------------------------------------------------------------------------
// Actors this mod moved and where it put them: ApplyMode can run more than once for a level, and an
// actor already where this mod put it is not moved again.
constexpr int kMaxMoved = 256;
struct Moved {
    BYTE* actor;
    float at[3];
};
Moved g_moved[kMaxMoved];
int g_nMoved = 0;

bool AlreadyMoved(BYTE* a) {
    const float* l = reinterpret_cast<const float*>(a + ACTOR_Location);
    for (int i = 0; i < g_nMoved; ++i)
        if (g_moved[i].actor == a && !memcmp(g_moved[i].at, l, sizeof(g_moved[i].at))) return true;
    return false;
}

void DoMove(BYTE* a, const float* d, const char* name) {
    if (AlreadyMoved(a)) {
        Log("  %s: already moved", name);
        return;
    }
    const float* l = reinterpret_cast<const float*>(a + ACTOR_Location);
    float to[3] = {l[0] + d[0], l[1] + d[1], l[2] + d[2]};
    float from[3] = {l[0], l[1], l[2]};
    reinterpret_cast<SetLocationFn>(FN_SetLocation)(a, nullptr, to, 0);
    VCall<VoidFn>(a, VSLOT_Moved)(a, nullptr);
    reinterpret_cast<ActorMovedFn>(FN_ActorMoved)(a);
    if (BYTE* phys = At<BYTE*>(a, ACTOR_Physics)) VCall<IntArgFn>(phys, VSLOT_PhysTeleport)(phys, nullptr, 1);
    static int s_next = 0;
    Moved& m = g_moved[s_next];
    s_next = (s_next + 1) % kMaxMoved;
    if (g_nMoved < kMaxMoved) ++g_nMoved;
    m.actor = a;
    memcpy(m.at, l, sizeof(m.at));
    Log("  %s: (%.0f %.0f %.0f) -> (%.0f %.0f %.0f)", name, from[0], from[1], from[2], l[0], l[1], l[2]);
}

void DoSilence(BYTE* a, const char* name) {
    if (!FindOffsets()) return;
    BYTE* play = At<BYTE*>(a, g_offPlay);
    At<BYTE*>(a, g_offPlay) = nullptr;
    At<BYTE*>(a, g_offStop) = nullptr;
    if (!play) {
        Log("  %s: no ambient sound", name);
        return;
    }
    BYTE* eng = reinterpret_cast<GetEngineFn>(FN_GetEngine)();
    BYTE* audio = eng ? At<BYTE*>(eng, ENG_Audio) : nullptr;
    if (audio) VCall<StopSoundFn>(audio, VSLOT_StopSound)(audio, nullptr, a, play, 0.0f, 0);
    Log("  %s: ambient sound cleared%s", name, audio ? " and stopped" : "");
}

void DoDisable(BYTE* a, int mode, const char* name) {
    if (!AvailabilityOk()) return;
    if (!IsA(a, "Actor")) {
        Log("  %s: not an actor", name);
        return;
    }
    At<DWORD>(a, ACTOR_Availability) &= ~(1u << kAvailBit[mode]);
    if (!(At<DWORD>(a, ACTOR_Flags) & 2)) {
        Log("  %s: already disabled", name);
        return;
    }
    reinterpret_cast<IntArgFn>(FN_ActorDisable)(a, nullptr, 0);
    Log("  %s: disabled%s", name, At<DWORD>(a, ACTOR_Flags) & 2 ? " (still flagged enabled)" : "");
}

void DoBlock(BYTE* a, const char* name) {
    if (*reinterpret_cast<DWORD*>(a) != VT_AccessNode) {
        Log("  %s: not an access node", name);
        return;
    }
    if (!(At<DWORD>(a, NODE_Crossable) & 1)) {
        Log("  %s: already blocked", name);
        return;
    }
    reinterpret_cast<IntArgFn>(FN_SetCrossable)(a, nullptr, 0);
    Log("  %s: %s", name, At<DWORD>(a, NODE_Crossable) & 1 ? "still crossable" : "blocked");
}

void ApplyFixes(BYTE* li) {
    BYTE* gi = At<BYTE*>(li, LI_GameInfo);
    if (!gi) return;
    int mode = gi[GI_Mode];
    BYTE* outer = At<BYTE*>(li, OBJ_Outer);
    BYTE* pkg = outer;
    while (pkg && At<BYTE*>(pkg, OBJ_Outer)) pkg = At<BYTE*>(pkg, OBJ_Outer);
    if (!pkg) return;
    char map[64];
    NameOf(pkg, map, sizeof(map));
    Log("Map %s, mode %d%s", map, mode, Networked() ? ", networked" : "");
    if (mode < 0 || mode > 5) return;
    for (int i = 0; i < g_cfg.nFixes; ++i) {
        const Fix& f = g_fixes[i];
        if (_stricmp(f.map, map) || !(f.modes & (1u << mode))) continue;
        Log(" %s", kActionName[f.action]);
        for (int k = 0; k < f.n; ++k) {
            BYTE* a = Find(outer, f.names[k]);
            if (!a || At<BYTE*>(a, OBJ_Outer) != outer) {
                Log("  %s: not found", f.names[k]);
                continue;
            }
            __try {
                switch (f.action) {
                    case A_Silence: DoSilence(a, f.names[k]); break;
                    case A_Move: DoMove(a, f.d, f.names[k]); break;
                    case A_Disable: DoDisable(a, mode, f.names[k]); break;
                    case A_Block: DoBlock(a, f.names[k]); break;
                    default: break;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Log("  %s: exception, skipped", f.names[k]);
            }
        }
    }
}

void __fastcall Hook_ApplyMode(BYTE* li, void*) {
    g_origApplyMode(li, nullptr);
    if (!li || *reinterpret_cast<DWORD*>(li) != VT_LevelInfo) return;
    __try {
        ApplyFixes(li);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("Exception applying level fixes");
    }
}

// ---------------------------------------------------------------------------------------------
// Install
// ---------------------------------------------------------------------------------------------
int g_installed = 0;  // 0 not tried, 1 hooked, -1 unsupported build

bool Install() {
    if (g_installed) return g_installed > 0;
    g_installed = -1;
    if (GetModuleHandleA(nullptr) != reinterpret_cast<HMODULE>(0x400000)) {
        Log("Unexpected image base; disabled");
        return false;
    }
    bool ok = true;
    for (const Sig& s : kSigs) {
        if (!CheckBytes(s.va, s.hex)) {
            Log("Signature mismatch at %08lX (%s)", s.va, s.what);
            ok = false;
        }
    }
    if (!ok) return false;
    DWORD cur = *reinterpret_cast<DWORD*>(VT_LevelInfo + SLOT_ApplyMode);
    if (cur != FN_ApplyMode) Log("LevelInfo +0x554 already hooked (%08lX); chaining", cur);
    g_origApplyMode = reinterpret_cast<ApplyModeFn>(cur);
    scc::PatchLock lock;
    if (!scc::PatchSlot(VT_LevelInfo, SLOT_ApplyMode, reinterpret_cast<void*>(&Hook_ApplyMode))) return false;
    g_installed = 1;
    return true;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(module);
    if (!IsGameProcess()) return TRUE;

    GetModuleFileNameA(module, g_dir, MAX_PATH);
    if (char* slash = strrchr(g_dir, '\\')) *slash = '\0';
    snprintf(g_ini, sizeof(g_ini), "%s\\ConvictionLevelFix.ini", g_dir);
    g_cfg.log = GetPrivateProfileIntA("MAIN", "Log", 1, g_ini) != 0;
    if (g_cfg.log) g_log = OpenLog(g_dir, "ConvictionLevelFix");
    LoadConfig();
    Log("ConvictionLevelFix loaded: %d fixes", g_cfg.nFixes);
    if (Install())
        Log("Hook installed");
    else
        Log("Unsupported game build; nothing was changed");
    return TRUE;
}

// Re-reads the fix list (called by Conviction.Sync on the game thread, outside a running co-op match).
// New fixes apply from the next map load. Log is start-up only. Returns 1.
extern "C" __declspec(dllexport) int __cdecl ConvictionReload() {
    if (!g_dir[0]) return 1;
    bool log = g_cfg.log;
    LoadConfig();
    g_cfg.log = log;
    Log("Settings reloaded (Conviction.Sync): %d fixes", g_cfg.nFixes);
    return 1;
}
