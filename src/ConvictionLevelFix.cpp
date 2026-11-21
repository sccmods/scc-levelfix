// ConvictionLevelFix - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe retail
// 1.04 and the Ubisoft Connect 2015 build; addresses in comments are retail).
//
// Fixes level bugs, mostly in the Deniable Ops modes (Hunter, Last Stand, Face-Off, Infiltration). The
// fixes are a per-map list in the INI ([<MapName>] sections), applied by actor name every time a map
// has applied its game mode, so new fixes need no code:
//   Silence  the actor's ambient sound (AmbientPlaySound / AmbientStopSound) is cleared and stopped:
//            Mafia Club section 5's mattresses play the story mode's women (moans, coughs) though the
//            women only exist in co-op story.
//   Move     the actors are moved by an offset: spawners whose weapon templates sit inside the map
//            (Mafia Club section 4's frag grenade in a wall) get them moved out of sight. A baked mesh
//            is moved too (overlapping copies that z-fight are lifted apart).
//   Disable  the actors are disabled the way the game disables actors of other modes.
//   Block    AI access nodes are made not crossable (AccessNode::SetCrossable, as level scripts do):
//            story doorways that are walls in Deniable Ops still let guards path through them.
//   Hide     the actors are hidden like USEQJobSetHide does; a baked mesh is taken out of the
//            renderer's grid: doubled meshes that z-fight, props left floating where what they sit on
//            only exists in another mode.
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
//   Hide calls USEQJobSetHide's per-actor step (0x8ABB05, (actor, 1)). Most static meshes are no
//   actors at run time: they are baked into Lead3DEngine GeomNodes, found by name with the exported
//   ResourceDB::GetGeomNode (key: CRC of "<package>.<actor>", null context matches on the CRC).
//   A node is hidden with HGrid::RemoveNode (grid at node +0x44, cleared by the removal) and moved
//   by its matrix translation (+0xA0) and GeomNode::ForceRelocation, which rebuilds its bounds.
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
// Game addresses (Conviction_game.exe, image base 0x400000, no ASLR): scc::VA(retail 1.04,
// Ubisoft Connect 2015). 0 on any other build.
// ---------------------------------------------------------------------------------------------
const DWORD VT_LevelInfo = scc::VA(0x01000FB4, 0x01000FEC);     // AEchelonLevelInfo
constexpr DWORD SLOT_ApplyMode = 0x554;
const DWORD FN_ApplyMode = scc::VA(0x00594270, 0x0059475B);     // void __thiscall(levelInfo)
const DWORD FN_FindObject = scc::VA(0x0044E286, 0x0044EAE1);    // UObject* __cdecl(UClass*, UObject* outer, const char*, int exact)
const DWORD FN_NameStr = scc::VA(0x0045BBCC, 0x0045C373);       // const char* __thiscall(nameTable, int index)
const DWORD VA_NameTable = scc::VA(0x014180B0, 0x01419170);
const DWORD FN_GetEngine = scc::VA(0x00792C63, 0x00792ECC);     // UGameEngine* __cdecl()
const DWORD FN_SetLocation = scc::VA(0x007E1252, 0x007E16F6);   // __thiscall(actor, const FVector*, int)
const DWORD FN_ActorMoved = scc::VA(0x0084B330, 0x0084B533);    // __cdecl(actor)
const DWORD G_NetSession = scc::VA(0x0142DFC4, 0x0142F084);     // != 0: networked lockstep session
const DWORD FN_ActorDisable = scc::VA(0x004CC86B, 0x004CCC37);  // __thiscall(actor, 0)
const DWORD FN_SetCrossable = scc::VA(0x0086CB0E, 0x0086CDA4);  // __thiscall(accessNode, int)
const DWORD VT_AccessNode = scc::VA(0x010DD6E4, 0x010DD77C);    // AEAccessNode
const DWORD FN_SetHide = scc::VA(0x008ABB05, 0x008ABF2C);       // __stdcall(actor, int hide), ecx unused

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

