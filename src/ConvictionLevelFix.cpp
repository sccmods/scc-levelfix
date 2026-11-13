// ConvictionLevelFix - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe 1.04).
//
// Fixes level bugs in the Deniable Ops modes (Hunter, Last Stand, Face-Off, Infiltration). The fixes
// are a per-map list in the INI ([<MapName>] sections), applied by actor name every time a map has
// applied its game mode, so new fixes need no code:
//   Silence  the actor's ambient sound (AmbientPlaySound / AmbientStopSound) is cleared and stopped:
//            Mafia Club section 5's mattresses play the story mode's women (moans, coughs) though the
//            women only exist in co-op story.
//   Move     the actors are moved by an offset: Mafia Club section 4's Hunter spawner keeps its
//            weapon templates (guns + a frag grenade) at floor height inside a wall instead of above
//            the ceiling like every other spawner's.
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

constexpr DWORD OBJ_Outer = 0x18;
constexpr DWORD OBJ_Name = 0x20;
constexpr DWORD PROP_Offset = 0x44;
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
};

// ---------------------------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------------------------
constexpr int kMaxNames = 32;
constexpr int kMaxFixes = 64;

enum Action { A_Silence, A_Move };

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

// "Silence name name ..." / "Move dx dy dz name name ...", optional "@1,3,4,5" game modes.
bool ParseFix(const char* map, char* line, Fix* f) {
    memset(f, 0, sizeof(*f));
    strncpy_s(f->map, map, _TRUNCATE);
    f->modes = kDeniableOps;
    char* ctx = nullptr;
    char* tok = strtok_s(line, " \t,", &ctx);
    if (!tok) return false;
    int nums = 0;
    if (!_stricmp(tok, "Silence")) {
        f->action = A_Silence;
    } else if (!_stricmp(tok, "Move")) {
        f->action = A_Move;
        nums = 3;
    } else {
        return false;
    }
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

// ---------------------------------------------------------------------------------------------
// Property offsets
// ---------------------------------------------------------------------------------------------
int g_offPlay = -1, g_offStop = -1;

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
        Log(" %s", f.action == A_Silence ? "Silence" : "Move");
        for (int k = 0; k < f.n; ++k) {
            BYTE* a = Find(outer, f.names[k]);
            if (!a || At<BYTE*>(a, OBJ_Outer) != outer) {
                Log("  %s: not found", f.names[k]);
                continue;
            }
            __try {
                if (f.action == A_Silence) DoSilence(a, f.names[k]);
                else DoMove(a, f.d, f.names[k]);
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
