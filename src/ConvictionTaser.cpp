// ConvictionTaser - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe retail 1.04
// and the Ubisoft Connect 2015 build). Addresses in comments are retail 1.04; the tables below give both builds
// (scc::VA). Any other build: nothing is patched.
//
//   Taser key   Switches taser mode on / off (each with its own sound). While it is on, pulling the trigger
//               fires a taser dart instead of a bullet: one dart per pull (semi-auto, also on automatic guns),
//               no round used, no gunshot, no muzzle flash, no "shot fired" AI event. A dart that hits a light
//               fixture shorts it out for OffSeconds; the light then flickers back on by itself (the bulb is not
//               broken). Pulling the trigger while the taser recharges plays the gun's own empty-clip click.
//
// The shot: every gun's single shot is ABasicWeapon vtable +0x71C = 0x53F641 (thiscall(weapon, int first),
// ret 4; 33 gun classes, 37 vtables). The gun tick 0x5415FF calls it while the trigger flag weapon +0x854 & 0x4000
// is set, rounds +0x82C > 0 and the rate-of-fire timer allows. In taser mode the plugin's slot replacement skips
// it for the local player's gun and fires the dart itself:
//   * aim, as 0x53F641 does for the player: camera = controller (pawn +0x3D0) +0x704. If camera +0x59C is set,
//     the aim point comes from 0x5AAF81(camera, out); otherwise it is camera +0x94 + dir(0x5AA546(camera) rotator,
//     0x450EF5) * 25000. weapon +0x85C & 4 = locked aim point at weapon +0x868. Start = muzzle 0x53D385(weapon,
//     out); End = Start + (aim - Start) normalised * (distance + 50).
//   * trace: 0x5712C0(pawn, TArray<FCheckResult>* out, End*, Start*, 0, 0) collects hits without applying them
//     (FCheckResult 0x4C bytes, actor +4); the list is freed with 0x6CAD65(&list).
//   * light: every light fixture (AEGameplayObjectLight vt 0xF7E944, AGI_LightFixture_Standard vt 0xF7F004)
//     has its EMP receive in vtable +0x64C = 0x531751, thiscall (instigator, float duration, source, spawnEffect,
//     strongEffect, a6), ret 0x18, as the portable EMP calls it. It sets +0x814 = timer; the light's Tick
//     (0x5321CB) keeps it off above +0x7F4, then flickers it back on. Its base 0x52162A plays the light's
//     EMPSound (+0x710, Play_PHYS_Medium_Light_Destruction); ImpactSound swaps it for that one call.
// Semi-auto: a dart needs the trigger flag to have been seen clear by the engine tick since the last dart.
// Sounds are DareStudio events found with StaticFindObject and played with the actor's PlaySound (vtable
// +0x320). PlaySound is not an AI noise event. The empty click is the current gun's
// m_sEmptyClip: its offset is found once by scanning the weapon for any of the guns' known empty-clip sounds.
//
// Not while paused or dead, and never in a networked session (lockstep: a dart only one peer fires desyncs
// the session; the key, the cooldown clock and the aim camera are all local). Every address is checked against its expected bytes first; on any mismatch nothing is
// patched.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <share.h>
#include <initializer_list>
#define SCC_LOG_LOCK  // Log() serialises on g_logLock
#include "scc.h"

using scc::g_log;
using scc::g_logLock;
using scc::g_pid;
using scc::IsGameProcess;
using scc::OpenLog;
using scc::Log;
using scc::ParseKey;
using scc::GameIsForeground;
using scc::CheckBytes;
using scc::PatchLock;
using scc::VA;