// Expected bytes at each address. ubi / ubiHex: the Ubisoft Connect address, and its bytes where they
// differ from retail (call targets, globals; null = the same bytes).
struct Sig {
    DWORD va, ubi;
    const char* hex;
    const char* ubiHex;
    const char* what;
};

const Sig kSigs[] = {
    {0x00594270, 0x0059475B,
     "53 55 56 57 8B F1 8B 86 FC 07 00 00 33 ED 3B C5 6A 06 5B 74 25 0F B6 98 FC 03 00 00 8D BE 2C 10 00 00", nullptr,
     "LevelInfo apply game mode (+0x7FC game info, +0x3FC mode)"},
    {0x005942AA, 0x00594795, "E8 B4 E9 1F 00 8B 10 8B C8 FF 92 C0 01 00 00 50 53 E8 69 49 23 00",
     "E8 32 E7 1F 00 8B 10 8B C8 FF 92 C0 01 00 00 50 53 E8 60 48 23 00", "SetCurrentGameMode call"},
    // Ubisoft: a near copy follows at 0x44EB44 (one more argument): the longer pattern tells them apart.
    {0x0044E286, 0x0044EAE1, "55 8B EC 51 33 C0 83 7D 0C FF 57 0F 94 C0",
     "55 8B EC 51 33 C0 83 7D 0C FF 57 0F 94 C0 6A 00 6A 00 8B F8 F7 D8 1B C0 F7 D0 23 45 0C 89 45 FC 8D 45 10 50 "
     "8D 45 FC 50 E8 ?? ?? ?? ?? 83 C4 10 85 C0 75 04 33 C0 EB 28",
     "StaticFindObject"},
    {0x0045BBCC, 0x0045C373, "55 8B EC 56 8B F1 EB 08 6A 00 FF 15 2C 93 F2 00", nullptr, "FName -> string"},
    {0x0045BBE7, 0x0045C38E, "A1 7C 80 41 01", "A1 3C 91 41 01", "GNames"},
    {0x00792C63, 0x00792ECC, "83 3D 78 21 3A 01 00 75 09 A1 70 23", "83 3D 38 32 3A 01 00 75 09 A1 2C 34", "GetEngine"},
    {0x007E1252, 0x007E16F6, "53 56 8B 74 24 0C 57 6A 01 FF 74 24", nullptr, "Actor SetLocation"},
    {0x0084B330, 0x0084B533, "8B 44 24 04 FF B0 60 03 00 00 E8 59", "8B 44 24 04 FF B0 60 03 00 00 E8 B2",
     "actor moved (zone update)"},
    {0x008AC00E, 0x008AC435,
     "6A 00 8D 46 3C 50 E8 39 52 F3 FF 8B 4E 38 8B 01 FF 90 E0 00 00 00 FF 76 38 E8 04 F3 F9 FF 8B 46 38 83 B8 9C 02 "
     "00 00 00 59 74 10 8B 88 9C 02 00 00 8B 01 6A 01 FF 90 BC 00 00 00",
     "6A 00 8D 46 3C 50 E8 B6 52 F3 FF 8B 4E 38 8B 01 FF 90 E0 00 00 00 FF 76 38 E8 E0 F0 F9 FF 8B 46 38 83 B8 9C 02 "
     "00 00 00 59 74 10 8B 88 9C 02 00 00 8B 01 6A 01 FF 90 BC 00 00 00",
     "USEQJobSetLocation: SetLocation, vfunc +0xE0, moved, physics +0x29C vfunc +0xBC(1)"},
    {0x008ACF8C, 0x008AD3A0, "E8 D2 5C EE FF D9 46 40 8B 40 48 8B 10 6A 00 51 D9 1C 24 FF 76 3C 8B C8 FF 76 38 FF 52 74",
     "E8 27 5B EE FF D9 46 40 8B 40 48 8B 10 6A 00 51 D9 1C 24 FF 76 3C 8B C8 FF 76 38 FF 52 74",
     "USEQJobStopSound: engine +0x48 audio, vfunc +0x74"},
    {0x004CD13A, 0x004CD506,
     "56 8B F1 E8 F3 55 0C 00 66 F7 80 0C 07 00 00 00 80 74 23 FF 74 24 08 8D 8E 40 01 00 00 E8 9A 36 31 00 85 C0 6A "
     "00 8B CE 74 07 E8 BD FE FF FF EB 05 E8 FB F6 FF FF",
     "56 8B F1 E8 9B 57 0C 00 66 F7 80 0C 07 00 00 00 80 74 23 FF 74 24 08 8D 8E 40 01 00 00 E8 72 37 31 00 85 C0 6A "
     "00 8B CE 74 07 E8 BD FE FF FF EB 05 E8 FB F6 FF FF",
     "actor mode check: Availability +0x140, enable / disable (0x4CC86B)"},
    {0x007E07F6, 0x007E0C9A,
     "0F B6 44 24 04 83 E8 00 74 36 48 74 2C 48 74 22 48 74 18 48 74 0E 48 74 05 33 C0 40 EB 27 8B 01 D1 E8 EB 1E 8B "
     "01 C1 E8 05 EB 17 8B 01 C1 E8 02 EB 10 8B 01 C1 E8 04 EB 09 8B 01 C1 E8 03 EB 02 8B 01 83 E0 01",
     nullptr, "Availability bit per mode"},
    {0x004CC86B, 0x004CCC37, "55 8B EC 51 51 53 57 33 DB 8B F9 39 5F 30", nullptr, "actor disable"},
    {0x004CC8EE, 0x004CCCBA, "83 A7 A8 00 00 00 FD", nullptr, "actor disable: clears +0xA8 bit 2"},
    {0x0086CB0E, 0x0086CDA4, "55 8B EC 83 EC 10 53 56 57 33 FF 39 7D 08 8B F1 74 12", nullptr, "AccessNode SetCrossable"},
    {0x0086CB35, 0x0086CDCB, "8B 86 F8 03 00 00 83 E0 01", nullptr, "AccessNode m_bCrossable +0x3F8"},
    {0x0085C7DB, 0x0085CA60, "8B 4E 38 85 C9 74 0C 8B 46 3C 83 E0 01 50 E8 20 03 01 00",
     "8B 4E 38 85 C9 74 0C 8B 46 3C 83 E0 01 50 E8 31 03 01 00", "USEQJobSetCrossable -> SetCrossable"},
    {0x008ABB05, 0x008ABF2C, "55 8B EC 56 8B 75 08 57 33 FF 39 3D 78 21 3A 01 75 7C",
     "55 8B EC 56 8B 75 08 57 33 FF 39 3D 38 32 3A 01 75 7C", "SetHide step"},
    {0x008ABB93, 0x008ABFBA,
     "33 FF 39 7D 0C 74 28 F6 46 5C 20 74 16 F7 46 60 00 00 40 00 75 0D FF 75 0C 8B 06 8B CE FF 90 0C 01 00 00 8B 06 "
     "8B CE FF 90 A8 02 00 00",
     nullptr, "SetHide: vfunc +0x2A8 hide"},
    {0x008ABCB0, 0x008AC0D7, "51 50 8B CE E8 4C FE FF FF", nullptr, "USEQJobSetHide -> SetHide step"},
};

// The running build's address and bytes of a signature.
DWORD SigVA(const Sig& s) { return scc::VA(s.va, s.ubi); }
const char* SigHex(const Sig& s) {
    return scc::GameBuild() == scc::BUILD_UBI2015 && s.ubiHex ? s.ubiHex : s.hex;
}

// Availability bit of each game mode (0x7E07F6).
constexpr int kAvailBit[6] = {0, 3, 4, 2, 5, 1};

// ---------------------------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------------------------
constexpr int kMaxNames = 32;
constexpr int kMaxFixes = 128;

enum Action { A_Silence, A_Move, A_Disable, A_Block, A_Hide, A_Count };
const char* const kActionName[] = {"Silence", "Move", "Disable", "Block", "Hide"};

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

// "<action> [args] name name ...", optional "@1345" game modes anywhere after the action:
//   Silence / Disable / Block / Hide names, Move dx dy dz names (the first three other tokens,
//   which must be numbers).
bool ParseFix(const char* map, char* line, Fix* f) {
    memset(f, 0, sizeof(*f));
    strncpy_s(f->map, map, _TRUNCATE);
    f->modes = kDeniableOps;
    char* ctx = nullptr;
    char* tok = strtok_s(line, " \t,", &ctx);
    if (!tok) return false;
    int a = 0;
    while (a < A_Count && _stricmp(tok, kActionName[a])) ++a;
    if (a == A_Count) return false;
    f->action = static_cast<Action>(a);
    int nums = f->action == A_Move ? 3 : 0, got = 0;
    while ((tok = strtok_s(nullptr, " \t,", &ctx)) != nullptr) {
        if (tok[0] == '@') {
            f->modes = 0;
            for (char* m = tok + 1; *m; ++m)
                if (*m >= '0' && *m <= '5') f->modes |= 1u << (*m - '0');
            continue;
        }
        if (got < nums) {
            char* end = nullptr;
            f->d[got++] = static_cast<float>(strtod(tok, &end));
            if (end == tok || *end) return false;  // not a number
            continue;
        }
        if (f->n < kMaxNames) strncpy_s(f->names[f->n++], tok, _TRUNCATE);
    }
    return got == nums && f->n > 0;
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
using SetHideFn = void(__stdcall*)(BYTE* actor, int hide);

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
// Where each moved actor / mesh started, by map and name. A move always puts it at start + offset, so
// a second ApplyMode, a map reload that keeps the mesh, or a changed offset never stacks. The start
// is taken again when the object is a new one or is no longer where this mod put it.
constexpr int kMaxMoved = 512;
struct Moved {
    char map[48];
    char name[64];
    bool mesh;
    BYTE* obj;
    float orig[3];
    float at[3];
};
Moved g_moved[kMaxMoved];
int g_nMoved = 0, g_nextMoved = 0;

Moved& MoveRecord(const char* map, const char* name, bool mesh, BYTE* obj, const float* cur) {
    for (int i = 0; i < g_nMoved; ++i) {
        Moved& m = g_moved[i];
        if (m.mesh != mesh || _stricmp(m.map, map) || _stricmp(m.name, name)) continue;
        if (m.obj != obj || memcmp(m.at, cur, sizeof(m.at))) {
            m.obj = obj;
            memcpy(m.orig, cur, sizeof(m.orig));
        }
        return m;
    }
    Moved& m = g_moved[g_nextMoved];
    g_nextMoved = (g_nextMoved + 1) % kMaxMoved;
    if (g_nMoved < kMaxMoved) ++g_nMoved;
    strncpy_s(m.map, map, _TRUNCATE);
    strncpy_s(m.name, name, _TRUNCATE);
    m.mesh = mesh;
    m.obj = obj;
    memcpy(m.orig, cur, sizeof(m.orig));
    memcpy(m.at, cur, sizeof(m.at));
    return m;
}

void DoMove(BYTE* a, const float* d, const char* map, const char* name) {
    const float* l = reinterpret_cast<const float*>(a + ACTOR_Location);
    Moved& m = MoveRecord(map, name, false, a, l);
    float to[3] = {m.orig[0] + d[0], m.orig[1] + d[1], m.orig[2] + d[2]};
    if (!memcmp(to, l, sizeof(to))) {
        memcpy(m.at, l, sizeof(m.at));
        Log("  %s: already in place", name);
        return;
    }
    float from[3] = {l[0], l[1], l[2]};
    reinterpret_cast<SetLocationFn>(FN_SetLocation)(a, nullptr, to, 0);
    VCall<VoidFn>(a, VSLOT_Moved)(a, nullptr);
    reinterpret_cast<ActorMovedFn>(FN_ActorMoved)(a);
    if (BYTE* phys = At<BYTE*>(a, ACTOR_Physics)) VCall<IntArgFn>(phys, VSLOT_PhysTeleport)(phys, nullptr, 1);
    memcpy(m.at, l, sizeof(m.at));  // where it ended up
    Log("  %s: (%.0f %.0f %.0f) -> (%.0f %.0f %.0f)", name, from[0], from[1], from[2], l[0], l[1], l[2]);
}

void DoHide(BYTE* a, const char* name) {
    if (!IsA(a, "Actor")) {
        Log("  %s: not an actor", name);
        return;
    }
    reinterpret_cast<SetHideFn>(FN_SetHide)(a, 1);
    Log("  %s: hidden", name);
}

// ---------------------------------------------------------------------------------------------
// Baked meshes (Lead3DEngine GeomNodes)
// ---------------------------------------------------------------------------------------------
constexpr DWORD GN_Crc = 0x04;
constexpr DWORD GN_Grid = 0x44;     // HGrid*, 0 once removed
constexpr DWORD GN_Origin = 0xA0;   // world matrix translation

struct NameCRC {
    DWORD crc, debug;
};
using RdbGetFn = BYTE*(__cdecl*)();
using GetGeomNodeFn = BYTE*(__fastcall*)(BYTE* db, void*, const NameCRC* key, void* ctx);
using RemoveNodeFn = void(__fastcall*)(BYTE* grid, void*, BYTE* node);
using NodeVoidFn = void(__fastcall*)(BYTE* node, void*);

RdbGetFn g_rdbGet = nullptr;
GetGeomNodeFn g_getGeomNode = nullptr;
RemoveNodeFn g_removeNode = nullptr;
NodeVoidFn g_forceRelocation = nullptr;
DWORD g_vtGeomNode = 0;

// The engine's name hash: CRC-32 (0x04C11DB7, MSB first, no reflection) of the lower-case name.
DWORD NameCrc(const char* s) {
    DWORD v = 0;
    for (; *s; ++s) {
        BYTE c = static_cast<BYTE>(*s);
        if (c >= 'A' && c <= 'Z') c = static_cast<BYTE>(c + 32);
        v ^= static_cast<DWORD>(c) << 24;
        for (int i = 0; i < 8; ++i) v = (v << 1) ^ ((v & 0x80000000u) ? 0x04C11DB7u : 0);
    }
    return ~v;
}

void FindEngine() {
    HMODULE eng = GetModuleHandleA("Lead3DEngine.dll");
    if (!eng) {
        Log("Lead3DEngine.dll not loaded; baked meshes off");
        return;
    }
    auto rdbGet = reinterpret_cast<RdbGetFn>(GetProcAddress(eng, "?Get@ResourceDB@l3d@@SAPAV12@XZ"));
    auto getNode = reinterpret_cast<GetGeomNodeFn>(
        GetProcAddress(eng, "?GetGeomNode@ResourceDB@l3d@@QAEPAUGeomNode@2@ABUNameCRC@2@PAX@Z"));
    auto remove = reinterpret_cast<RemoveNodeFn>(GetProcAddress(eng, "?RemoveNode@HGrid@l3d@@QAEXPAUGeomNode@2@@Z"));
    auto reloc = reinterpret_cast<NodeVoidFn>(GetProcAddress(eng, "?ForceRelocation@GeomNode@l3d@@QAEXXZ"));
    // ~GeomNode starts by restoring the vtable: push esi; mov esi, ecx; mov ecx, [esi+150]; test; push edi;
    // mov [esi], vtable.
    const BYTE* dtor = reinterpret_cast<const BYTE*>(GetProcAddress(eng, "??1GeomNode@l3d@@QAE@XZ"));
    static const BYTE kDtor[] = {0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0x50, 0x01, 0x00, 0x00, 0x85, 0xC9, 0x57, 0xC7, 0x06};
    if (!rdbGet || !getNode || !remove || !reloc || !dtor || memcmp(dtor, kDtor, sizeof(kDtor))) {
        Log("Lead3DEngine exports not as expected; baked meshes off");
        return;
    }
    g_vtGeomNode = *reinterpret_cast<const DWORD*>(dtor + sizeof(kDtor));
    g_rdbGet = rdbGet;
    g_getGeomNode = getNode;
    g_removeNode = remove;
    g_forceRelocation = reloc;
}

BYTE* FindNode(const char* map, const char* name) {
    if (!g_getGeomNode) return nullptr;
    char full[128];
    if (strchr(name, '.')) strncpy_s(full, name, _TRUNCATE);
    else snprintf(full, sizeof(full), "%s.%s", map, name);
    BYTE* db = g_rdbGet();
    if (!db) return nullptr;
    NameCRC key = {NameCrc(full), 0};
    BYTE* node = g_getGeomNode(db, nullptr, &key, nullptr);
    if (!node || At<DWORD>(node, 0) != g_vtGeomNode || At<DWORD>(node, GN_Crc) != key.crc) return nullptr;
    return node;
}

void HideNode(BYTE* node, const char* name) {
    BYTE* grid = At<BYTE*>(node, GN_Grid);
    if (!grid) {
        Log("  %s: mesh already hidden", name);
        return;
    }
    g_removeNode(grid, nullptr, node);
    Log("  %s: mesh hidden", name);
}

void MoveNode(BYTE* node, const float* d, const char* map, const char* name) {
    float* l = reinterpret_cast<float*>(node + GN_Origin);
    if (!At<BYTE*>(node, GN_Grid)) {
        Log("  %s: mesh hidden, not moved", name);
        return;
    }
    Moved& m = MoveRecord(map, name, true, node, l);
    float to[3] = {m.orig[0] + d[0], m.orig[1] + d[1], m.orig[2] + d[2]};
    if (!memcmp(to, l, sizeof(to))) {
        memcpy(m.at, l, sizeof(m.at));
        Log("  %s: mesh already in place", name);
        return;
    }
    float from[3] = {l[0], l[1], l[2]};
    memcpy(l, to, sizeof(to));
    g_forceRelocation(node, nullptr);
    memcpy(m.at, l, sizeof(m.at));
    Log("  %s: mesh (%.0f %.0f %.0f) -> (%.0f %.0f %.0f)", name, from[0], from[1], from[2], l[0], l[1], l[2]);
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
            const char* name = f.names[k];
            BYTE* a = Find(outer, name);
            if (a && At<BYTE*>(a, OBJ_Outer) != outer) a = nullptr;
            __try {
                if (!a) {
                    BYTE* node = f.action == A_Hide || f.action == A_Move ? FindNode(map, name) : nullptr;
                    if (!node) Log("  %s: not found", name);
                    else if (f.action == A_Hide) HideNode(node, name);
                    else MoveNode(node, f.d, map, name);
                    continue;
                }
                switch (f.action) {
                    case A_Silence: DoSilence(a, name); break;
                    case A_Move: DoMove(a, f.d, map, name); break;
                    case A_Disable: DoDisable(a, mode, name); break;
                    case A_Block: DoBlock(a, name); break;
                    case A_Hide: DoHide(a, name); break;
                    default: break;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Log("  %s: exception, skipped", name);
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
    if (scc::GameBuild() == scc::BUILD_UNKNOWN) {
        Log("Conviction_game.exe build not known (neither retail 1.04 nor Ubisoft Connect 2015); disabled");
        return false;
    }
    bool ok = true;
    for (const Sig& s : kSigs) {
        if (!CheckBytes(SigVA(s), SigHex(s))) {
            Log("Signature mismatch at %08lX (%s)", SigVA(s), s.what);
            ok = false;
        }
    }
    if (!ok) return false;
    FindEngine();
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
    Log("ConvictionLevelFix loaded: %d fixes (game build: %s)", g_cfg.nFixes, scc::BuildName(scc::GameBuild()));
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