namespace {

// ---------------------------------------------------------------------------------------------
// Game addresses (Conviction_game.exe, image base 0x400000, no ASLR): VA(retail 1.04, Ubisoft Connect 2015),
// 0 on any other build
// ---------------------------------------------------------------------------------------------
const DWORD VT_GameEngine = VA(0x010B7FEC, 0x010B8044);
constexpr DWORD SLOT_Tick = 0x5C;                // void __thiscall(engine, float dt), ret 4
const DWORD FN_Tick = VA(0x0079F0D9, 0x0079F601);
constexpr DWORD SLOT_LocalController = 0x128;    // APlayerController* __thiscall(engine)
const DWORD FN_LocalController = VA(0x00796F8A, 0x00797210);
const DWORD G_NetSession = VA(0x0142DFC4, 0x0142F084);       // != 0: networked lockstep session
const DWORD FN_GetAIManager = VA(0x005817C7, 0x00581D3F);    // AEAIManager* __cdecl()
constexpr DWORD AIM_LevelInfo = 0x130;
constexpr DWORD LI_TimeSeconds = 0x688;
const DWORD FN_FindObject = VA(0x0044E286, 0x0044EAE1);      // UObject* __cdecl(UClass*, UObject* outer, const char*, int exact)
const DWORD VT_PlayerPawn = VA(0x00FFF134, 0x00FFF16C);      // AEPlayerPawn
constexpr DWORD SLOT_IsDead = 0x2D0;
constexpr DWORD SLOT_PlaySound = 0x320;          // int __thiscall(actor, USound*, BYTE slot, float, int, int, int)
const DWORD FN_PawnPlaySound = VA(0x00556576, 0x00556C42);
constexpr DWORD PC_Pawn = 0x388;
constexpr DWORD ACTOR_Flags64 = 0x64;            // bit 0x100000: player pawn
constexpr DWORD ACTOR_Location = 0x94;
constexpr DWORD ACTOR_Owner = 0x7C;
constexpr DWORD PAWN_Controller = 0x3D0;
constexpr DWORD PAWN_Weapon = 0x664;

constexpr DWORD SLOT_FireShot = 0x71C;           // void __thiscall(weapon, int first), ret 4
const DWORD FN_FireShot = VA(0x0053F641, 0x0053FD50);
constexpr DWORD WPN_Flags854 = 0x854;            // bit 0x4000: trigger held
constexpr DWORD WPN_Flags85C = 0x85C;            // bit 4: aim point locked at +0x868
constexpr DWORD WPN_AimPoint = 0x868;
const DWORD FN_Muzzle = VA(0x0053D385, 0x0053DAB4);          // FVector* __thiscall(weapon, FVector* out)
constexpr DWORD CTRL_Camera = 0x704;
constexpr DWORD CAM_Target = 0x59C;
const DWORD FN_CamTargetPoint = VA(0x005AAF81, 0x005AB19E);  // FVector* __thiscall(camera, FVector* out)
const DWORD FN_CamRotation = VA(0x005AA546, 0x005AA763);     // FRotator* __thiscall(camera)
const DWORD FN_RotToVector = VA(0x00450EF5, 0x00451749);     // FVector* __thiscall(FRotator*, FVector* out)
const DWORD FN_ShotTrace = VA(0x005712C0, 0x00571809);       // void __thiscall(pawn, TArray*, FVector* End, FVector* Start, int, int)
const DWORD FN_FreeHits = VA(0x006CAD65, 0x00498ECE);        // void __thiscall(TArray*)
constexpr DWORD HIT_Actor = 0x04;
constexpr DWORD HIT_Location = 0x08;

constexpr DWORD SLOT_EMP = 0x64C;
const DWORD FN_LightEMP = VA(0x00531751, 0x00531F53);
const DWORD VT_LightObject = VA(0x00F7E944, 0x00F7E97C);     // AEGameplayObjectLight
const DWORD VT_LightFixture = VA(0x00F7F004, 0x00F7F03C);    // AGI_LightFixture_Standard
constexpr DWORD LIGHT_EMPSound = 0x710;          // played by the EMP receive's base 0x52162A
constexpr DWORD LIGHT_Refuses = 0x578;           // bit0: 0x531751 does nothing
constexpr DWORD LIGHT_FlickerAt = 0x7F4;         // the light comes back (flickering) when the timer drops below
constexpr DWORD LIGHT_Timer = 0x814;

struct Sig {
    DWORD va;            // address on the running build
    const char* hex;     // expected bytes (retail 1.04)
    const char* ubiHex;  // Ubisoft Connect 2015 bytes where they differ (call targets), else nullptr
    const char* what;
};
const Sig kSigs[] = {
    {FN_LocalController, "8B 81 9C 01 00 00 56 33 F6 3B C6 75", nullptr, "GetLocalController"},
    {FN_Tick, "55 8D 6C 24 8C 81 EC 0C 01 00 00 53 56 57 33 FF", nullptr, "UGameEngine::Tick"},
    {FN_GetAIManager, "E8 69 0F 01 00 85 C0 74 07 8B 80 B8 11 00 00 C3",
     "E8 65 0F 01 00 85 C0 74 07 8B 80 B8 11 00 00 C3", "AIManager accessor"},
    // Ubisoft Connect: longer, its first 14 bytes also start the 5-argument variant right after it
    {FN_FindObject, "55 8B EC 51 33 C0 83 7D 0C FF 57 0F 94 C0",
     "55 8B EC 51 33 C0 83 7D 0C FF 57 0F 94 C0 6A 00 6A 00 8B F8 F7 D8 1B C0 F7 D0 23 45 0C 89 45 FC 8D 45 10 50 "
     "8D 45 FC 50 E8 85 FD FF FF",
     "StaticFindObject"},
    {FN_PawnPlaySound, "55 8B EC 53 56 8B F1 F6 46 5C 01 57 0F 85 BB 00", nullptr, "pawn PlaySound"},
    {FN_FireShot, "55 8B EC 83 E4 F0 81 EC B4 00 00 00 53 56 8B D9 8B 03 57 FF 90 F8 06 00 00", nullptr,
     "gun single shot"},
    // the player aim in 0x53F641: controller +0x704, the +0x85C bit 4 test, the camera calls, the muzzle
    {VA(0x0053FA24, 0x00540133), "8B 8E D0 03 00 00 E8 D3 4C FD FF F6 83 5C 08 00 00 04",
     "8B 8E D0 03 00 00 E8 91 4C FD FF F6 83 5C 08 00 00 04", "fire: camera = ctrl+0x704, +0x85C & 4"},
    {VA(0x0053FACB, 0x005401DA), "8B 4C 24 30 E8 1E AB 06 00 85 C0 8B 4C 24 30 74 0E 8D 44 24 64 50 E8 9B B4 06 00",
     "8B 4C 24 30 E8 2C A6 06 00 85 C0 8B 4C 24 30 74 0E 8D 44 24 64 50 E8 A9 AF 06 00",
     "fire: camera +0x59C target point"},
    {VA(0x0053FAEA, 0x005401F9),
     "8D B1 94 00 00 00 8D 7C 24 50 A5 A5 8D 44 24 24 50 A5 E8 45 AA 06 00 8B C8 E8 ED 13 F1 FF",
     "8D B1 94 00 00 00 8D 7C 24 50 A5 A5 8D 44 24 24 50 A5 E8 53 A5 06 00 8B C8 E8 32 15 F1 FF",
     "fire: camera location + rotation vector"},
    {VA(0x0053FB5E, 0x0054026D), "8D BB 68 08 00 00 A5 A5 A5 8D 44 24 64 50 8B CB E8 12 D8 FF FF",
     "8D BB 68 08 00 00 A5 A5 A5 8D 44 24 64 50 8B CB E8 32 D8 FF FF", "fire: aim +0x868, muzzle"},
    {VA(0x00514702, 0x00514DCF), "8B 81 04 07 00 00 C3", nullptr, "controller+0x704 accessor"},
    {FN_CamTargetPoint, "55 8B EC 83 EC 34 56 57 8B F1", nullptr, "camera target point"},
    {VA(0x005AA5F2, 0x005AA80F), "8B 81 9C 05 00 00 C3", nullptr, "camera+0x59C accessor"},
    {FN_CamRotation, "56 8B F1 E8 16 05 F7 FF 83 38 00 74 10", "56 8B F1 E8 C6 09 F7 FF 83 38 00 74 10",
     "camera rotation"},
    {FN_RotToVector, "8B 11 8B 49 04 8D 82 00 40 00 00 C1 F8 02", nullptr, "rotator to vector"},
    {FN_Muzzle, "55 8B EC 83 E4 F0 83 EC 48 56 57 8B F9 8B 47 7C", nullptr, "muzzle location"},
    {FN_ShotTrace, "55 8B EC 83 EC 5C 53 56 8B F1 57 8D 4D A4 E8", nullptr, "shot trace 0x5712C0"},
    {VA(0x00571400, 0x00571949), "5F 5E 5B C9 C2 14 00", nullptr, "shot trace ret 0x14"},
    {VA(0x0054746F, 0x00547C86), "56 57 6A 4C 6A 01 8B F1 E8", nullptr, "hit list append (0x4C-byte FCheckResult)"},
    {VA(0x00574F2A, 0x00575473), "8D 4D F0 E8 33 5E 15 00", "8D 4D F0 E8 53 3A F2 FF",
     "hit list free FN_FreeHits (ecx = list)"},
    {FN_LightEMP, "55 8B EC 56 8B F1 F6 86 78 05 00 00 01 75 4E", nullptr, "light EMP receive"},
    {VA(0x0053176F, 0x00531F71), "89 8E 18 08 00 00 F3 0F 11 86 14 08 00 00", nullptr,
     "light EMP: +0x818 instigator, +0x814 timer"},
    {VA(0x005317AE, 0x00531FB0), "5E 5D C2 18 00", nullptr, "light EMP ret 0x18"},
    {VA(0x005321CB, 0x005329CD), "0F 57 C0 56 8B F1 F3 0F 10 8E 14 08 00 00", nullptr, "light timer countdown"},
    {VA(0x00531585, 0x00531D87), "F3 0F 10 81 14 08 00 00 33 C0 0F 2F 81 F4 07 00 00", nullptr,
     "light EMP-off test (+0x7F4)"},
};

// Every gun's m_sEmptyClip (vanilla echelon.u class defaults). Used to find the field's offset at runtime.
const char* const kEmptyClips[] = {
    "DareStudio.W_MP446_Viking_Empty", "DareStudio.W_MK23_Empty", "DareStudio.W_USP45_Empty",
    "DareStudio.W_P228_Empty", "DareStudio.W_P99_Empty", "DareStudio.W_FN57_Empty",
    "DareStudio.W_DesertEagle_Empty", "DareStudio.Play_W_500_Empty", "DareStudio.Play_W_MP7A_Empty",
    "DareStudio.Play_W_FAMASG2_Empty", "DareStudio.Play_W_MP5_Empty", "DareStudio.Play_W_SCARH_Empty",
    "DareStudio.Play_W_M468_Empty", "DareStudio.Play_W_G36C_Empty", "DareStudio.Play_W_SPAS12_Empty",
    "DareStudio.Play_W_VIKHR_Empty", "DareStudio.Play_W_UMP45_Empty", "DareStudio.Play_W_SR2M_Empty",
    "DareStudio.Play_W_AK47_Empty", "DareStudio.Play_W_AKS74U_Empty", "DareStudio.Play_W_SC3000_Empty",
    "DareStudio.Play_W_M3_Empty", "DareStudio.Play_W_MP5SD3_Supressed_Empty",
};
constexpr int kEmptyCount = sizeof(kEmptyClips) / sizeof(kEmptyClips[0]);

// ---------------------------------------------------------------------------------------------
// Config / log
// ---------------------------------------------------------------------------------------------
struct Config {
    bool enabled = false;
    int key = VK_XBUTTON1;
    int modifier = 0;
    float offSeconds = 10.0f;
    int cooldownMs = 3000;
    bool alertGuards = true;
    bool log = true;
    char fireSound[96] = "DareStudio.Play_Sfx_Surv_Cam_disable_EMP";
    char impactSound[96] = "DareStudio.Play_Sfx_EMP_Portable";
    char onSound[96] = "DareStudio.Play_Sfx_Surv_cam_Enable";
    char offSound[96] = "DareStudio.Play_sfx_sonic_goggles_off";
    char emptySound[96] = "Gun";
};
Config g_cfg;
char g_dir[MAX_PATH];

// def: the built-in sound (a key deleted from the INI goes back to it on a reload).
void ReadSound(const char* ini, const char* key, const char* def, char* out, size_t n) {
    char buf[96];
    GetPrivateProfileStringA("Sounds", key, def, buf, sizeof(buf), ini);
    char* s = buf;
    while (*s == ' ' || *s == '\t') ++s;
    size_t len = strcspn(s, " \t;");
    s[len] = 0;
    snprintf(out, n, "%s", s);
}

void LoadConfig() {
    char ini[MAX_PATH], buf[64];
    snprintf(ini, sizeof(ini), "%s\\ConvictionTaser.ini", g_dir);
    auto key = [&](const char* name, const char* def) {
        GetPrivateProfileStringA("Keys", name, def, buf, sizeof(buf), ini);
        return ParseKey(buf);
    };
    g_cfg.enabled = GetPrivateProfileIntA("Taser", "Enable", 0, ini) != 0;
    g_cfg.key = key("Taser", "Mouse4");
    g_cfg.modifier = key("Modifier", "None");
    GetPrivateProfileStringA("Taser", "OffSeconds", "10", buf, sizeof(buf), ini);
    g_cfg.offSeconds = static_cast<float>(atof(buf));
    if (!(g_cfg.offSeconds >= 1.0f)) g_cfg.offSeconds = 1.0f;
    if (g_cfg.offSeconds > 300.0f) g_cfg.offSeconds = 300.0f;
    g_cfg.cooldownMs = GetPrivateProfileIntA("Taser", "CooldownMs", 3000, ini);
    if (g_cfg.cooldownMs < 0) g_cfg.cooldownMs = 0;
    if (g_cfg.cooldownMs > 120000) g_cfg.cooldownMs = 120000;
    g_cfg.alertGuards = GetPrivateProfileIntA("Taser", "AlertGuards", 1, ini) != 0;
    g_cfg.log = GetPrivateProfileIntA("Taser", "Log", 1, ini) != 0;
    const Config def;
    ReadSound(ini, "Fire", def.fireSound, g_cfg.fireSound, sizeof(g_cfg.fireSound));
    ReadSound(ini, "Impact", def.impactSound, g_cfg.impactSound, sizeof(g_cfg.impactSound));
    ReadSound(ini, "On", def.onSound, g_cfg.onSound, sizeof(g_cfg.onSound));
    ReadSound(ini, "Off", def.offSound, g_cfg.offSound, sizeof(g_cfg.offSound));
    ReadSound(ini, "Empty", def.emptySound, g_cfg.emptySound, sizeof(g_cfg.emptySound));
}

inline DWORD& U32(BYTE* p, DWORD off) { return *reinterpret_cast<DWORD*>(p + off); }
inline BYTE* PTR(BYTE* p, DWORD off) { return reinterpret_cast<BYTE*>(U32(p, off)); }
inline float& F32(BYTE* p, DWORD off) { return *reinterpret_cast<float*>(p + off); }

struct Vec {
    float x, y, z;
};
struct HitList {
    BYTE* data;
    int count;
    int max;
    int pad;
};

using TickFn = void(__fastcall*)(BYTE* eng, void*, float dt);
using PtrFn = BYTE*(__fastcall*)(BYTE* self, void*);
using BoolFn = int(__fastcall*)(BYTE* self, void*);
using CdeclPtrFn = BYTE*(__cdecl*)();
using FireFn = void(__fastcall*)(BYTE* weapon, void*, int first);
using VecOutFn = Vec*(__fastcall*)(void* self, void*, Vec* out);
using ShotTraceFn = void(__fastcall*)(BYTE* pawn, void*, HitList* out, Vec* end, Vec* start, int a4, int a5);
using FreeFn = void(__fastcall*)(HitList* list, void*);
using EMPFn = void(__fastcall*)(BYTE* actor, void*, BYTE* instigator, float duration, BYTE* source, int spawnEffect,
                                int strongEffect, int a6);
using FindObjectFn = void*(__cdecl*)(void* cls, void* outer, const char* name, int exact);
using PlaySoundFn = int(__fastcall*)(BYTE* actor, void*, void* sound, int slot, float f, int a, int b, int c);
TickFn g_origTick = reinterpret_cast<TickFn>(FN_Tick);
FireFn g_origFire = reinterpret_cast<FireFn>(FN_FireShot);

// True in a networked session. Treated as networked if the flag can't be read.
bool Networked() {
    __try {
        return *reinterpret_cast<volatile DWORD*>(G_NetSession) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// ---------------------------------------------------------------------------------------------
// Sounds
// ---------------------------------------------------------------------------------------------
void* FindObject(const char* name) {
    if (!name || !*name) return nullptr;
    __try {
        return reinterpret_cast<FindObjectFn>(FN_FindObject)(nullptr, reinterpret_cast<void*>(-1), name, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Sound objects stay loaded once a package referenced them; a miss is retried (it costs a name lookup).
struct SoundRef {
    const char* name;
    void* obj = nullptr;
    bool logged = false;
    void* Get() {
        if (!obj && name && *name) {
            obj = FindObject(name);
            if (!logged || obj) {
                if (!logged) Log("Sound %s: %p", name, obj);
                logged = true;
            }
        }
        return obj;
    }
};
SoundRef g_sndFire, g_sndImpact, g_sndOn, g_sndOff, g_sndEmptyFixed;

// Points the sound refs at the configured names; a name that changed is looked up again.
void BindSounds() {
    SoundRef* refs[] = {&g_sndFire, &g_sndImpact, &g_sndOn, &g_sndOff, &g_sndEmptyFixed};
    const char* names[] = {g_cfg.fireSound, g_cfg.impactSound, g_cfg.onSound, g_cfg.offSound, g_cfg.emptySound};
    for (int i = 0; i < 5; ++i) *refs[i] = SoundRef{names[i]};
}

int Play(BYTE* actor, void* snd) {
    if (!actor || !snd) return -1;
    __try {
        auto play = reinterpret_cast<PlaySoundFn>(U32(PTR(actor, 0), SLOT_PlaySound));
        return play(actor, nullptr, snd, 0, 0.0f, 0, 1, -1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -2;
    }
}

// m_sEmptyClip: its offset in ABasicWeapon is not known statically. Look for any gun's empty-clip sound object
// in the weapon (an object reference, DWORD aligned), only inside the weapon's own fields: +0x854 on are its
// trigger / aim fields and the object ends just after the aim point at +0x868. A miss is retried on later clicks
// (8 tries). The field is only trusted while it holds one of the known clicks, so a wrong offset never hands
// PlaySound something that isn't a sound.
constexpr DWORD kScanFrom = 0x400, kScanTo = WPN_Flags854;
int g_emptyOff = -1;
int g_emptyScans = 0;
void* g_clipObjs[kEmptyCount] = {};

bool KnownClip(void* v) {
    if (!v) return false;
    for (int i = 0; i < kEmptyCount; ++i)
        if (v == g_clipObjs[i]) return true;
    return false;
}

void* GunEmptySound(BYTE* weapon) {
    if (g_emptyOff < 0 && g_emptyScans < 8) {
        int found = 0;
        for (int i = 0; i < kEmptyCount; ++i) {
            if (!g_clipObjs[i]) g_clipObjs[i] = FindObject(kEmptyClips[i]);
            if (g_clipObjs[i]) ++found;
        }
        if (found) {
            ++g_emptyScans;
            __try {
                for (DWORD off = kScanFrom; off < kScanTo && g_emptyOff < 0; off += 4)
                    if (KnownClip(reinterpret_cast<void*>(U32(weapon, off)))) {
                        g_emptyOff = static_cast<int>(off);
                        Log("Gun empty-clip sound field: weapon +0x%X", off);
                    }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            if (g_emptyOff < 0) Log("Gun empty-clip sound field not found in weapon %p (%d sounds loaded)", weapon, found);
        }
    }
    if (g_emptyOff >= 0) {
        __try {
            void* s = reinterpret_cast<void*>(U32(weapon, static_cast<DWORD>(g_emptyOff)));
            if (KnownClip(s)) return s;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_sndEmptyFixed.name = kEmptyClips[0];  // fallback: the MP446's click
    return g_sndEmptyFixed.Get();
}

void* EmptySound(BYTE* weapon) {
    if (_stricmp(g_cfg.emptySound, "Gun") == 0) return GunEmptySound(weapon);
    return g_sndEmptyFixed.Get();
}

// A map load may unload sound objects: look them up again (the empty-clip field offset stays).
DWORD g_soundGen = 0;

void ForgetSoundsOnMapLoad() {
    DWORD gen = scc::LevelGen();
    if (gen == g_soundGen) return;
    g_soundGen = gen;
    for (SoundRef* r : {&g_sndFire, &g_sndImpact, &g_sndOn, &g_sndOff, &g_sndEmptyFixed}) r->obj = nullptr;
    memset(g_clipObjs, 0, sizeof(g_clipObjs));
}

// ---------------------------------------------------------------------------------------------
// State (game thread only)
// ---------------------------------------------------------------------------------------------
bool g_on = false;             // taser mode
BYTE* g_pawn = nullptr;        // the local player's living pawn, refreshed every engine tick
bool g_released = true;        // trigger seen released since the last dart (semi-auto)
DWORD g_lastDart = 0;          // GetTickCount of the last dart (cooldown)
bool g_prevKey = false;
float g_lastTime = -1.0f;
bool g_warnedNet = false;
int g_darts = 0, g_zapped = 0, g_clicks = 0;

float GameTime() {
    __try {
        BYTE* aim = reinterpret_cast<CdeclPtrFn>(FN_GetAIManager)();
        BYTE* li = aim ? PTR(aim, AIM_LevelInfo) : nullptr;
        return li ? F32(li, LI_TimeSeconds) : -1.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1.0f;
    }
}

bool IsLight(BYTE* a) {
    __try {
        return a && reinterpret_cast<const DWORD*>(U32(a, 0))[SLOT_EMP / 4] == FN_LightEMP;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float Sqrt(float d) {
    if (!(d > 0.0f)) return 0.0f;
    float x = d > 1.0f ? d : 1.0f;
    for (int k = 0; k < 30; ++k) x = 0.5f * (x + d / x);
    return x;
}

// The player's aim, as 0x53F641 computes it. False if there is no camera.
bool AimRay(BYTE* pawn, BYTE* weapon, Vec& start, Vec& end) {
    Vec aim = {};
    if (U32(weapon, WPN_Flags85C) & 4) {
        aim = *reinterpret_cast<Vec*>(weapon + WPN_AimPoint);
    } else {
        BYTE* ctrl = PTR(pawn, PAWN_Controller);
        BYTE* cam = ctrl ? PTR(ctrl, CTRL_Camera) : nullptr;
        if (!cam) return false;
        if (U32(cam, CAM_Target)) {
            reinterpret_cast<VecOutFn>(FN_CamTargetPoint)(cam, nullptr, &aim);
        } else {
            Vec dir = {};
            void* rot = reinterpret_cast<PtrFn>(FN_CamRotation)(cam, nullptr);
            reinterpret_cast<VecOutFn>(FN_RotToVector)(rot, nullptr, &dir);
            const Vec& p = *reinterpret_cast<Vec*>(cam + ACTOR_Location);
            aim = {p.x + dir.x * 25000.0f, p.y + dir.y * 25000.0f, p.z + dir.z * 25000.0f};
        }
    }
    reinterpret_cast<VecOutFn>(FN_Muzzle)(weapon, nullptr, &start);
    Vec d = {aim.x - start.x, aim.y - start.y, aim.z - start.z};
    float len = Sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len < 1e-4f) return false;
    float k = (len + 50.0f) / len;
    end = {start.x + d.x * k, start.y + d.y * k, start.z + d.z * k};
    return true;
}

// Shorts out one light. Returns a short description for the log.
const char* Zap(BYTE* light, BYTE* pawn) {
    static char buf[128];
    __try {
        if (*(light + LIGHT_Refuses) & 1) return "light refuses EMP (+0x578 bit0)";
        float before = F32(light, LIGHT_Timer);
        // The off time ends when the timer drops to +0x7F4; it then flickers back for that long.
        float duration = g_cfg.offSeconds + F32(light, LIGHT_FlickerAt);
        BYTE* instigator = g_cfg.alertGuards ? pawn : nullptr;
        void* impact = g_sndImpact.Get();
        DWORD savedSnd = U32(light, LIGHT_EMPSound);
        if (impact) U32(light, LIGHT_EMPSound) = reinterpret_cast<DWORD>(impact);
        auto fn = reinterpret_cast<EMPFn>(reinterpret_cast<const DWORD*>(U32(light, 0))[SLOT_EMP / 4]);
        __try {
            fn(light, nullptr, instigator, duration, pawn, 0, 0, 0);
        } __finally {
            U32(light, LIGHT_EMPSound) = savedSnd;
        }
        snprintf(buf, sizeof(buf), "light off (timer %.1f -> %.1f, flicker from %.1f, EMP sound %08lX)", before,
                 F32(light, LIGHT_Timer), F32(light, LIGHT_FlickerAt), savedSnd);
        ++g_zapped;
        return buf;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "FAULT in the light's EMP call";
    }
}

void FireDart(BYTE* pawn, BYTE* weapon) {
    ++g_darts;
    g_lastDart = GetTickCount();
    int played = Play(pawn, g_sndFire.Get());
    Vec start = {}, end = {};
    bool ray = false;
    __try {
        ray = AimRay(pawn, weapon, start, end);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ray = false;
    }
    if (!ray) {
        Log("Dart #%d: no aim ray (no camera?)", g_darts);
        return;
    }
    HitList hits = {};
    BYTE* first = nullptr;
    Vec at = {};
    __try {
        reinterpret_cast<ShotTraceFn>(FN_ShotTrace)(pawn, nullptr, &hits, &end, &start, 0, 0);
        if (hits.data && hits.count > 0) {
            first = PTR(hits.data, HIT_Actor);
            at = *reinterpret_cast<Vec*>(hits.data + HIT_Location);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("Dart #%d: FAULT in the trace", g_darts);
    }
    int count = hits.count;
    __try {
        reinterpret_cast<FreeFn>(FN_FreeHits)(&hits, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    BYTE* light = IsLight(first) ? first : nullptr;
    __try {
        if (!light && first && IsLight(PTR(first, ACTOR_Owner))) light = PTR(first, ACTOR_Owner);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const char* snd = played >= 0 ? "played" : played == -1 ? "none" : "FAULT";
    if (light) {
        const char* what = Zap(light, pawn);
        Log("Dart #%d (sound %s) hit light %p (vt %08lX) at (%.0f, %.0f, %.0f): %s", g_darts, snd, light,
            U32(light, 0), at.x, at.y, at.z, what);
    } else if (first) {
        DWORD vt = 0;
        BYTE* owner = nullptr;
        __try {
            vt = U32(first, 0);
            owner = PTR(first, ACTOR_Owner);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        Log("Dart #%d (sound %s) hit %p (vt %08lX, owner %p) at (%.0f, %.0f, %.0f), %d hit(s): not a light", g_darts,
            snd, first, vt, owner, at.x, at.y, at.z, count);
    } else {
        Log("Dart #%d (sound %s) hit nothing", g_darts, snd);
    }
}

// Replaces vtable +0x71C (0x53F641) in every gun class.
void __fastcall Hook_Fire(BYTE* weapon, void* edx, int first) {
    bool mine = false;
    __try {
        mine = g_cfg.enabled && g_on && g_pawn && weapon && !Networked() && PTR(weapon, ACTOR_Owner) == g_pawn;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        mine = false;
    }
    if (!mine) {
        g_origFire(weapon, edx, first);
        return;
    }
    // Taser mode: never a bullet.
    if (!g_released) return;  // trigger still held since the last dart / click: semi-auto
    g_released = false;
    DWORD t = GetTickCount();
    if (g_lastDart && t - g_lastDart < static_cast<DWORD>(g_cfg.cooldownMs)) {
        ++g_clicks;
        int r = Play(g_pawn, EmptySound(weapon));
        if (g_clicks <= 20)
            Log("Recharging (%lu ms left): empty click %s", g_cfg.cooldownMs - (t - g_lastDart),
                r >= 0 ? "played" : "missing");
        return;
    }
    FireDart(g_pawn, weapon);
}

BYTE* LocalPawn(BYTE* eng) {
    BYTE* pc = reinterpret_cast<PtrFn>(FN_LocalController)(eng, nullptr);
    BYTE* pawn = pc ? PTR(pc, PC_Pawn) : nullptr;
    if (pawn && (!(U32(pawn, ACTOR_Flags64) & 0x100000) || U32(pawn, 0) != VT_PlayerPawn)) pawn = nullptr;
    if (pawn && reinterpret_cast<BoolFn>(U32(PTR(pawn, 0), SLOT_IsDead))(pawn, nullptr)) pawn = nullptr;
    return pawn;
}

void Update(BYTE* eng) {
    ForgetSoundsOnMapLoad();
    float now = GameTime();
    bool timeRuns = now >= 0.0f && g_lastTime >= 0.0f && now != g_lastTime;
    g_lastTime = now;

    BYTE* pawn = nullptr;
    __try {
        pawn = LocalPawn(eng);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        pawn = nullptr;
    }
    bool net = Networked();
    if (net || !g_cfg.enabled) pawn = nullptr;  // networked: the fire hook leaves every gun alone
    if (pawn != g_pawn && g_on) {
        g_on = false;  // died, respawned or left the level
        Log("Taser off (player pawn changed)");
    }
    g_pawn = pawn;

    // Semi-auto: the trigger has to be let go between darts.
    __try {
        BYTE* weapon = pawn ? PTR(pawn, PAWN_Weapon) : nullptr;
        if (!weapon || !(U32(weapon, WPN_Flags854) & 0x4000)) g_released = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_released = true;
    }

    bool fg = GameIsForeground();
    bool down = g_cfg.enabled && fg && g_cfg.key && (GetAsyncKeyState(g_cfg.key) & 0x8000);
    bool mod = !g_cfg.modifier || (GetAsyncKeyState(g_cfg.modifier) & 0x8000);
    bool pressed = down && !g_prevKey && mod;
    g_prevKey = down;
    if (!pressed || !timeRuns) return;  // paused, menu or loading: ignore

    if (net) {
        if (!g_warnedNet) {
            g_warnedNet = true;
            Log("Networked session: taser disabled (it would desync the session)");
        }
        return;
    }
    if (!pawn) return;
    g_on = !g_on;
    int r = Play(pawn, (g_on ? g_sndOn : g_sndOff).Get());
    Log("Taser %s (sound %s)", g_on ? "ON" : "off", r >= 0 ? "played" : "missing");
}

bool g_tickSeen = false;

void __fastcall Hook_Tick(BYTE* eng, void* edx, float dt) {
    if (!g_tickSeen) {
        g_tickSeen = true;
        Log("Engine tick running (engine %p)", eng);
    }
    __try {
        Update(eng);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_origTick(eng, edx, dt);
}

// ---------------------------------------------------------------------------------------------
// Install
// ---------------------------------------------------------------------------------------------
// Shared with the other Conviction mods: protect / write / restore of code pages happens under one named
// mutex, so two plugins never race a VirtualProtect restore on the same page.
bool PatchPtr(DWORD* p, DWORD value) {
    PatchLock lock;
    DWORD old;
    if (!VirtualProtect(p, 4, PAGE_READWRITE, &old)) return false;
    *p = value;
    VirtualProtect(p, 4, old, &old);
    return true;
}

// Every vtable whose +0x71C is the gun single shot (37 in retail). Only DWORDs in the read-only data
// section whose vtable start (slot 0) points into the code section are taken.
int FindFireSlots(DWORD** out, int max) {
    auto base = reinterpret_cast<BYTE*>(0x400000);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    DWORD codeLo = 0, codeHi = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (sec[i].Characteristics & IMAGE_SCN_CNT_CODE) {
            codeLo = 0x400000 + sec[i].VirtualAddress;
            codeHi = codeLo + sec[i].Misc.VirtualSize;
            break;
        }
    int n = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const IMAGE_SECTION_HEADER& s = sec[i];
        if ((s.Characteristics & IMAGE_SCN_MEM_EXECUTE) || !(s.Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA))
            continue;
        auto p = reinterpret_cast<DWORD*>(0x400000 + s.VirtualAddress);
        DWORD words = s.Misc.VirtualSize / 4;
        for (DWORD w = SLOT_FireShot / 4; w < words; ++w) {
            if (p[w] != FN_FireShot) continue;
            DWORD slot0 = p[w - SLOT_FireShot / 4];
            if (slot0 < codeLo || slot0 >= codeHi) continue;
            if (n < max) out[n] = &p[w];
            ++n;
        }
    }
    return n;
}

// The shared map-load counter (scc::LevelGen) on both builds. scc::InstallLevelGen hooks the retail call
// (0x7A186A -> 0x795364); on the Ubisoft Connect build the same LoadMap call, 0x10 bytes before the viewport
// layout call, is 0x7A1D92 -> 0x7955A6. Same shared block and flag, so the first mod to hook serves all.
bool InstallLevelGenAnyBuild() {
    if (scc::GameBuild() != scc::BUILD_UBI2015) return scc::InstallLevelGen();
    scc::LevelShared* s = scc::LevelBlock();
    if (!s) return false;
    if (s->hooked) return true;
    PatchLock lock;
    if (s->hooked) return true;
    int r = scc::ChainCall5(0x007A1D92, 0x007955A6, reinterpret_cast<void*>(&scc::LevelLoadStub), &scc::g_levelNext);
    if (r > 0) s->hooked = 1;
    return r > 0;
}

bool Install() {
    bool ok = true;
    bool ubi = scc::GameBuild() == scc::BUILD_UBI2015;
    for (const Sig& s : kSigs)
        if (!s.va || !CheckBytes(s.va, ubi && s.ubiHex ? s.ubiHex : s.hex)) {
            Log("Signature mismatch at %08lX (%s)", s.va, s.what);
            ok = false;
        }
    const DWORD* vt = reinterpret_cast<const DWORD*>(VT_GameEngine);
    if (vt[SLOT_LocalController / 4] != FN_LocalController) {
        Log("UGameEngine vtable does not match");
        ok = false;
    }
    if (reinterpret_cast<const DWORD*>(VT_PlayerPawn)[SLOT_PlaySound / 4] != FN_PawnPlaySound) {
        Log("AEPlayerPawn vtable does not match");
        ok = false;
    }
    static const DWORD kLightVts[] = {VT_LightObject, VT_LightFixture};
    for (DWORD lvt : kLightVts)
        if (reinterpret_cast<const DWORD*>(lvt)[SLOT_EMP / 4] != FN_LightEMP) {
            Log("Light vtable %08lX slot +0x64C does not hold %08lX", lvt, FN_LightEMP);
            ok = false;
        }
    static DWORD* slots[64];
    int nSlots = FindFireSlots(slots, 64);
    if (nSlots < 33 || nSlots > 64) {
        Log("Found %d gun vtables with +0x71C = %08lX (expected 37)", nSlots, FN_FireShot);
        ok = false;
    }
    DWORD tick = vt[SLOT_Tick / 4];
    if (tick != FN_Tick) {
        if (tick >= 0x400000 && tick < 0x1600000) {
            Log("UGameEngine::Tick slot holds %08lX, expected %08lX", tick, FN_Tick);
            ok = false;
        } else {
            Log("UGameEngine::Tick already wrapped by another plugin (%08lX): chaining", tick);
        }
    }
    if (!ok) return false;
    for (int i = 0; i < nSlots; ++i)
        if (!PatchPtr(slots[i], reinterpret_cast<DWORD>(&Hook_Fire))) return false;
    Log("Gun single shot replaced in %d vtables", nSlots);
    g_origTick = reinterpret_cast<TickFn>(tick);
    return PatchPtr(reinterpret_cast<DWORD*>(VT_GameEngine + SLOT_Tick), reinterpret_cast<DWORD>(&Hook_Tick));
}

}  // namespace

// Re-reads this mod's INI and applies every setting that can change while the game runs.
// Called by Conviction.Sync on the game thread, outside a running co-op match. Returns 1.
// Every setting is read from g_cfg on the game thread; the sound objects are looked up again.
// A key rebound while the new one is held down doesn't fire until it is pressed again.
extern "C" __declspec(dllexport) int __cdecl ConvictionReload() {
    if (!g_dir[0]) return 1;  // not loaded into the game
    int oldKey = g_cfg.key;
    LoadConfig();
    BindSounds();
    if (g_cfg.key != oldKey) g_prevKey = GameIsForeground() && g_cfg.key && (GetAsyncKeyState(g_cfg.key) & 0x8000);
    Log("Settings reloaded (Conviction.Sync): Taser=0x%X Modifier=0x%X OffSeconds=%.1f CooldownMs=%d AlertGuards=%d",
        g_cfg.key, g_cfg.modifier, g_cfg.offSeconds, g_cfg.cooldownMs, g_cfg.alertGuards);
    Log("Sounds: Fire=%s Impact=%s On=%s Off=%s Empty=%s", g_cfg.fireSound, g_cfg.impactSound, g_cfg.onSound,
        g_cfg.offSound, g_cfg.emptySound);
    return 1;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(module);

    if (!IsGameProcess()) return TRUE;

    InitializeCriticalSection(&g_logLock);
    GetModuleFileNameA(module, g_dir, MAX_PATH);
    if (char* slash = strrchr(g_dir, '\\')) *slash = '\0';
    LoadConfig();
    BindSounds();
    if (g_cfg.log) {
        g_log = OpenLog(g_dir, "ConvictionTaser");
    }
    g_pid = GetCurrentProcessId();
    Log("ConvictionTaser 2 loaded: Taser=0x%X Modifier=0x%X OffSeconds=%.1f CooldownMs=%d AlertGuards=%d",
        g_cfg.key, g_cfg.modifier, g_cfg.offSeconds, g_cfg.cooldownMs, g_cfg.alertGuards);
    Log("Sounds: Fire=%s Impact=%s On=%s Off=%s Empty=%s", g_cfg.fireSound, g_cfg.impactSound, g_cfg.onSound,
        g_cfg.offSound, g_cfg.emptySound);
    int build = scc::GameBuild();
    Log("Game build: %s", scc::BuildName(build));
    if (build == scc::BUILD_UNKNOWN || !Install()) {
        Log("Unsupported game build; nothing was changed");
        return TRUE;
    }
    if (!InstallLevelGenAnyBuild() && build == scc::BUILD_UBI2015)
        Log("Map load counter not hooked (%08X); cached sounds are not dropped after a map load", 0x007A1D92);
    Log("Hooks installed");
    return TRUE;
}
