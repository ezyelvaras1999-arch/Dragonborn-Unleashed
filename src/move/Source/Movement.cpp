// Movement.cpp - movimento direcional e camara livre (Skyrim LE 1.9.32)
//
// Modulo do Dragonborn Unleashed. Reescreve o vetor de movimento e a rotacao do
// jogador (ganchos do MovementHandler e do ThirdPersonState), com a camara livre
// do rato. O plugin principal (DragonbornUnleashed.cpp) e o unico consumidor de
// input: reencaminha as teclas e o stick para DU_MoveControl / DU_MoveStick e e
// chamado de volta por DU_AfterCameraUpdate (hook unico da camara).
// Sem menu proprio, sem ImGui, sem Detours: o menu e so o KHA-OS (KhaosHost.h).

#define _CRT_SECURE_NO_WARNINGS

#include <Windows.h>
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif
extern "C" bool __cdecl DU_TargetOwnsRotation();
extern "C" bool __cdecl DU_MoveAllowed();
#include <Psapi.h>
#include <cstdint>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <float.h>
#include <ctype.h>

#pragma comment(lib, "Psapi.lib")

#include "common/ITypes.h"
#include "skse/skse_version.h"
#include "skse/PluginAPI.h"
#include "skse/GameAPI.h"

// ---- minimal SKSE global we provide via SKSEGlobals.cpp ----
class PlayerCharacter;
extern PlayerCharacter** g_thePlayer;

// ============================================================================
// Minimal input declarations (avoid legacy GameInput/GameTypes include issues)
// ============================================================================

enum
{
    kDeviceType_Keyboard = 0,
    kDeviceType_Mouse,
    kDeviceType_Gamepad
};

enum EventResult
{
    kEvent_Continue = 0,
    kEvent_Abort
};

struct BSFixedString
{
    const char* data;
};


class InputEventDispatcher;
class TESObjectREFR;
class Actor;
class TESObjectCELL;


template <typename T>
class BSTEventSink
{
public:
    virtual ~BSTEventSink() {}
    virtual EventResult ReceiveEvent(T* evn, InputEventDispatcher* dispatcher) = 0;
};

class BSInputDevice
{
public:
    virtual UInt32 Unk_01(void);
    virtual void   Unk_02(float unk1);
    virtual void   Unk_03(void);
    virtual bool   IsEnabled(void);
    virtual        ~BSInputDevice();
    virtual void   Unk_06(void);
};

class InputEvent
{
public:
    enum
    {
        kEventType_Button = 0,
        kEventType_MouseMove,
        kEventType_Char,
        kEventType_Thumbstick,
        kEventType_DeviceConnect,
        kEventType_Kinect
    };

    virtual                 ~InputEvent();
    virtual bool            IsIDEvent();
    virtual BSFixedString* GetControlID();

    UInt32      deviceType; // 04
    UInt32      eventType;  // 08
    InputEvent* next;       // 0C
};

class IDEvent
{
public:
    BSFixedString controlID; // 00
};

class ButtonEvent : public IDEvent, public InputEvent
{
public:
    virtual                 ~ButtonEvent();
    virtual bool            IsIDEvent();
    virtual BSFixedString* GetControlID();

    UInt32  keyMask; // 14
    UInt32  flags;   // 18
    float   timer;   // 1C
};


class InputEventDispatcher
{
public:
    UInt8          pad030[0x30];
    BSInputDevice* keyboard; // 30
    BSInputDevice* mouse;    // 34
    BSInputDevice* gamepad;  // 38

    MEMBER_FN_PREFIX(InputEventDispatcher);
    DEFINE_MEMBER_FN(AddEventSink_Internal, void, 0x006E3E30, BSTEventSink<InputEvent*>* sink);

    void AddEventSink(BSTEventSink<InputEvent*>* sink)
    {
        CALL_MEMBER_FN(this, AddEventSink_Internal)(sink);
    }
};


class InputStringHolder
{
public:
    void* unk00;                    // 000
    BSFixedString forward;          // 004
    BSFixedString back;             // 008
    BSFixedString strafeLeft;       // 00C
    BSFixedString strafeRight;      // 010
    BSFixedString move;             // 014
    BSFixedString look;             // 018
    BSFixedString activate;         // 01C
    BSFixedString leftAttack;       // 020
    BSFixedString rightAttack;      // 024
    BSFixedString dualAttack;       // 028
    BSFixedString forceRelease;     // 02C
    BSFixedString pause;            // 030
    BSFixedString readyWeapon;      // 034
    BSFixedString togglePOV;        // 038
    BSFixedString jump;             // 03C
    BSFixedString journal;          // 040
    BSFixedString sprint;           // 044
    BSFixedString sneak;            // 048

    static InputStringHolder* GetSingleton(void)
    {
        return *((InputStringHolder**)0x01B2E388);
    }
};

// ---------------------------- Logger ----------------------------
extern "C" void __cdecl DU_LogLine(const char* line);
static bool gLoggingEnabled = false; // chave Movement.Logging.Enabled do ini principal; o texto vai para o log do plugin

static void Log(const char* fmt, ...)
{
    if (!gLoggingEnabled) return;

    char buf[1536];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    DU_LogLine(buf);
}


// ---------------------------- Utils ----------------------------
static bool GetExeBase(uintptr_t& outBase)
{
    // PERF1: TESV.exe never relocates after process startup. Cache the module base
    // instead of calling GetModuleHandleA(nullptr) from hot-path helper lookups.
    static uintptr_t sExeBase = 0;
    if (!sExeBase)
        sExeBase = (uintptr_t)GetModuleHandleA(nullptr);
    outBase = sExeBase;
    return outBase != 0;
}

static bool IsReadablePtr(const void* p, size_t sz)
{
    if (!p || sz == 0) return false;

    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;

    uintptr_t start = (uintptr_t)p;
    uintptr_t end = start + sz;
    uintptr_t rEnd = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    return end <= rEnd;
}

static bool PatchVFunc(void** vtbl, int index, void* hook, void** origOut)
{
    DWORD oldProt = 0;
    void** slot = &vtbl[index];
    if (!IsReadablePtr(slot, sizeof(void*))) return false;
    // Do not replace another plugin's vtable entry.
    HMODULE owner = nullptr, self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&PatchVFunc, &self);
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)*slot, &owner) || (owner != GetModuleHandleA(nullptr) && owner != self)) return false;

    if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt)) return false;

    if (origOut) *origOut = *slot;
    *slot = hook;

    VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
    return true;
}

static inline bool IsFinite(float x) { return _finite(x) != 0; }

static inline float WrapPi(float a)
{
    while (a > 3.14159265358979323846f) a -= 6.28318530717958647692f;
    while (a < -3.14159265358979323846f) a += 6.28318530717958647692f;
    return a;
}

static inline float WrapTwoPi(float a)
{
    while (a >= 6.28318530717958647692f) a -= 6.28318530717958647692f;
    while (a < 0.0f) a += 6.28318530717958647692f;
    return a;
}

static inline void Rotate2D(float& x, float& y, float ang)
{
    float c = cosf(ang);
    float s = sinf(ang);
    float nx = x * c - y * s;
    float ny = x * s + y * c;
    x = nx;
    y = ny;
}

// ---------------------------- External Lock On bridge ----------------------------
// Move does NOT own lock-on anymore.
// The external Lock On DLL keeps its own target/aim logic and exports state.
// Move only asks: "is Lock On active?" If yes, LM/camera ownership backs off.
typedef bool(__cdecl* FnExternalLockOnIsActive)();
typedef UInt32(__cdecl* FnExternalLockOnGetTargetHandle)();
typedef bool(__cdecl* FnExternalLockOnToggleFromPOV)();

static HMODULE gExternalLockOnModule = nullptr;
static FnExternalLockOnIsActive gExternalLockOn_IsActive = nullptr;
static FnExternalLockOnGetTargetHandle gExternalLockOn_GetTargetHandle = nullptr;
static FnExternalLockOnToggleFromPOV gExternalLockOn_ToggleFromPOV = nullptr;
static bool gExternalLockOnDetectedLogged = false;
static bool gExternalLockOnMissingLogged = false;
static DWORD gExternalLockOnNextProbeMs = 0;

// Explicit SLO/Lock-On compatibility gate.
// When external Lock On is active, Move must not own LM yaw/movement.
// This lets the external lock-on own target/facing.
static bool     gExternalLockOnCompatEnabled = true;
static bool     gExternalLockOnDisableLMWhenActive = true;
static bool     gExternalLockOnVerbose = false;
static uint32_t gExternalLockOnReleaseBlockMs = 120;
static uint32_t gExternalLockOnReleaseBlockUntilMs = 0;
static bool     gExternalLockOnHadSample = false;
static bool     gExternalLockOnLastActive = false;
static bool     gExternalLockOnPushedActive = false;
static UInt32   gExternalLockOnPushedTargetHandle = 0;
static DWORD    gExternalLockOnPushUntilMs = 0;


static inline bool IsExternalLockOnPushedActive()
{
    return gExternalLockOnPushedActive && GetTickCount() < gExternalLockOnPushUntilMs;
}


static bool TryBindExternalLockOn(bool forceLog)
{
    if (gExternalLockOn_IsActive)
        return true;

    const DWORD now = GetTickCount();
    if (!forceLog && now < gExternalLockOnNextProbeMs)
        return false;

    gExternalLockOnNextProbeMs = now + 2000;

    HMODULE mod = GetModuleHandleA("LockOn.dll");
    if (!mod)
        mod = GetModuleHandleA("SimpleLockOn.dll"); // legacy fallback only

    if (!mod)
    {
        if (forceLog || !gExternalLockOnMissingLogged)
        {
            Log("LOCKON BRIDGE: external Lock On not detected yet (expected LockOn.dll)");
            gExternalLockOnMissingLogged = true;
        }
        return false;
    }

    gExternalLockOnModule = mod;

    gExternalLockOn_IsActive =
        (FnExternalLockOnIsActive)GetProcAddress(mod, "DU_IsLockOnActive");
    if (!gExternalLockOn_IsActive)
        gExternalLockOn_IsActive =
            (FnExternalLockOnIsActive)GetProcAddress(mod, "LockOn_IsActive");
    if (!gExternalLockOn_IsActive)
        gExternalLockOn_IsActive =
            (FnExternalLockOnIsActive)GetProcAddress(mod, "DU_IsSimpleLockOnActive");
    if (!gExternalLockOn_IsActive)
        gExternalLockOn_IsActive =
            (FnExternalLockOnIsActive)GetProcAddress(mod, "SLO_IsLockOnActive");

    gExternalLockOn_GetTargetHandle =
        (FnExternalLockOnGetTargetHandle)GetProcAddress(mod, "DU_GetLockOnTargetHandle");
    if (!gExternalLockOn_GetTargetHandle)
        gExternalLockOn_GetTargetHandle =
            (FnExternalLockOnGetTargetHandle)GetProcAddress(mod, "LockOn_GetTargetRefHandle");
    if (!gExternalLockOn_GetTargetHandle)
        gExternalLockOn_GetTargetHandle =
            (FnExternalLockOnGetTargetHandle)GetProcAddress(mod, "DU_GetSimpleLockOnTargetHandle");
    if (!gExternalLockOn_GetTargetHandle)
        gExternalLockOn_GetTargetHandle =
            (FnExternalLockOnGetTargetHandle)GetProcAddress(mod, "SLO_GetTargetRefHandle");

    gExternalLockOn_ToggleFromPOV =
        (FnExternalLockOnToggleFromPOV)GetProcAddress(mod, "LockOn_ToggleFromPOV");

    if (!gExternalLockOn_IsActive)
    {
        if (forceLog || !gExternalLockOnDetectedLogged)
        {
            Log("LOCKON BRIDGE: DLL found, but active-state export is missing");
            gExternalLockOnDetectedLogged = true;
        }
        return false;
    }

    if (forceLog || !gExternalLockOnDetectedLogged)
    {
        Log("LOCKON BRIDGE: external Lock On detected module=%p IsActive=%p GetTarget=%p TogglePOV=%p",
            mod, gExternalLockOn_IsActive, gExternalLockOn_GetTargetHandle, gExternalLockOn_ToggleFromPOV);
        gExternalLockOnDetectedLogged = true;
    }

    return true;
}

static inline bool IsExternalLockOnActive()
{
    if (IsExternalLockOnPushedActive())
        return true;

    if (!TryBindExternalLockOn(false))
        return false;

    return gExternalLockOn_IsActive ? gExternalLockOn_IsActive() : false;
}

static inline UInt32 GetExternalLockOnTargetHandle()
{
    if (IsExternalLockOnPushedActive())
        return gExternalLockOnPushedTargetHandle;

    if (!TryBindExternalLockOn(false))
        return 0;

    return gExternalLockOn_GetTargetHandle ? gExternalLockOn_GetTargetHandle() : 0;
}


typedef void  (__cdecl* FnSLOVoid)();
typedef UInt32(__cdecl* FnSLOGetUInt)();
typedef void  (__cdecl* FnSLOSetUInt)(UInt32);
typedef bool  (__cdecl* FnSLOGetBool)();
typedef void  (__cdecl* FnSLOSetBool)(bool);


// Runtime key-capture for the Lock On panel.
// SLO keycode scheme: keyboard 0-255, mouse 256-265, gamepad 266-281.
enum SLOKeyCaptureTarget
{
    kSLOCapture_None = 0,
    kSLOCapture_LockOn,
    kSLOCapture_SwitchTarget
};


// Runtime key-capture for Move' TK Dodge assist key.
// This does not edit TK Dodge's own MCM/ESP setting; it only tells Move
// which button should open the temporary yaw/AxisX-Y assist window.
enum TKDodgeKeyCaptureTarget
{
    kTKCapture_None = 0,
    kTKCapture_KeyboardOrMouse,
    kTKCapture_Gamepad
};


// ---------------------------- INI ----------------------------
// As definicoes do movimento vivem no ini principal (DragonbornUnleashed.ini), em seccoes "Movement.<nome>".
extern "C" const char* __cdecl DU_IniPath();
static const char* kIniPath = "";
static int MvIniInt(const char* section, const char* key, int def, const char*)
{
    char sec[96];
    _snprintf_s(sec, sizeof(sec), _TRUNCATE, "Movement.%s", section ? section : "General");
    return (int)GetPrivateProfileIntA(sec, key, def, DU_IniPath());
}
static DWORD MvIniStr(const char* section, const char* key, const char* def, char* out, DWORD n, const char*)
{
    char sec[96];
    _snprintf_s(sec, sizeof(sec), _TRUNCATE, "Movement.%s", section ? section : "General");
    return GetPrivateProfileStringA(sec, key, def, out, n, DU_IniPath());
}

static bool     gLMEnabled = true;          // hard master on/off
static bool     gForceDisableLM = false;    // hard manual off from ini
static bool     gAlwaysForward = true;
static bool     gDecoupleCam = true;
static bool     gEnableYaw = true;
static bool     gVerbose = false;

// Build 33: camera ownership compatibility. Move yields directional yaw/freeRotation
// to dialogue-camera mods while Dialogue Menu is active, then resumes from the
// camera that is actually visible instead of restoring a stale LM snapshot.
// Enhanced Camera is detected independently; beast-form fake first-person is
// treated as external camera ownership when its corresponding EC INI policy is enabled.
static bool     gCameraCompatEnabled = true;
static bool     gConversationCameraCompatEnabled = true;
static bool     gConversationCameraYieldAnyDialogue = false;
static UInt32   gConversationCameraReleaseMs = 250;
static bool     gEnhancedCameraCompatEnabled = true;
static bool     gEnhancedCameraBeastFormYield = true;
static bool     gCameraCompatVerbose = false;
static bool     gEnhancedCameraPresent = false;
static HMODULE  gEnhancedCameraModule = nullptr;
static const UInt32* gEnhancedCameraEffectiveFirstPerson = nullptr;
static bool     gEnhancedCameraV14StateMapped = false;
static bool     gAlternateConversationCameraPresent = false;
static bool     gFaceToFaceConversationPresent = false;
static DWORD    gCameraCompatNextProbeMs = 0;
static DWORD    gConversationCameraReleaseUntilMs = 0;
static DWORD    gCameraCompatDecisionUntilMs = 0;
static bool     gEnhancedCameraIniWerewolfFirstPerson = true;
static bool     gEnhancedCameraIniVampireLordFirstPerson = true;

static bool     gEnablePOVZoomGate = false; // camera-safety default: POV gate is optional
static bool     gPOVGateGamepadOnly = true;
static uint32_t gPOVHoldThresholdMs = 250;
static uint32_t gPOVRecoverBlockMs = 220;
static bool     gRestoreSavedFreeRotAfterPOV = true;

static uint32_t gMoveVecX = 0x00;
static uint32_t gMoveVecY = 0x04;

// Vtable RVAs (LE 1.9.32)
static uint32_t gMovementVtblRVA = 0x00CD4594;
static uint32_t gThirdPersonVtblRVA = 0x00CE29EC;

// ThirdPersonState vfunc index
static int      gThirdPersonManagerIndex = 13;
static bool     gSkipManagerOriginal = true;
static bool     gZeroFreeRotOnEnable = false;

// ThirdPersonState offsets
static uint32_t gTPS_FreeRotX_Off = 0xAC;
static uint32_t gTPS_FreeRotY_Off = 0xB0;
static uint32_t gTPS_FreeRotEnabled_Off = 0xB4;

// Yaw tuning
static float    gYawMaxDegPerSec = 720.0f;
static float    gYawDeadZone = 0.08f;
static bool     gYawCompensateFreeRot = true;


// Third-person mode toggles / hotkeys
static bool     gEnableSheathed = true;
static bool     gEnableUnsheathed = true;


static inline bool PollExternalLockOnCompatState(const char* reason)
{
    if (!gExternalLockOnCompatEnabled)
        return false;

    const bool active = IsExternalLockOnActive();
    const UInt32 now = GetTickCount();

    if (!gExternalLockOnHadSample || active != gExternalLockOnLastActive)
    {
        if (gExternalLockOnVerbose || gVerbose)
        {
            Log("LOCKON COMPAT: state=%d reason=%s target=0x%08X",
                active ? 1 : 0, reason ? reason : "?", GetExternalLockOnTargetHandle());
        }

        if (!active && gExternalLockOnHadSample && gExternalLockOnLastActive && gExternalLockOnReleaseBlockMs > 0)
        {
            gExternalLockOnReleaseBlockUntilMs = now + gExternalLockOnReleaseBlockMs;
            if (gExternalLockOnVerbose || gVerbose)
                Log("LOCKON COMPAT: release block until=%u ms=%u", gExternalLockOnReleaseBlockUntilMs, gExternalLockOnReleaseBlockMs);
        }

        gExternalLockOnHadSample = true;
        gExternalLockOnLastActive = active;
    }


    return active;
}

static inline bool ShouldExternalLockOnDisableLM(const char* reason)
{
    if (!gExternalLockOnCompatEnabled || !gExternalLockOnDisableLMWhenActive)
        return false;

    if (PollExternalLockOnCompatState(reason))
        return true;

    if (gExternalLockOnReleaseBlockMs > 0 && GetTickCount() < gExternalLockOnReleaseBlockUntilMs)
        return true;

    return false;
}


// ActorState / weapon / aim helpers (LE)
enum AimFollowMode
{
    kAimFollow_CharacterFollowsCamera = 0,
    kAimFollow_CameraFollowsCharacter = 1
};

static int      gArcheryAimFollowMode = kAimFollow_CharacterFollowsCamera;

static bool     gMagicAimVanillaMode = false;
static int      gMagicAimFollowMode = kAimFollow_CharacterFollowsCamera;

static bool     gDisableOnHorseArcheryAim = true;
static uint32_t gArcheryAimReleaseMs = 100;
static uint32_t gMagicAimReleaseMs = 100;
static bool     gAimReacquireFromCurrentCamera = true;
static bool     gAimReacquirePending = false;
static uint32_t gWeaponTransitionReleaseMs = 80;

static const uint32_t kActorStateFlags04_Off = 0x68; // Actor + 0x64 + ActorState.flags04
static const uint32_t kActorStateFlags08_Off = 0x6C; // Actor + 0x64 + ActorState.flags08
static const uint32_t kActorProcessManager_Off = 0x88;
static const uint32_t kActorProcessEquippedLeft_Off = 0x68;
static const uint32_t kActorProcessEquippedRight_Off = 0x6C; // ActorProcessManager + equippedObject[1]
static const uint32_t kTESForm_FormType_Off = 0x12;
static const uint32_t kTESForm_FormId_Off = 0x0C;
static const uint32_t kTESObjectWEAP_Type_Off = 0xF1; // TESObjectWEAP + GameData.type

enum
{
    kFormType_Spell = 22,
    kFormType_Scroll = 23,
    kFormType_Weapon = 41,

    kWeaponType_Bow = 7,
    kWeaponType_CrossBow = 9,
    kWeaponType_Bow2 = 17,
    kWeaponType_CBow = 19,

    kAttackState_None = 0,
    kAttackState_BowDraw = 8,
    kAttackState_BowAttached = 9,
    kAttackState_BowDrawn = 10,
    kAttackState_BowReleasing = 11,
    kAttackState_BowReleased = 12
};

static bool ReadIniBoolCompat(const char* section, const char* primaryKey, const char* legacyKey, bool defaultValue)
{
    int value = MvIniInt(section, primaryKey, -1, kIniPath);
    if (value == -1 && legacyKey && legacyKey[0])
        value = MvIniInt(section, legacyKey, defaultValue ? 1 : 0, kIniPath);
    if (value == -1)
        value = defaultValue ? 1 : 0;
    return value != 0;
}

static uint32_t ReadIniUIntCompat(const char* section, const char* primaryKey, const char* legacyKey, uint32_t defaultValue)
{
    int value = MvIniInt(section, primaryKey, -2147483647, kIniPath);
    if (value == -2147483647 && legacyKey && legacyKey[0])
        value = MvIniInt(section, legacyKey, (int)defaultValue, kIniPath);
    if (value == -2147483647)
        value = (int)defaultValue;
    return (uint32_t)value;
}

static void LoadIni()
{
    gLMEnabled = MvIniInt("General", "LMEnabled", gLMEnabled ? 1 : 0, kIniPath) != 0;
    gForceDisableLM = MvIniInt("General", "ForceDisableLM", gForceDisableLM ? 1 : 0, kIniPath) != 0;
    gAlwaysForward = MvIniInt("General", "AlwaysForward", gAlwaysForward ? 1 : 0, kIniPath) != 0;
    gDecoupleCam = MvIniInt("General", "DecoupleCam", gDecoupleCam ? 1 : 0, kIniPath) != 0;
    gEnableYaw = MvIniInt("General", "EnableYaw", gEnableYaw ? 1 : 0, kIniPath) != 0;
    gLoggingEnabled = MvIniInt("Logging", "Enabled", gLoggingEnabled ? 1 : 0, kIniPath) != 0;
    gVerbose = MvIniInt("General", "Verbose", gVerbose ? 1 : 0, kIniPath) != 0;

    gCameraCompatEnabled = ReadIniBoolCompat("CameraCompatibility", "Enabled", "", gCameraCompatEnabled);
    gConversationCameraCompatEnabled = ReadIniBoolCompat("CameraCompatibility", "ConversationCameras", "", gConversationCameraCompatEnabled);
    gConversationCameraYieldAnyDialogue = ReadIniBoolCompat("CameraCompatibility", "YieldAnyDialogue", "", gConversationCameraYieldAnyDialogue);
    gConversationCameraReleaseMs = ReadIniUIntCompat("CameraCompatibility", "DialogueReleaseMs", "", gConversationCameraReleaseMs);
    gEnhancedCameraCompatEnabled = ReadIniBoolCompat("CameraCompatibility", "EnhancedCamera", "", gEnhancedCameraCompatEnabled);
    gEnhancedCameraBeastFormYield = ReadIniBoolCompat("CameraCompatibility", "EnhancedCameraBeastFormYield", "", gEnhancedCameraBeastFormYield);
    gCameraCompatVerbose = ReadIniBoolCompat("CameraCompatibility", "Verbose", "", gCameraCompatVerbose);
    if (gConversationCameraReleaseMs > 2000u) gConversationCameraReleaseMs = 2000u;
    gCameraCompatDecisionUntilMs = 0;
    gCameraCompatNextProbeMs = 0;
    if (!gLoggingEnabled)
    {
        gVerbose = false;
        gExternalLockOnVerbose = false;
        gCameraCompatVerbose = false;
    }

    char buf[64]{};

    buf[0] = 0;

    gEnablePOVZoomGate = MvIniInt("ZoomGate", "EnablePOVZoomGate", gEnablePOVZoomGate ? 1 : 0, kIniPath) != 0;
    gPOVGateGamepadOnly = MvIniInt("ZoomGate", "GamepadOnly", gPOVGateGamepadOnly ? 1 : 0, kIniPath) != 0;
    gPOVHoldThresholdMs = (uint32_t)MvIniInt("ZoomGate", "HoldThresholdMs", (int)gPOVHoldThresholdMs, kIniPath);
    gPOVRecoverBlockMs = (uint32_t)MvIniInt("ZoomGate", "RecoverBlockMs", (int)gPOVRecoverBlockMs, kIniPath);
    gRestoreSavedFreeRotAfterPOV = MvIniInt("ZoomGate", "RestoreSavedFreeRotAfterPOV", gRestoreSavedFreeRotAfterPOV ? 1 : 0, kIniPath) != 0;

    gThirdPersonManagerIndex = MvIniInt("ThirdPerson", "ManagerIndex", gThirdPersonManagerIndex, kIniPath);
    gSkipManagerOriginal = MvIniInt("ThirdPerson", "SkipManagerOriginal", gSkipManagerOriginal ? 1 : 0, kIniPath) != 0;
    gZeroFreeRotOnEnable = MvIniInt("ThirdPerson", "ZeroFreeRotOnEnable", gZeroFreeRotOnEnable ? 1 : 0, kIniPath) != 0;
    gEnableSheathed = ReadIniBoolCompat("ThirdPerson", "EnableSheathed", "EnableThirdPerson1", gEnableSheathed);
    gEnableUnsheathed = ReadIniBoolCompat("ThirdPerson", "EnableUnsheathed", "EnableThirdPerson2", gEnableUnsheathed);

    // Bow aim is always vanilla on foot. The old directional toggle is no longer
    // a runtime policy; keep only the legacy disable mirror for compatibility.

    // Magic is directional by default. Only the new explicit Vanilla Mode key
    // changes that policy. Build 26/legacy aim keys are intentionally ignored on
    // load so an old test INI cannot silently turn vanilla aim back on forever.
    const int magicAimVanillaIni =
        MvIniInt("ThirdPerson", "MagicAimVanillaMode", -1, kIniPath);
    gMagicAimVanillaMode = magicAimVanillaIni >= 0 ? (magicAimVanillaIni != 0) : false;

    gArcheryAimFollowMode = MvIniInt("ThirdPerson", "ArcheryAimFollowMode", gArcheryAimFollowMode, kIniPath);
    if (gArcheryAimFollowMode < kAimFollow_CharacterFollowsCamera || gArcheryAimFollowMode > kAimFollow_CameraFollowsCharacter)
        gArcheryAimFollowMode = kAimFollow_CharacterFollowsCamera;

    gMagicAimFollowMode = MvIniInt("ThirdPerson", "MagicAimFollowMode", gMagicAimFollowMode, kIniPath);
    if (gMagicAimFollowMode < kAimFollow_CharacterFollowsCamera || gMagicAimFollowMode > kAimFollow_CameraFollowsCharacter)
        gMagicAimFollowMode = kAimFollow_CharacterFollowsCamera;

    gArcheryAimReleaseMs = (uint32_t)MvIniInt("ThirdPerson", "ArcheryAimReleaseMs", (int)gArcheryAimReleaseMs, kIniPath);
    gMagicAimReleaseMs = (uint32_t)MvIniInt("ThirdPerson", "MagicAimReleaseMs", (int)gMagicAimReleaseMs, kIniPath);
    gAimReacquireFromCurrentCamera = ReadIniBoolCompat("ThirdPerson", "AimReacquireFromCurrentCamera", "", gAimReacquireFromCurrentCamera);
    gWeaponTransitionReleaseMs = (uint32_t)MvIniInt("ThirdPerson", "WeaponTransitionReleaseMs", (int)gWeaponTransitionReleaseMs, kIniPath);
    gDisableOnHorseArcheryAim = ReadIniBoolCompat("Horse", "DisableOnHorseArcheryAim", "", gDisableOnHorseArcheryAim);

    gTPS_FreeRotX_Off = (uint32_t)MvIniInt("ThirdPerson", "FreeRotXOff", (int)gTPS_FreeRotX_Off, kIniPath);
    gTPS_FreeRotY_Off = (uint32_t)MvIniInt("ThirdPerson", "FreeRotYOff", (int)gTPS_FreeRotY_Off, kIniPath);
    gTPS_FreeRotEnabled_Off = (uint32_t)MvIniInt("ThirdPerson", "FreeRotEnabledOff", (int)gTPS_FreeRotEnabled_Off, kIniPath);


    // Internal Move lock-on is retired permanently.
    // Do not read [LockOn] from Move.ini. The external Lock On DLL owns this domain.

    gExternalLockOnCompatEnabled = ReadIniBoolCompat("ExternalLockOnCompat", "Enabled", "", gExternalLockOnCompatEnabled);
    gExternalLockOnDisableLMWhenActive = ReadIniBoolCompat("ExternalLockOnCompat", "DisableLMWhenActive", "", gExternalLockOnDisableLMWhenActive);
    gExternalLockOnReleaseBlockMs = ReadIniUIntCompat("ExternalLockOnCompat", "ReleaseBlockMs", "", gExternalLockOnReleaseBlockMs);
    gExternalLockOnVerbose = ReadIniBoolCompat("ExternalLockOnCompat", "Verbose", "", gExternalLockOnVerbose);

    gMoveVecX = (uint32_t)MvIniInt("Movement", "MoveVecX", (int)gMoveVecX, kIniPath);
    gMoveVecY = (uint32_t)MvIniInt("Movement", "MoveVecY", (int)gMoveVecY, kIniPath);

    // Legacy diagnostic key only. Build 28 always follows the real live LM gate.
    if (!gLoggingEnabled)
    {
        gVerbose = false;
        gExternalLockOnVerbose = false;
        gCameraCompatVerbose = false;
    }
    // Native runtime replaces TKPlugin direction/axis patching completely. Old INIs may
    // still contain experimental Build/F5 values; fail closed so they cannot fight the
    // RE-style native input/graph route or external Lock-On.
    buf[0] = 0;

    MvIniStr("Yaw", "MaxDegPerSec", "", buf, sizeof(buf), kIniPath);
    if (buf[0]) gYawMaxDegPerSec = (float)atof(buf);

    MvIniStr("Yaw", "DeadZone", "", buf, sizeof(buf), kIniPath);
    if (buf[0]) gYawDeadZone = (float)atof(buf);

    gYawCompensateFreeRot = MvIniInt("Yaw", "CompensateFreeRot", gYawCompensateFreeRot ? 1 : 0, kIniPath) != 0;


    Log("INI: LMEnabled=%d ForceDisableLM=%d AF=%d Decouple=%d Yaw=%d Verbose=%d Logging=%d",
        gLMEnabled ? 1 : 0, gForceDisableLM ? 1 : 0,
        gAlwaysForward ? 1 : 0, gDecoupleCam ? 1 : 0,
        gEnableYaw ? 1 : 0, gVerbose ? 1 : 0, gLoggingEnabled ? 1 : 0);
    Log("INI: POVGate Enable=%d GamepadOnly=%d HoldMs=%u RecoverMs=%u RestoreSavedFreeRot=%d",
        gEnablePOVZoomGate ? 1 : 0, gPOVGateGamepadOnly ? 1 : 0,
        gPOVHoldThresholdMs, gPOVRecoverBlockMs, gRestoreSavedFreeRotAfterPOV ? 1 : 0);
    Log("INI: ThirdPerson EnableSheathed=%d EnableUnsheathed=%d BowAim{Vanilla=1 Follow=%d} MagicAim{VanillaMode=%d Follow=%d} ArcheryAimReleaseMs=%u MagicAimReleaseMs=%u WeaponTransitionReleaseMs=%u",
        gEnableSheathed ? 1 : 0, gEnableUnsheathed ? 1 : 0,
        gArcheryAimFollowMode,
        gMagicAimVanillaMode ? 1 : 0, gMagicAimFollowMode,
        gArcheryAimReleaseMs, gMagicAimReleaseMs, gWeaponTransitionReleaseMs);
    Log("INI: Horse DisableOnHorseArcheryAim=%d", gDisableOnHorseArcheryAim ? 1 : 0);
    Log("INI: ExternalLockOnCompat Enable=%d DisableLM=%d ReleaseBlockMs=%u Verbose=%d",
        gExternalLockOnCompatEnabled ? 1 : 0, gExternalLockOnDisableLMWhenActive ? 1 : 0,
        gExternalLockOnReleaseBlockMs, gExternalLockOnVerbose ? 1 : 0);
    Log("INI: internal Move LockOn is HARD OFF. External Lock On bridge will be probed at runtime.");
}

// ---------------------------- Camera state gate ----------------------------
static const uintptr_t kPlayerCameraSingletonAddr = 0x012E7288;
static const uintptr_t kPlayerCamera_CameraState_Off = 0x20;
static const uintptr_t kPlayerCamera_CameraStates_Off = 0x6C;

enum
{
    kCameraState_FirstPerson = 0,
    kCameraState_AutoVanity,
    kCameraState_VATS,
    kCameraState_Free,
    kCameraState_IronSights,
    kCameraState_Furniture,
    kCameraState_Transition,
    kCameraState_TweenMenu,
    kCameraState_ThirdPerson1,
    kCameraState_ThirdPerson2,
    kCameraState_Horse,
    kCameraState_Bleedout,
    kCameraState_Dragon,
    kNumCameraStates
};

static inline void* GetPlayerCameraRaw()
{
    void** ppCam = (void**)kPlayerCameraSingletonAddr;
    if (!IsReadablePtr(ppCam, sizeof(void*))) return nullptr;
    return *ppCam;
}

static inline void* GetCurrentCameraStateRaw(void* playerCamera)
{
    if (!playerCamera) return nullptr;
    void** pState = (void**)((uint8_t*)playerCamera + kPlayerCamera_CameraState_Off);
    if (!IsReadablePtr(pState, sizeof(void*))) return nullptr;
    return *pState;
}

static inline void* GetCameraStateByIndexRaw(void* playerCamera, int index)
{
    if (!playerCamera) return nullptr;
    if (index < 0 || index >= kNumCameraStates) return nullptr;
    void** states = (void**)((uint8_t*)playerCamera + kPlayerCamera_CameraStates_Off);
    if (!IsReadablePtr(states, sizeof(void*) * kNumCameraStates)) return nullptr;
    return states[index];
}

// ---------------------------- ThirdPersonState tracking ----------------------------
static void* gLastTPS = nullptr;
static DWORD gLastTPSSeenMs = 0;
static void* gLearnedTPS_Sheathed = nullptr;
static void* gLearnedTPS_Unsheathed = nullptr;
static bool  gLastTPSWasSheathed = false;


static inline PlayerCharacter* GetPlayer();
static bool IsPlayerAIDriven_TDM_LE();
static inline void SetActorYaw(PlayerCharacter* pc, float yaw);
static inline uint32_t GetActorWeaponState(PlayerCharacter* pc);

struct CameraStateSnapshot
{
    void* camera;
    void* current;
    void* firstPersonState;
    void* thirdPerson1State;
    void* thirdPerson2State;
    void* transitionState;
    void* horseState;
    bool valid;
    bool firstPerson;
    bool thirdPerson;
    bool transition;
    bool horse;

    CameraStateSnapshot()
        : camera(nullptr), current(nullptr), firstPersonState(nullptr),
          thirdPerson1State(nullptr), thirdPerson2State(nullptr),
          transitionState(nullptr), horseState(nullptr), valid(false),
          firstPerson(false), thirdPerson(false), transition(false), horse(false)
    {
    }
};

static bool SampleCameraStateSnapshot(CameraStateSnapshot& out)
{
    out = CameraStateSnapshot();

    // PERF2: validate PlayerCamera/currentState/cameraStates once and derive all
    // hot camera predicates from the same sample. This avoids repeating the
    // same VirtualQuery chain for first/third/transition/horse checks.
    void** ppCam = (void**)kPlayerCameraSingletonAddr;
    if (!IsReadablePtr(ppCam, sizeof(void*)) || !*ppCam)
        return false;

    out.camera = *ppCam;

    void** pCurrent = (void**)((uint8_t*)out.camera + kPlayerCamera_CameraState_Off);
    void** states = (void**)((uint8_t*)out.camera + kPlayerCamera_CameraStates_Off);
    if (!IsReadablePtr(pCurrent, sizeof(void*)) ||
        !IsReadablePtr(states, sizeof(void*) * kNumCameraStates))
        return false;

    out.current = *pCurrent;
    out.firstPersonState = states[kCameraState_FirstPerson];
    out.thirdPerson1State = states[kCameraState_ThirdPerson1];
    out.thirdPerson2State = states[kCameraState_ThirdPerson2];
    out.transitionState = states[kCameraState_Transition];
    out.horseState = states[kCameraState_Horse];

    out.valid = out.current != nullptr;
    out.firstPerson = out.valid && out.current == out.firstPersonState;
    out.thirdPerson = out.valid &&
        (out.current == out.thirdPerson1State ||
         out.current == out.thirdPerson2State ||
         (gLearnedTPS_Sheathed && out.current == gLearnedTPS_Sheathed) ||
         (gLearnedTPS_Unsheathed && out.current == gLearnedTPS_Unsheathed));
    out.transition = out.valid && out.current == out.transitionState;
    out.horse = out.valid && out.current == out.horseState;
    return out.valid;
}

static inline bool IsFirstPersonNow()
{
    CameraStateSnapshot camera;
    return SampleCameraStateSnapshot(camera) && camera.firstPerson;
}

// ---------------------------- Build 33 camera compatibility ----------------------------
enum CameraCompatYieldReason
{
    kCameraCompat_None = 0,
    kCameraCompat_Dialogue,
    kCameraCompat_EnhancedCameraBeast
};

static CameraCompatYieldReason gCameraCompatLastReason = kCameraCompat_None;

static const char* CameraCompatReasonName(CameraCompatYieldReason reason)
{
    switch (reason)
    {
    case kCameraCompat_Dialogue: return "DialogueCamera";
    case kCameraCompat_EnhancedCameraBeast: return "EnhancedCameraBeast";
    default: return "None";
    }
}

static void RefreshCameraCompatibilityModules(bool forceProbe)
{
    if (!gCameraCompatEnabled)
        return;

    const DWORD now = GetTickCount();
    if (!forceProbe && now < gCameraCompatNextProbeMs)
        return;
    gCameraCompatNextProbeMs = now + 2000;

    const bool oldEC = gEnhancedCameraPresent;
    const bool oldACC = gAlternateConversationCameraPresent;
    const bool oldF2F = gFaceToFaceConversationPresent;

    // LE's real Enhanced Camera filename is SKSE_EnhancedCamera.dll. Keep the
    // historical fallback because some repacks renamed the module.
    gEnhancedCameraModule = GetModuleHandleA("SKSE_EnhancedCamera.dll");
    if (!gEnhancedCameraModule)
        gEnhancedCameraModule = GetModuleHandleA("EnhancedCamera.dll");
    gEnhancedCameraPresent = gEnhancedCameraModule != nullptr;
    gEnhancedCameraEffectiveFirstPerson = nullptr;
    gEnhancedCameraV14StateMapped = false;

    // Enhanced Camera 1.4 keeps its *effective* POV state in a private DWORD.
    // This is the state its own 2016 camera logic toggles when horse/werewolf/etc
    // switch between true 3P and its hybrid/fake 1P.  We map it ONLY after an
    // exact PE fingerprint check, so a different EC build can never turn this
    // RVA into an unsafe blind read.
    if (gEnhancedCameraModule)
    {
        MODULEINFO mi{};
        if (GetModuleInformation(GetCurrentProcess(), gEnhancedCameraModule, &mi, sizeof(mi)))
        {
            const uint8_t* base = reinterpret_cast<const uint8_t*>(mi.lpBaseOfDll);
            if (IsReadablePtr(base, sizeof(IMAGE_DOS_HEADER)))
            {
                const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 &&
                    IsReadablePtr(base + dos->e_lfanew, sizeof(IMAGE_NT_HEADERS32)))
                {
                    const IMAGE_NT_HEADERS32* nt =
                        reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
                    const bool exact14 = nt->Signature == IMAGE_NT_SIGNATURE &&
                        nt->FileHeader.TimeDateStamp == 0x57BE0AE6u &&
                        nt->OptionalHeader.SizeOfImage == 0x00035000u &&
                        mi.SizeOfImage == 0x00035000u;
                    if (exact14)
                    {
                        const UInt32* state = reinterpret_cast<const UInt32*>(base + 0x0002FCC0u);
                        if (IsReadablePtr(state, sizeof(UInt32)))
                        {
                            gEnhancedCameraEffectiveFirstPerson = state;
                            gEnhancedCameraV14StateMapped = true;
                        }
                    }
                }
            }
        }
    }

    gAlternateConversationCameraPresent =
        GetModuleHandleA("AlternateConversationCamera.dll") != nullptr;
    gFaceToFaceConversationPresent =
        GetModuleHandleA("towConversation.dll") != nullptr;

    if (gEnhancedCameraPresent)
    {
        gEnhancedCameraIniWerewolfFirstPerson =
            GetPrivateProfileIntA("Main", "bFirstPersonWerewolf", 1,
                "Data\\SKSE\\Plugins\\SKSE_EnhancedCamera.ini") != 0;
        gEnhancedCameraIniVampireLordFirstPerson =
            GetPrivateProfileIntA("Main", "bFirstPersonVampireLord", 1,
                "Data\\SKSE\\Plugins\\SKSE_EnhancedCamera.ini") != 0;
    }

    if ((gCameraCompatVerbose || forceProbe) &&
        (forceProbe || oldEC != gEnhancedCameraPresent ||
         oldACC != gAlternateConversationCameraPresent ||
         oldF2F != gFaceToFaceConversationPresent))
    {
        Log("CAMERA COMPAT: EC=%d EC14POV=%d ACC=%d F2F=%d",
            gEnhancedCameraPresent ? 1 : 0,
            gEnhancedCameraV14StateMapped ? 1 : 0,
            gAlternateConversationCameraPresent ? 1 : 0,
            gFaceToFaceConversationPresent ? 1 : 0);
    }
}

static bool IsDialogueMenuOpenLE()
{
    // Exact TESV 1.9.32 mapping from libSkyrim / the bundled LockOn source:
    // MenuManager singleton 0x012E3548, UIStringHolder 0x012E35E0,
    // UIStringHolder::dialogueMenu +0x4C, MenuManager::IsMenuOpen 0x00A5CE90.
    void** ppManager = (void**)0x012E3548;
    void** ppStrings = (void**)0x012E35E0;
    if (!IsReadablePtr(ppManager, sizeof(void*)) || !IsReadablePtr(ppStrings, sizeof(void*)))
        return false;

    void* manager = *ppManager;
    void* strings = *ppStrings;
    if (!manager || !strings)
        return false;

    BSFixedString* dialogueMenu = (BSFixedString*)((uint8_t*)strings + 0x4C);
    if (!IsReadablePtr(dialogueMenu, sizeof(BSFixedString)) || !dialogueMenu->data)
        return false;

    typedef bool(__thiscall* FnIsMenuOpen)(void*, const BSFixedString&);
    FnIsMenuOpen fn = (FnIsMenuOpen)0x00A5CE90;
    return fn(manager, *dialogueMenu);
}

static UInt32 GetPlayerRaceFormIdLE()
{
    PlayerCharacter* pc = GetPlayer();
    if (!pc)
        return 0;

    // Actor::race is +0x130 in the bundled LE libSkyrim layout.
    void** raceSlot = (void**)((uint8_t*)pc + 0x130);
    if (!IsReadablePtr(raceSlot, sizeof(void*)) || !*raceSlot)
        return 0;

    UInt32* formId = (UInt32*)((uint8_t*)(*raceSlot) + kTESForm_FormId_Off);
    return IsReadablePtr(formId, sizeof(UInt32)) ? *formId : 0;
}

static bool GetPlayerBeastFormLE(bool* vampireLordOut = nullptr)
{
    if (vampireLordOut) *vampireLordOut = false;
    const UInt32 formId = GetPlayerRaceFormIdLE();
    const UInt32 localId = formId & 0x00FFFFFFu;

    // WerewolfBeastRace = 000CDD84. DLC1VampireBeastRace local id = 00283A;
    // compare the DLC race by local id because Dawnguard's load index is not fixed.
    if (localId == 0x000CDD84u)
        return true;
    if (localId == 0x0000283Au)
    {
        if (vampireLordOut) *vampireLordOut = true;
        return true;
    }
    return false;
}

static bool EnhancedCameraBeastFirstPersonPolicyEnabled()
{
    bool vampireLord = false;
    if (!GetPlayerBeastFormLE(&vampireLord))
        return false;

    // Use Enhanced Camera's own 1.4 INI policy instead of inventing a parallel setting.
    // Values are refreshed with module detection, not read from disk on hot paths.
    return vampireLord ? gEnhancedCameraIniVampireLordFirstPerson
                       : gEnhancedCameraIniWerewolfFirstPerson;
}

static bool IsEnhancedCameraFakeFirstPersonActive()
{
    if (!gEnhancedCameraPresent || !gEnhancedCameraV14StateMapped ||
        !gEnhancedCameraEffectiveFirstPerson)
        return false;

    if (!IsReadablePtr(gEnhancedCameraEffectiveFirstPerson, sizeof(UInt32)))
        return false;

    // Engine first person is already handled by Move' normal camera gate.
    // We care specifically about EC's effective-first-person bit while Skyrim
    // still exposes a 3P/special camera state.
    return !IsFirstPersonNow() && (*gEnhancedCameraEffectiveFirstPerson != 0u);
}

static bool IsConversationCameraOwnershipActive()
{
    if (!gCameraCompatEnabled || !gConversationCameraCompatEnabled)
    {
        gConversationCameraReleaseUntilMs = 0;
        return false;
    }

    RefreshCameraCompatibilityModules(false);
    const bool cameraModPresent = gAlternateConversationCameraPresent || gFaceToFaceConversationPresent;
    if (!cameraModPresent && !gConversationCameraYieldAnyDialogue)
    {
        gConversationCameraReleaseUntilMs = 0;
        return false;
    }

    const DWORD now = GetTickCount();
    if (IsDialogueMenuOpenLE())
    {
        gConversationCameraReleaseUntilMs = now + gConversationCameraReleaseMs;
        return true;
    }

    // Give ACC/F2F a short tail to finish their own camera return before Move
    // reacquires LM. Re-entry then seeds from the visible camera, never a snapshot.
    return now < gConversationCameraReleaseUntilMs;
}

static CameraCompatYieldReason GetCameraCompatibilityYieldReason()
{
    if (!gCameraCompatEnabled)
        return kCameraCompat_None;

    // This function is consulted by movement, TPS and yaw in the same
    // frame. Cache the ownership decision briefly so Dialogue Menu checks and
    // race reads do not multiply across hot paths.
    static CameraCompatYieldReason sCachedReason = kCameraCompat_None;
    const DWORD now = GetTickCount();
    if (now < gCameraCompatDecisionUntilMs)
        return sCachedReason;
    gCameraCompatDecisionUntilMs = now + 8;

    RefreshCameraCompatibilityModules(false);

    if (IsConversationCameraOwnershipActive())
        sCachedReason = kCameraCompat_Dialogue;
    else if (gEnhancedCameraCompatEnabled && gEnhancedCameraBeastFormYield &&
        gEnhancedCameraPresent && EnhancedCameraBeastFirstPersonPolicyEnabled() &&
        IsEnhancedCameraFakeFirstPersonActive())
    {
        // Enhanced Camera uses hybrid/fake first person for beast forms while
        // Skyrim may still report a third-person state. The exact EC 1.4 internal
        // POV bit keeps real third-person beast gameplay untouched. Horse remains
        // in the separate Horse Aim pass.
        sCachedReason = kCameraCompat_EnhancedCameraBeast;
    }
    else
        sCachedReason = kCameraCompat_None;

    return sCachedReason;
}

static bool ShouldYieldCameraCompatibility(const char* where, CameraCompatYieldReason* reasonOut = nullptr)
{
    const CameraCompatYieldReason reason = GetCameraCompatibilityYieldReason();
    if (reasonOut) *reasonOut = reason;

    if (reason != gCameraCompatLastReason)
    {
        if (gCameraCompatVerbose || gVerbose)
            Log("CAMERA OWNER: %s -> %s at %s",
                CameraCompatReasonName(gCameraCompatLastReason),
                CameraCompatReasonName(reason),
                where ? where : "?");
        gCameraCompatLastReason = reason;
    }
    return reason != kCameraCompat_None;
}

enum LMWeaponPhase
{
    kLMWeapon_Sheathed = 0,
    kLMWeapon_Transition,
    kLMWeapon_Unsheathed
};

static const char* DescribeLMWeaponPhase(LMWeaponPhase phase)
{
    switch (phase)
    {
    case kLMWeapon_Sheathed: return "Sheathed";
    case kLMWeapon_Transition: return "Transition";
    case kLMWeapon_Unsheathed: return "Unsheathed";
    default: return "Unknown";
    }
}

static UInt32 gWeaponTransitionDisableUntilMs = 0;

static inline LMWeaponPhase LMWeaponPhaseFromState(UInt32 weaponState)
{
    if (weaponState == 0u)
        return kLMWeapon_Sheathed;
    if (weaponState >= 3u)
        return kLMWeapon_Unsheathed;
    return kLMWeapon_Transition;
}

static inline LMWeaponPhase GetCurrentLMWeaponPhase()
{
    PlayerCharacter* pc = GetPlayer();
    if (!pc)
        return kLMWeapon_Sheathed;
    return LMWeaponPhaseFromState(GetActorWeaponState(pc));
}

static inline bool IsThirdPersonModeEnabledForPhase(LMWeaponPhase phase)
{
    switch (phase)
    {
    case kLMWeapon_Sheathed:
        return gEnableSheathed;
    case kLMWeapon_Unsheathed:
        return gEnableUnsheathed;
    case kLMWeapon_Transition:
        // TDM parity: drawing/sheathing does not stop free-camera ownership when
        // both stable weapon modes use Legendary Movement. Keeping LM alive here
        // prevents the old snapshot -> freeRotation off/zero -> vanilla recenter ->
        // snapshot restore visual jump.
        return gEnableSheathed && gEnableUnsheathed;
    default:
        return false;
    }
}


static inline bool ShouldDisableForWeaponTransitionSampled(LMWeaponPhase phase)
{
    // TDM parity: when both sheathed and unsheathed modes are enabled, weapon
    // draw/sheath is not an ownership boundary. Do not arm the transition-disable
    // buffer, because that path snapshots freeRotation, disables/zeros it, lets
    // vanilla recenter, then restores the stale snapshot (the visible camera snap).
    if (gEnableSheathed && gEnableUnsheathed)
    {
        gWeaponTransitionDisableUntilMs = 0;
        return false;
    }

    const UInt32 now = GetTickCount();
    if (phase == kLMWeapon_Transition)
    {
        gWeaponTransitionDisableUntilMs = now + gWeaponTransitionReleaseMs;
        return true;
    }

    return now < gWeaponTransitionDisableUntilMs;
}

static inline bool ShouldDisableForWeaponTransition(LMWeaponPhase* outPhase = nullptr)
{
    const LMWeaponPhase phase = GetCurrentLMWeaponPhase();
    if (outPhase)
        *outPhase = phase;
    return ShouldDisableForWeaponTransitionSampled(phase);
}


static inline bool IsThirdPersonNow()
{
    CameraStateSnapshot camera;
    return SampleCameraStateSnapshot(camera) && camera.thirdPerson;
}

static inline bool WantLegendaryMovementForThirdPersonStateSampled(
    void* state, bool archeryDisableBuffered, LMWeaponPhase phase)
{
    if (!state) return false;
    if (!gLMEnabled || gForceDisableLM || !gDecoupleCam) return false;
    if (ShouldExternalLockOnDisableLM("TPSState")) return false;
    if (ShouldYieldCameraCompatibility("TPSState")) return false;

    const bool transitionDisableBuffered = ShouldDisableForWeaponTransitionSampled(phase);
    if (transitionDisableBuffered) return false;
    if (!IsThirdPersonModeEnabledForPhase(phase)) return false;
    if (archeryDisableBuffered) return false;
    return true;
}

static inline bool WantLegendaryMovementForThirdPersonState(void* state, bool archeryDisableBuffered)
{
    return WantLegendaryMovementForThirdPersonStateSampled(
        state, archeryDisableBuffered, GetCurrentLMWeaponPhase());
}

static inline bool WantLegendaryMovementForCurrentCamera(bool archeryDisableBuffered)
{
    CameraStateSnapshot camera;
    if (!SampleCameraStateSnapshot(camera) || !camera.thirdPerson)
        return false;
    return WantLegendaryMovementForThirdPersonState(camera.current, archeryDisableBuffered);
}

static inline bool IsCameraTransitionNow()
{
    CameraStateSnapshot camera;
    return SampleCameraStateSnapshot(camera) && camera.transition;
}

static inline bool IsHorseCameraNow()
{
    CameraStateSnapshot camera;
    return SampleCameraStateSnapshot(camera) && camera.horse;
}

static const char* DescribeCameraState(void* state)
{
    void* cam = GetPlayerCameraRaw();
    if (!cam || !state) return "None";

    void* fp = GetCameraStateByIndexRaw(cam, kCameraState_FirstPerson);
    void* tp1 = GetCameraStateByIndexRaw(cam, kCameraState_ThirdPerson1);
    void* tp2 = GetCameraStateByIndexRaw(cam, kCameraState_ThirdPerson2);
    void* horse = GetCameraStateByIndexRaw(cam, kCameraState_Horse);
    void* trans = GetCameraStateByIndexRaw(cam, kCameraState_Transition);

    if (state == fp) return "FirstPerson";
    if (state == tp1) return "ThirdPerson1";
    if (state == tp2) return "ThirdPerson2";
    if (state == horse) return "Horse";
    if (state == trans) return "Transition";
    return "Other";
}


static inline bool IsTPSFresh()
{
    DWORD now = GetTickCount();
    return gLastTPS != nullptr && (now - gLastTPSSeenMs) < 250;
}

static inline float* TPS_FreeRotX(void* tps) { return (float*)((uint8_t*)tps + gTPS_FreeRotX_Off); }
static inline float* TPS_FreeRotY(void* tps) { return (float*)((uint8_t*)tps + gTPS_FreeRotY_Off); }

static inline bool* TPS_FreeRotEnabledBool(void* tps)
{
    return (bool*)((uint8_t*)tps + gTPS_FreeRotEnabled_Off);
}

struct TPSValidationCache
{
    void* tps;
    uint32_t offX;
    uint32_t offY;
    uint32_t offEnabled;
};

static TPSValidationCache gTPSValidationCache = { nullptr, 0, 0, 0 };

static inline bool EnsureTPSPointersReadable(void* tps)
{
    if (!tps) return false;
    if (gTPSValidationCache.tps == tps &&
        gTPSValidationCache.offX == gTPS_FreeRotX_Off &&
        gTPSValidationCache.offY == gTPS_FreeRotY_Off &&
        gTPSValidationCache.offEnabled == gTPS_FreeRotEnabled_Off)
        return true;

    // PERF1: ThirdPersonState is engine-owned and persistent. Validate the
    // configured fields once for each state/offset set instead of issuing
    // VirtualQuery from every camera/yaw/swim helper.
    if (!IsReadablePtr(TPS_FreeRotX(tps), sizeof(float)) ||
        !IsReadablePtr(TPS_FreeRotY(tps), sizeof(float)) ||
        !IsReadablePtr(TPS_FreeRotEnabledBool(tps), sizeof(bool)) ||
        !IsReadablePtr((uint8_t*)tps + 0x7C, sizeof(uint32_t)))
        return false;

    gTPSValidationCache.tps = tps;
    gTPSValidationCache.offX = gTPS_FreeRotX_Off;
    gTPSValidationCache.offY = gTPS_FreeRotY_Off;
    gTPSValidationCache.offEnabled = gTPS_FreeRotEnabled_Off;
    return true;
}

static inline void SetFreeRotEnabled(void* tps, bool v)
{
    if (!EnsureTPSPointersReadable(tps)) return;

    uint32_t* flags = (uint32_t*)((uint8_t*)tps + 0x7C);
    const uint32_t oldFlags = *flags;
    const uint32_t newFlags = v ? (oldFlags | 0x20u) : (oldFlags & ~0x20u);
    if (newFlags != oldFlags)
        *flags = newFlags;

    bool* enabled = TPS_FreeRotEnabledBool(tps);
    if (*enabled != v)
        *enabled = v;
}

static inline void ZeroFreeRotNow(void* tps)
{
    if (!EnsureTPSPointersReadable(tps)) return;
    *TPS_FreeRotX(tps) = 0.0f;
    *TPS_FreeRotY(tps) = 0.0f;
}

// ---------------------------- Lock-on core ----------------------------
typedef void(*FnCreateRefHandleByREFR)(UInt32* refHandleOut, TESObjectREFR* refr);
typedef bool(*FnLookupREFRByHandle)(UInt32* refHandle, TESObjectREFR** refrOut);
typedef void* (*FnRuntimeDynamicCast)(void* srcObj, UInt32 arg1, const void* fromType, const void* toType, UInt32 arg4);


static void SyncLegendaryMovementStateAfterToggle(bool logReason, const char* reason);


static const char* DescribeCameraState(void* state);
static void SyncLegendaryMovementStateAfterToggle(bool logReason, const char* reason);
static void SaveLMFreeRotSnapshot(void* tps, const char* reason);
static void RestoreLMFreeRotSnapshot(void* tps, const char* reason);
static inline PlayerCharacter* GetPlayer();
static inline float GetActorYaw(PlayerCharacter* pc);
static inline uint32_t GetActorWeaponState(PlayerCharacter* pc);
static inline bool IsWeaponSheathedNow(PlayerCharacter* pc);
static inline bool ShouldDisableForAim();
static inline bool ShouldCharacterFollowCameraForVanillaAim(bool archeryAimNow, bool magicAimNow);
static void ApplyVanillaAimEntryFollowPolicy(void* tps, bool archeryAimNow, bool magicAimNow);
static void BeginPOVHoldTransition();
static void EndPOVHoldTransition();
static bool HookPOVStateProcessButtons();

// ---------------------------- Real TogglePOV handler hook (LE) ----------------------------
static uint32_t gTogglePOVHandlerVtblRVA = 0x00CD4574;

using FnButtonProc = void(__thiscall*)(void*, ButtonEvent*, void*);

static void* gOrigTogglePOV_ProcessButton = nullptr;
static bool  gPOVShortWindowOpen = false;

// ---------------------------- TogglePOV / Zoom gate ----------------------------
static bool   gPOVWasDown = false;
static bool   gForwardHeld = false;
static bool   gBackHeld = false;
static bool   gLeftHeld = false;
static bool   gRightHeld = false;
static bool   gLeftAttackHeld = false;
static bool   gRightAttackHeld = false;
static bool   gDualAttackHeld = false;
static float  gAnalogMoveX = 0.0f;
static float  gAnalogMoveY = 0.0f;
static UInt32 gPOVLastDeviceType = kDeviceType_Gamepad;

static bool   gPOVHoldLatched = false;
static bool   gPOVRecovering = false;
static UInt32 gPOVRecoverBlockUntilMs = 0;
static bool   gNeedRestoreSavedFreeRot = false;
static bool   gHaveSavedFreeRot = false;
static float  gSavedFreeRotX = 0.0f;
static float  gSavedFreeRotY = 0.0f;

static bool   gNeedRestoreLMFreeRot = false;
static bool   gHaveSavedLMFreeRot = false;
static float  gSavedLMFreeRotX = 0.0f;
static float  gSavedLMFreeRotY = 0.0f;

static bool   gWasArcheryAimLastFrame = false;
static bool   gWasMagicAimLastFrame = false;
static bool   gWasVanillaAimLastFrame = false;
static bool   gLastWeaponWasSheathedForSave = true;
static UInt32 gArcheryAimDisableUntilMs = 0;
static UInt32 gMagicAimDisableUntilMs = 0;
static bool   gManagerLMWasActive = false;
static bool   gNeedOneShotOriginalTPSRearm = true;

static inline float POVEvent_HeldDuration(const ButtonEvent* e) { return e ? e->timer : 0.0f; }
static inline float POVHoldThresholdSec() { return (float)gPOVHoldThresholdMs * (1.0f / 1000.0f); }

static inline bool POVEvent_UsesThisSwitch(const ButtonEvent* e)
{
    if (!e || !gEnablePOVZoomGate) return false;
    if (gPOVGateGamepadOnly) return e->deviceType == kDeviceType_Gamepad;
    return true;
}

static inline bool POVEvent_IsTogglePOV(ButtonEvent* e)
{
    if (!e || !e->IsIDEvent()) return false;
    InputStringHolder* strings = InputStringHolder::GetSingleton();
    if (!strings || !strings->togglePOV.data) return false;
    BSFixedString* control = e->GetControlID();
    return control && control->data && _stricmp(control->data, strings->togglePOV.data) == 0;
}


static inline void OnPOVShortTapLockOnTrigger()
{
    // Move owns Skyrim's TogglePOV short-tap/hold discrimination. The external
    // LockOn DLL owns the actual target state. Bridge the short tap into LockOn's
    // canonical toggle so on-foot and HorseCamera use exactly the same gateway.
    if (!TryBindExternalLockOn(false) || !gExternalLockOn_ToggleFromPOV)
    {
        if (gVerbose)
            Log("LOCKON BRIDGE: TogglePOV short tap has no external toggle export");
        return;
    }

    const bool activeAfterToggle = gExternalLockOn_ToggleFromPOV();
    if (gVerbose)
        Log("LOCKON BRIDGE: TogglePOV short tap -> external LockOn active=%d target=0x%08X horse=%d",
            activeAfterToggle ? 1 : 0, GetExternalLockOnTargetHandle(), IsHorseCameraNow() ? 1 : 0);
}


static void __fastcall Hook_TogglePOV_ProcessButton(void* self, void*, ButtonEvent* e, void* data)
{
    HookPOVStateProcessButtons();
    auto orig = (FnButtonProc)gOrigTogglePOV_ProcessButton;

    if (!e || !POVEvent_UsesThisSwitch(e) || !POVEvent_IsTogglePOV(e))
    {
        if (orig) orig(self, e, data);
        return;
    }

    gPOVLastDeviceType = e->deviceType;

    const bool isDownNow  = (e->flags != 0);
    const bool isDownEdge = isDownNow && !gPOVWasDown;
    const bool isUpEdge   = !isDownNow && gPOVWasDown;
    const float held      = POVEvent_HeldDuration(e);
    const float thres     = POVHoldThresholdSec();

    if (held < thres)
    {
        if (isDownEdge)
        {
            gPOVShortWindowOpen = true;
            if (gVerbose)
                Log("POV REAL DOWN(short-window): deviceType=%u keyMask=0x%X held=%.3f", e->deviceType, e->keyMask, held);
        }

        if (isUpEdge)
        {
            if (gPOVShortWindowOpen)
            {
                if (gVerbose)
                    Log("POV REAL short UP: held=%.3f => lock-on trigger", held);
                OnPOVShortTapLockOnTrigger();
            }

            gPOVShortWindowOpen = false;
        }

        gPOVWasDown = isDownNow;
        return;
    }

    if (gPOVShortWindowOpen)
    {
        gPOVShortWindowOpen = false;

        if (!gPOVHoldLatched)
            BeginPOVHoldTransition();

        e->timer = 0.0f;

        if (gVerbose)
            Log("POV REAL: threshold crossed held=%.3f => vanilla handoff", held);
    }

    if (orig)
        orig(self, e, data);

    if (isUpEdge && gPOVHoldLatched)
        EndPOVHoldTransition();

    gPOVWasDown = isDownNow;
}

static bool HookTogglePOVHandler()
{
    uintptr_t base = 0;
    if (!GetExeBase(base)) return false;

    void** povV = (void**)(base + gTogglePOVHandlerVtblRVA);
    if (!IsReadablePtr(povV, sizeof(void*) * 8)) return false;

    bool ok = PatchVFunc(povV, 4, (void*)&Hook_TogglePOV_ProcessButton, &gOrigTogglePOV_ProcessButton);
    Log("POV handler hook OK=%d toggle=%p", ok ? 1 : 0, gOrigTogglePOV_ProcessButton);
    return ok;
}


// ---------------------------- TDM-style camera-state ProcessButton swallow ----------------------------
static void* gOrigFPState_ProcessButton = nullptr;
static void* gOrigTP1State_ProcessButton = nullptr;
static void* gOrigTP2State_ProcessButton = nullptr;
static void* gOrigHorseState_ProcessButton = nullptr;
static void** gFPStateInputVtbl = nullptr;
static void** gTP1StateInputVtbl = nullptr;
static void** gTP2StateInputVtbl = nullptr;
static void** gHorseStateInputVtbl = nullptr;
static bool   gPOVStateHooksInstalled = false;

static inline bool POVEvent_IsUpShortTap(ButtonEvent* e)
{
    if (!e) return false;
    if (!POVEvent_UsesThisSwitch(e)) return false;
    if (!POVEvent_IsTogglePOV(e)) return false;

    const bool isDownNow = (e->flags != 0);
    const float held = POVEvent_HeldDuration(e);
    return !isDownNow && held < POVHoldThresholdSec();
}

static inline void** GetSecondaryInputVTable(void* obj)
{
    if (!obj) return nullptr;

    void*** pVtbl = (void***)((uint8_t*)obj + 0x10);
    if (!IsReadablePtr(pVtbl, sizeof(void*)))
        return nullptr;

    void** vtbl = *pVtbl;
    if (!vtbl || !IsReadablePtr(vtbl, sizeof(void*) * 8))
        return nullptr;

    return vtbl;
}

static void __fastcall Hook_FPState_ProcessButton(void* self, void*, ButtonEvent* e, void* data)
{

    if (POVEvent_IsUpShortTap(e))
    {
        if (gVerbose)
            Log("POV FP swallow: short release held=%.3f flags=0x%X", POVEvent_HeldDuration(e), e ? e->flags : 0);
        return;
    }

    auto orig = (FnButtonProc)gOrigFPState_ProcessButton;
    if (orig)
        orig(self, e, data);
}

static void __fastcall Hook_TPState_ProcessButton(void* self, void*, ButtonEvent* e, void* data)
{

    if (POVEvent_IsUpShortTap(e))
    {
        if (gVerbose)
            Log("POV TP swallow: short release held=%.3f flags=0x%X self=%p", POVEvent_HeldDuration(e), e ? e->flags : 0, self);
        return;
    }

    void** selfVtbl = nullptr;
    if (self && IsReadablePtr(self, sizeof(void*)))
        selfVtbl = *(void***)self;

    FnButtonProc orig = nullptr;
    if (selfVtbl && selfVtbl == gTP2StateInputVtbl && gOrigTP2State_ProcessButton)
        orig = (FnButtonProc)gOrigTP2State_ProcessButton;
    else
        orig = (FnButtonProc)gOrigTP1State_ProcessButton;

    if (orig)
        orig(self, e, data);
}

static void __fastcall Hook_HorseState_ProcessButton(void* self, void*, ButtonEvent* e, void* data)
{

    // Match TDM HorseCameraState::ProcessButton semantics for POV lock-on:
    // the global TogglePOV handler owns the short tap, so HorseCamera must not
    // also treat the short release as its vanilla camera-reset action.
    if (POVEvent_IsUpShortTap(e))
    {
        if (gVerbose)
            Log("POV HORSE swallow: short release held=%.3f flags=0x%X", POVEvent_HeldDuration(e), e ? e->flags : 0);
        return;
    }

    auto orig = (FnButtonProc)gOrigHorseState_ProcessButton;
    if (orig)
        orig(self, e, data);
}

static bool HookPOVStateProcessButtons()
{
    if (gPOVStateHooksInstalled)
        return true;

    void* cam = GetPlayerCameraRaw();
    if (!cam)
        return false;

    void* fp = GetCameraStateByIndexRaw(cam, kCameraState_FirstPerson);
    void* tp1 = GetCameraStateByIndexRaw(cam, kCameraState_ThirdPerson1);
    void* tp2 = GetCameraStateByIndexRaw(cam, kCameraState_ThirdPerson2);
    void* horse = GetCameraStateByIndexRaw(cam, kCameraState_Horse);

    gFPStateInputVtbl = GetSecondaryInputVTable(fp);
    gTP1StateInputVtbl = GetSecondaryInputVTable(tp1);
    gTP2StateInputVtbl = GetSecondaryInputVTable(tp2);
    gHorseStateInputVtbl = GetSecondaryInputVTable(horse);

    bool okFP = false;
    bool okTP1 = false;
    bool okTP2 = false;
    bool okHorse = false;

    if (gFPStateInputVtbl)
        okFP = PatchVFunc(gFPStateInputVtbl, 4, (void*)&Hook_FPState_ProcessButton, &gOrigFPState_ProcessButton);

    if (gTP1StateInputVtbl)
        okTP1 = PatchVFunc(gTP1StateInputVtbl, 4, (void*)&Hook_TPState_ProcessButton, &gOrigTP1State_ProcessButton);

    if (gTP2StateInputVtbl && gTP2StateInputVtbl != gTP1StateInputVtbl)
        okTP2 = PatchVFunc(gTP2StateInputVtbl, 4, (void*)&Hook_TPState_ProcessButton, &gOrigTP2State_ProcessButton);
    else if (gTP2StateInputVtbl && gTP2StateInputVtbl == gTP1StateInputVtbl)
    {
        okTP2 = okTP1;
        gOrigTP2State_ProcessButton = gOrigTP1State_ProcessButton;
    }

    if (gHorseStateInputVtbl)
    {
        if (gHorseStateInputVtbl == gTP1StateInputVtbl)
        {
            okHorse = okTP1;
            gOrigHorseState_ProcessButton = gOrigTP1State_ProcessButton;
        }
        else if (gHorseStateInputVtbl == gTP2StateInputVtbl)
        {
            okHorse = okTP2;
            gOrigHorseState_ProcessButton = gOrigTP2State_ProcessButton;
        }
        else
        {
            okHorse = PatchVFunc(gHorseStateInputVtbl, 4, (void*)&Hook_HorseState_ProcessButton, &gOrigHorseState_ProcessButton);
        }
    }

    gPOVStateHooksInstalled = okFP || okTP1 || okTP2 || okHorse;

    if (gPOVStateHooksInstalled)
    {
        Log("POV state ProcessButton hooks installed: fpSec=%p tp1Sec=%p tp2Sec=%p horseSec=%p okFP=%d okTP1=%d okTP2=%d okHorse=%d origFP=%p origTP1=%p origTP2=%p origHorse=%p",
            gFPStateInputVtbl ? gFPStateInputVtbl[4] : nullptr,
            gTP1StateInputVtbl ? gTP1StateInputVtbl[4] : nullptr,
            gTP2StateInputVtbl ? gTP2StateInputVtbl[4] : nullptr,
            gHorseStateInputVtbl ? gHorseStateInputVtbl[4] : nullptr,
            okFP ? 1 : 0,
            okTP1 ? 1 : 0,
            okTP2 ? 1 : 0,
            okHorse ? 1 : 0,
            gOrigFPState_ProcessButton,
            gOrigTP1State_ProcessButton,
            gOrigTP2State_ProcessButton,
            gOrigHorseState_ProcessButton);
    }
    else if (gVerbose)
    {
        Log("POV state ProcessButton hooks pending: cam=%p fp=%p tp1=%p tp2=%p horse=%p fpSec=%p tp1Sec=%p tp2Sec=%p horseSec=%p",
            cam, fp, tp1, tp2, horse, gFPStateInputVtbl, gTP1StateInputVtbl, gTP2StateInputVtbl, gHorseStateInputVtbl);
    }

    return gPOVStateHooksInstalled;
}

static inline bool IsPOVGateHeldNow()
{
    return gPOVHoldLatched;
}

static void SaveCurrentTPSFreeRotIfFresh()
{
    if (!IsTPSFresh()) return;
    float* x = TPS_FreeRotX(gLastTPS);
    float* y = TPS_FreeRotY(gLastTPS);
    if (!EnsureTPSPointersReadable(gLastTPS)) return;
    if (!IsFinite(*x) || !IsFinite(*y)) return;

    gSavedFreeRotX = *x;
    gSavedFreeRotY = *y;
    gHaveSavedFreeRot = true;

    if (gVerbose)
        Log("Saved TPS freeRot before POV hold: (%.3f, %.3f)", gSavedFreeRotX, gSavedFreeRotY);
}

static void RestoreSavedTPSFreeRot(void* tps)
{
    if (!tps || !gHaveSavedFreeRot || !gRestoreSavedFreeRotAfterPOV) return;

    float* x = TPS_FreeRotX(tps);
    float* y = TPS_FreeRotY(tps);
    if (!EnsureTPSPointersReadable(tps)) return;

    if (IsFinite(gSavedFreeRotX)) *x = gSavedFreeRotX;
    if (IsFinite(gSavedFreeRotY)) *y = gSavedFreeRotY;

    if (gVerbose)
        Log("Restored TPS freeRot after POV recovery: (%.3f, %.3f)", gSavedFreeRotX, gSavedFreeRotY);
}

static void SaveLMFreeRotSnapshot(void* tps, const char* reason)
{
    if (!tps) return;

    float* x = TPS_FreeRotX(tps);
    float* y = TPS_FreeRotY(tps);
    if (!EnsureTPSPointersReadable(tps)) return;
    if (!IsFinite(*x) || !IsFinite(*y)) return;

    gSavedLMFreeRotX = *x;
    gSavedLMFreeRotY = *y;
    gHaveSavedLMFreeRot = true;
    gNeedRestoreLMFreeRot = true;

    if (gVerbose)
        Log("Saved LM freeRot snapshot: reason=%s values=(%.3f, %.3f)",
            reason ? reason : "(null)", gSavedLMFreeRotX, gSavedLMFreeRotY);
}

static void RestoreLMFreeRotSnapshot(void* tps, const char* reason)
{
    if (!tps) return;

    SetFreeRotEnabled(tps, true);

    float* x = TPS_FreeRotX(tps);
    float* y = TPS_FreeRotY(tps);
    if (!EnsureTPSPointersReadable(tps)) return;

    if (gHaveSavedLMFreeRot && IsFinite(gSavedLMFreeRotX) && IsFinite(gSavedLMFreeRotY))
    {
        *x = gSavedLMFreeRotX;
        *y = gSavedLMFreeRotY;

        if (gVerbose)
            Log("Restored LM freeRot snapshot: reason=%s values=(%.3f, %.3f)",
                reason ? reason : "(null)", gSavedLMFreeRotX, gSavedLMFreeRotY);
    }
    else if (gZeroFreeRotOnEnable)
    {
        ZeroFreeRotNow(tps);

        if (gVerbose)
            Log("Restored LM freeRot snapshot: reason=%s no saved snapshot -> zeroed by config",
                reason ? reason : "(null)");
    }

    gNeedRestoreLMFreeRot = false;
}

static void ClearLMFreeRotSnapshot(const char* reason)
{
    gHaveSavedLMFreeRot = false;
    gNeedRestoreLMFreeRot = false;
    gSavedLMFreeRotX = 0.0f;
    gSavedLMFreeRotY = 0.0f;

    if (gVerbose)
        Log("Cleared LM freeRot snapshot: reason=%s", reason ? reason : "(null)");
}

static void BeginPOVHoldTransition()
{
    gPOVHoldLatched = true;
    gPOVRecovering = true;
    gNeedRestoreSavedFreeRot = false;
    gPOVRecoverBlockUntilMs = GetTickCount() + gPOVRecoverBlockMs;
    SaveCurrentTPSFreeRotIfFresh();

    if (IsTPSFresh() && gLastTPS && gManagerLMWasActive)
        SaveLMFreeRotSnapshot(gLastTPS, "POVHoldBegin");

    SyncLegendaryMovementStateAfterToggle(true, "POVHoldBegin");
    if (gVerbose) Log("POV hold entered");
}

static void EndPOVHoldTransition()
{
    gPOVHoldLatched = false;
    gPOVRecovering = true;
    gNeedRestoreSavedFreeRot = gHaveSavedFreeRot && gRestoreSavedFreeRotAfterPOV;
    gPOVRecoverBlockUntilMs = GetTickCount() + gPOVRecoverBlockMs;

    SyncLegendaryMovementStateAfterToggle(true, "POVHoldEnd");
    if (gVerbose) Log("POV hold released -> recovery pending");
}

static inline void SetDigitalMoveState(const char* controlName, bool held, InputStringHolder* strings)
{
    if (!controlName || !strings) return;
    if (strings->forward.data && _stricmp(controlName, strings->forward.data) == 0) { gForwardHeld = held; return; }
    if (strings->back.data && _stricmp(controlName, strings->back.data) == 0) { gBackHeld = held; return; }
    if (strings->strafeLeft.data && _stricmp(controlName, strings->strafeLeft.data) == 0) { gLeftHeld = held; return; }
    if (strings->strafeRight.data && _stricmp(controlName, strings->strafeRight.data) == 0) { gRightHeld = held; return; }
}

static inline void NormalizeMove2D(float& x, float& y)
{
    float len = sqrtf(x * x + y * y);
    if (!IsFinite(len) || len < 0.0001f)
    {
        x = 0.0f;
        y = 0.0f;
        return;
    }

    if (len > 1.0f)
    {
        x /= len;
        y /= len;
    }
}

static inline void BuildCurrentMoveInput(float& outX, float& outY, bool* outUsedDigital = nullptr)
{
    outX = gAnalogMoveX;
    outY = gAnalogMoveY;

    if (outUsedDigital)
        *outUsedDigital = false;

    // TDM-style idea: prefer analog when active; otherwise rebuild the vector
    // from the currently held digital directions instead of trusting the last
    // single button event processed by vanilla.
    float amag = sqrtf(outX * outX + outY * outY);
    if (IsFinite(amag) && amag >= 0.001f)
        return;

    outX = 0.0f;
    outY = 0.0f;
    if (gLeftHeld) outX -= 1.0f;
    if (gRightHeld) outX += 1.0f;
    if (gBackHeld) outY -= 1.0f;
    if (gForwardHeld) outY += 1.0f;

    if (outUsedDigital)
        *outUsedDigital = (fabsf(outX) > 0.001f || fabsf(outY) > 0.001f);
}


enum TKDodgeNativeDirection
{
    kTKNative_Forward = 0,
    kTKNative_Left,
    kTKNative_Back,
    kTKNative_Right
};


static void UpdatePOVGateStateMachine()
{
    HookPOVStateProcessButtons();
}

static void TryFinishPOVRecovery(void* preferredTPS)
{
    if (!gPOVRecovering) return;
    if (IsPOVGateHeldNow()) return;
    if (GetTickCount() < gPOVRecoverBlockUntilMs) return;
    if (IsCameraTransitionNow()) return;
    if (!IsThirdPersonNow()) return;

    const bool aimDisableBuffered = ShouldDisableForAim();
    if (!WantLegendaryMovementForCurrentCamera(aimDisableBuffered))
        return;

    void* tps = preferredTPS ? preferredTPS : (IsTPSFresh() ? gLastTPS : nullptr);
    if (!tps) return;

    SetFreeRotEnabled(tps, true);
    if (gNeedRestoreSavedFreeRot)
    {
        RestoreSavedTPSFreeRot(tps);
        gNeedRestoreSavedFreeRot = false;
    }
    if (gNeedRestoreLMFreeRot)
        RestoreLMFreeRotSnapshot(tps, "POVRecovery");

    gPOVRecovering = false;
    if (gVerbose) Log("POV recovery finished; LM movement can resume");
}

// ---------------------------- Yaw core (TDM-style) ----------------------------
static DWORD gLastYawTickMs = 0;
static DWORD gLastSwimTickMs = 0;


static void SyncLegendaryMovementStateAfterToggle(bool logReason, const char* reason)
{
    UpdatePOVGateStateMachine();

    void* cam = GetPlayerCameraRaw();
    void* cur = cam ? GetCurrentCameraStateRaw(cam) : nullptr;
    const bool aimDisableBuffered = ShouldDisableForAim();
    const bool wantLM = WantLegendaryMovementForThirdPersonState(cur, aimDisableBuffered);

    if (logReason)
    {
        Log("Toggle sync: reason=%s curState=%s cur=%p LM=%d Sheathed=%d Unsheathed=%d wantLM=%d phase=%s transitionBuffered=%d archeryBuffered=%d POVHeld=%d Recovering=%d learnedSheathed=%p learnedUnsheathed=%p managerWasActive=%d",
            reason ? reason : "(null)",
            DescribeCameraState(cur),
            cur,
            gLMEnabled ? 1 : 0,
            gEnableSheathed ? 1 : 0,
            gEnableUnsheathed ? 1 : 0,
            wantLM ? 1 : 0,
            DescribeLMWeaponPhase(GetCurrentLMWeaponPhase()),
            ShouldDisableForWeaponTransition(nullptr) ? 1 : 0,
            aimDisableBuffered ? 1 : 0,
            gPOVHoldLatched ? 1 : 0,
            gPOVRecovering ? 1 : 0,
            gLearnedTPS_Sheathed,
            gLearnedTPS_Unsheathed,
            gManagerLMWasActive ? 1 : 0);
    }

    if (cur && IsThirdPersonNow())
    {
        if (wantLM)
        {
            // Important: do NOT mark LM as already active here.
            // We only arm the state and force the real TPS manager path
            // to execute its "wasLM == false" re-entry on the next call.
            SetFreeRotEnabled(cur, true);
            gNeedOneShotOriginalTPSRearm = true;
            gManagerLMWasActive = false;
        }
        else
        {
            const bool aimOwnershipBoundary = aimDisableBuffered;
            if (gManagerLMWasActive && !gPOVHoldLatched && !gPOVRecovering)
            {
                if (aimOwnershipBoundary && gAimReacquireFromCurrentCamera)
                {
                    gAimReacquirePending = true;
                    ClearLMFreeRotSnapshot("ToggleSyncAimOwnershipYield");
                }
                else
                    SaveLMFreeRotSnapshot(cur, reason ? reason : "ToggleSyncDisable");
            }

            SetFreeRotEnabled(cur, false);
            if (!gPOVHoldLatched && !aimOwnershipBoundary)
                ZeroFreeRotNow(cur);
            gNeedOneShotOriginalTPSRearm = true;
            gManagerLMWasActive = false;
        }
    }
    else
    {
        gManagerLMWasActive = false;
    }

    gLastYawTickMs = 0;
    gLastSwimTickMs = 0;
}


static inline PlayerCharacter* GetPlayer()
{
    return (g_thePlayer) ? *g_thePlayer : nullptr;
}

// Exact LE reconstruction of TDM's modern IsPlayerAIDriven() engine-state test.
// SSE/TDM signal 1: PlayerCharacter::playerFlags.aiControlledPackage.
//   SkyrimSE 1.6.1179: Player + 0xBE2, bit 0x08 (SetAIDriven REL::ID 40586 / RVA 0x744FC0).
//   TESV 1.9.32:        Player + 0x726, bit 0x08 (SetPlayerAIDriven 0x0073E0C0).
// SSE/TDM signal 2: movementController && !movementController->playerControls.
//   SkyrimSE 1.6.1179: controller + 0x1C5.
//   TESV 1.9.32:        controller + 0xE9; Actor/Player movementController at +0xD0.
static bool IsPlayerAIDriven_TDM_LE()
{
    PlayerCharacter* pc = GetPlayer();
    if (!pc) return false;

    // PERF1: these offsets are the already-validated exact LE AI-control mapping.
    // PlayerCharacter is the engine singleton, so VirtualQuery here only adds
    // syscall overhead to every TPS manager tick.
    const UInt8 aiDrivenFlags = *(UInt8*)((uint8_t*)pc + 0x726);
    if ((aiDrivenFlags & 0x08u) != 0)
        return true;

    void* movementController = *(void**)((uint8_t*)pc + 0xD0);
    if (!movementController)
        return false;

    return *(UInt8*)((uint8_t*)movementController + 0xE9) == 0;
}

static inline float GetActorYaw(PlayerCharacter* pc)
{
    return pc ? *(float*)((uint8_t*)pc + 0x30) : 0.0f;
}

static inline void SetActorYaw(PlayerCharacter* pc, float yaw)
{
    if (pc) *(float*)((uint8_t*)pc + 0x30) = yaw;
}


static inline uint32_t GetActorStateFlags04(PlayerCharacter* pc)
{
    uint32_t* p = (uint32_t*)((uint8_t*)pc + kActorStateFlags04_Off);
    return IsReadablePtr(p, sizeof(uint32_t)) ? *p : 0u;
}

static inline uint32_t GetActorStateFlags08(PlayerCharacter* pc)
{
    uint32_t* p = (uint32_t*)((uint8_t*)pc + kActorStateFlags08_Off);
    return IsReadablePtr(p, sizeof(uint32_t)) ? *p : 0u;
}

static inline uint32_t GetActorWeaponState(PlayerCharacter* pc)
{
    return (GetActorStateFlags08(pc) >> 5) & 0x7u;
}

static inline uint32_t GetActorAttackState(PlayerCharacter* pc)
{
    return (GetActorStateFlags04(pc) >> 28) & 0xFu;
}

static inline bool IsWeaponSheathedNow(PlayerCharacter* pc)
{
    return GetActorWeaponState(pc) == 0u;
}

static inline void* GetEquippedRightObject(PlayerCharacter* pc)
{
    if (!pc) return nullptr;
    void** pProc = (void**)((uint8_t*)pc + kActorProcessManager_Off);
    if (!IsReadablePtr(pProc, sizeof(void*)) || !*pProc) return nullptr;
    void** pRight = (void**)((uint8_t*)(*pProc) + kActorProcessEquippedRight_Off);
    if (!IsReadablePtr(pRight, sizeof(void*))) return nullptr;
    return *pRight;
}

static inline void* GetEquippedLeftObject(PlayerCharacter* pc)
{
    if (!pc) return nullptr;
    void** pProc = (void**)((uint8_t*)pc + kActorProcessManager_Off);
    if (!IsReadablePtr(pProc, sizeof(void*)) || !*pProc) return nullptr;
    void** pLeft = (void**)((uint8_t*)(*pProc) + kActorProcessEquippedLeft_Off);
    if (!IsReadablePtr(pLeft, sizeof(void*))) return nullptr;
    return *pLeft;
}

static inline uint8_t GetFormTypeRaw(void* form)
{
    if (!form) return 0xFFu;
    uint8_t* p = (uint8_t*)((uint8_t*)form + kTESForm_FormType_Off);
    return IsReadablePtr(p, sizeof(uint8_t)) ? *p : 0xFFu;
}

static inline uint8_t GetWeaponTypeRaw(void* weaponForm)
{
    if (!weaponForm) return 0xFFu;
    uint8_t* p = (uint8_t*)((uint8_t*)weaponForm + kTESObjectWEAP_Type_Off);
    return IsReadablePtr(p, sizeof(uint8_t)) ? *p : 0xFFu;
}

static inline bool IsRightHandBowOrCrossbow(PlayerCharacter* pc)
{
    void* right = GetEquippedRightObject(pc);
    if (!right) return false;
    if (GetFormTypeRaw(right) != kFormType_Weapon) return false;

    uint8_t weaponType = GetWeaponTypeRaw(right);
    return weaponType == kWeaponType_Bow ||
           weaponType == kWeaponType_CrossBow ||
           weaponType == kWeaponType_Bow2 ||
           weaponType == kWeaponType_CBow;
}

struct AimStateSnapshot
{
    bool archeryAim;
    bool magicAim;
    UInt32 weaponState;

    AimStateSnapshot() : archeryAim(false), magicAim(false), weaponState(0u) {}
};

static void SampleAimStateHot(AimStateSnapshot& out)
{
    out = AimStateSnapshot();

    PlayerCharacter* pc = GetPlayer();
    if (!pc)
        return;

    // PERF2: one validated ActorState read covers both attack and weapon state.
    uint32_t* statePair = (uint32_t*)((uint8_t*)pc + kActorStateFlags04_Off);
    if (!IsReadablePtr(statePair, sizeof(uint32_t) * 2))
        return;
    const uint32_t flags04 = statePair[0];
    const uint32_t flags08 = statePair[1];
    out.weaponState = (flags08 >> 5) & 0x7u;

    // PERF2: process manager is resolved once; left/right equipped pointers are
    // contiguous in LE (+0x68/+0x6C), so validate/read them together.
    void** pProc = (void**)((uint8_t*)pc + kActorProcessManager_Off);
    if (!IsReadablePtr(pProc, sizeof(void*)) || !*pProc)
        return;

    void** equipped = (void**)((uint8_t*)(*pProc) + kActorProcessEquippedLeft_Off);
    if (!IsReadablePtr(equipped, sizeof(void*) * 2))
        return;

    void* left = equipped[0];
    void* right = equipped[1];
    const uint8_t leftType = GetFormTypeRaw(left);
    const uint8_t rightType = GetFormTypeRaw(right);

    if (right && rightType == kFormType_Weapon)
    {
        const uint8_t weaponType = GetWeaponTypeRaw(right);
        const bool bow =
            weaponType == kWeaponType_Bow ||
            weaponType == kWeaponType_CrossBow ||
            weaponType == kWeaponType_Bow2 ||
            weaponType == kWeaponType_CBow;
        if (bow)
        {
            const uint32_t attackState = (flags04 >> 28) & 0xFu;
            out.archeryAim =
                attackState == kAttackState_BowAttached ||
                (attackState >= kAttackState_BowDraw &&
                 attackState <= kAttackState_BowReleased);
        }
    }

    if (out.weaponState != 0u)
    {
        const bool leftMagic = leftType == kFormType_Spell || leftType == kFormType_Scroll;
        const bool rightMagic = rightType == kFormType_Spell || rightType == kFormType_Scroll;
        out.magicAim =
            (leftMagic && (gLeftAttackHeld || gDualAttackHeld)) ||
            (rightMagic && (gRightAttackHeld || gDualAttackHeld));
    }
}

static inline bool IsArcheryAimNow()
{
    PlayerCharacter* pc = GetPlayer();
    if (!pc) return false;
    if (!IsRightHandBowOrCrossbow(pc)) return false;

    uint32_t attackState = GetActorAttackState(pc);
    if (attackState == kAttackState_BowAttached)
        return true;

    return attackState >= kAttackState_BowDraw && attackState <= kAttackState_BowReleased;
}

static inline bool IsMagicAimNow()
{
    PlayerCharacter* pc = GetPlayer();
    if (!pc || IsWeaponSheathedNow(pc))
        return false;

    const uint8_t leftType = GetFormTypeRaw(GetEquippedLeftObject(pc));
    const uint8_t rightType = GetFormTypeRaw(GetEquippedRightObject(pc));
    const bool leftMagic = leftType == kFormType_Spell || leftType == kFormType_Scroll;
    const bool rightMagic = rightType == kFormType_Spell || rightType == kFormType_Scroll;

    // Equipping magic is not aim. Yield to vanilla only while the cast control
    // for the equipped magic hand is actually held, like bow draw aim.
    return (leftMagic && (gLeftAttackHeld || gDualAttackHeld)) ||
           (rightMagic && (gRightAttackHeld || gDualAttackHeld));
}


static inline bool ShouldDisableForAimSampled(bool archeryAimNow, bool magicAimNow, bool horseCameraNow)
{
    // PERF2: same proven Build 27/33 aim semantics, but callers that already
    // sampled bow/magic/camera state can reuse that sample instead of walking
    // equipped objects and camera state again in the same hot path.
    const UInt32 now = GetTickCount();
    bool archeryBlocked = false;
    bool magicBlocked = false;

    const bool archeryVanilla = horseCameraNow ? gDisableOnHorseArcheryAim : true;
    if (archeryVanilla && archeryAimNow)
    {
        gArcheryAimDisableUntilMs = now + gArcheryAimReleaseMs;
        archeryBlocked = true;
    }
    else
    {
        archeryBlocked = archeryVanilla && now < gArcheryAimDisableUntilMs;
        if (!archeryVanilla)
            gArcheryAimDisableUntilMs = 0;
    }

    if (gMagicAimVanillaMode && magicAimNow)
    {
        gMagicAimDisableUntilMs = now + gMagicAimReleaseMs;
        magicBlocked = true;
    }
    else
    {
        magicBlocked = gMagicAimVanillaMode && now < gMagicAimDisableUntilMs;
        if (!gMagicAimVanillaMode)
            gMagicAimDisableUntilMs = 0;
    }

    return archeryBlocked || magicBlocked;
}

static inline bool ShouldDisableForAim()
{
    CameraStateSnapshot camera;
    const bool haveCamera = SampleCameraStateSnapshot(camera);
    return ShouldDisableForAimSampled(
        IsArcheryAimNow(),
        IsMagicAimNow(),
        haveCamera && camera.horse);
}

static inline bool IsVanillaAimNowSampled(bool archeryAimNow, bool magicAimNow, bool horseCameraNow)
{
    if (horseCameraNow)
        return archeryAimNow && gDisableOnHorseArcheryAim;

    return archeryAimNow || (gMagicAimVanillaMode && magicAimNow);
}


static inline bool ShouldCharacterFollowCameraForVanillaAim(bool archeryAimNow, bool magicAimNow)
{
    if (IsHorseCameraNow())
        return false;

    if (archeryAimNow && gArcheryAimFollowMode == kAimFollow_CharacterFollowsCamera)
        return true;

    if (gMagicAimVanillaMode && magicAimNow &&
        gMagicAimFollowMode == kAimFollow_CharacterFollowsCamera)
        return true;

    return false;
}

static void ApplyVanillaAimEntryFollowPolicy(void* tps, bool archeryAimNow, bool magicAimNow)
{
    if (!tps || !gEnableYaw || !ShouldCharacterFollowCameraForVanillaAim(archeryAimNow, magicAimNow))
        return;

    PlayerCharacter* pc = GetPlayer();
    if (!pc || !EnsureTPSPointersReadable(tps))
        return;

    float* frx = TPS_FreeRotX(tps);
    const float freeRotX = *frx;
    if (!IsFinite(freeRotX))
        return;

    // Vanilla mode removes directional movement. For "Character follows camera"
    // preserve the current camera world heading at the ownership boundary by
    // rotating the body into the current freeRotation offset before vanilla TPS
    // takes over. The equal/opposite freeRotation compensation prevents a camera
    // snap. "Camera follows character" deliberately skips this and lets vanilla
    // recenter behind the actor.
    const float delta = WrapPi(freeRotX);
    if (fabsf(delta) < 0.0001f)
        return;

    float actorYaw = GetActorYaw(pc);
    if (!IsFinite(actorYaw))
        actorYaw = 0.0f;

    SetActorYaw(pc, WrapTwoPi(actorYaw + delta));
    *frx = WrapPi(freeRotX - delta);
    gLastYawTickMs = 0;

    if (gVerbose)
        Log("Aim vanilla entry: character follows camera delta=%.4f", delta);
}


static void ApplyTDMYawFromInput(void* tps, float inX, float inY)
{
    if (!gEnableYaw || DU_TargetOwnsRotation()) return;
    if (ShouldYieldCameraCompatibility("Yaw")) return;
    if (!tps) return;

    PlayerCharacter* pc = GetPlayer();
    if (!pc) return;

    float* frxPtr = TPS_FreeRotX(tps);
    if (!EnsureTPSPointersReadable(tps)) return;

    float freeRotX = *frxPtr;
    if (!IsFinite(freeRotX)) return;

    float len = sqrtf(inX * inX + inY * inY);
    if (!IsFinite(len) || len < gYawDeadZone) return;

    DWORD now = GetTickCount();
    float dt = 0.016f;
    if (gLastYawTickMs != 0)
    {
        DWORD dms = now - gLastYawTickMs;
        if (dms < 250) dt = (float)dms / 1000.0f;
    }
    gLastYawTickMs = now;

    float cx = inX;
    float cy = inY;
    Rotate2D(cx, cy, -freeRotX);

    float rel = atan2f(cx, cy);
    float actorYaw = GetActorYaw(pc);
    if (!IsFinite(actorYaw)) actorYaw = 0.0f;

    float desired = WrapTwoPi(actorYaw + rel);
    float delta = WrapPi(desired - actorYaw);

    float maxRadPerSec = (gYawMaxDegPerSec * 3.14159265358979323846f) / 180.0f;
    float maxStep = maxRadPerSec * dt;
    if (delta > maxStep) delta = maxStep;
    if (delta < -maxStep) delta = -maxStep;

    float newYaw = WrapTwoPi(actorYaw + delta);
    SetActorYaw(pc, newYaw);

    if (gYawCompensateFreeRot)
    {
        float newFRX = WrapPi(freeRotX - delta);
        *frxPtr = newFRX;
    }

    if (gVerbose)
    {
        Log("Yaw: in=(%.3f,%.3f) len=%.3f frx=%.3f rel=%.3f yaw=%.3f->%.3f delta=%.3f",
            inX, inY, len, freeRotX, rel, actorYaw, newYaw, delta);
    }
}

// ---------------------------- LegendaryMovement movement gate ----------------------------
static bool gRuntimeDisableLM = false;

static bool ShouldDisableLegendaryMovementMovement(void* data, CameraStateSnapshot* cameraOut)
{
    (void)data;
    if (cameraOut)
        *cameraOut = CameraStateSnapshot();

    // TDM: AI-driven => directional movement is false and vanilla movement wins.
    if (IsPlayerAIDriven_TDM_LE())
        return true;

    if (ShouldYieldCameraCompatibility("MoveGate"))
        return true;

    UpdatePOVGateStateMachine();
    TryFinishPOVRecovery(nullptr);

    // PERF2: one validated camera sample replaces the separate FP/TP/transition
    // queries plus the later horse check in RewriteMoveVecAndYaw.
    CameraStateSnapshot camera;
    if (!SampleCameraStateSnapshot(camera))
        return true;
    if (cameraOut)
        *cameraOut = camera;

    if (camera.firstPerson || !camera.thirdPerson || camera.transition)
        return true;

    if (IsPOVGateHeldNow())
        return true;

    if (gPOVRecovering)
        return true;

    // While external Lock On is active, Move releases LM movement/yaw ownership.
    if (ShouldExternalLockOnDisableLM("MoveGate"))
        return true;

    AimStateSnapshot aim;
    SampleAimStateHot(aim);
    const bool archeryDisableBuffered =
        ShouldDisableForAimSampled(aim.archeryAim, aim.magicAim, camera.horse);
    const LMWeaponPhase weaponPhase = LMWeaponPhaseFromState(aim.weaponState);
    if (!WantLegendaryMovementForThirdPersonStateSampled(
            camera.current, archeryDisableBuffered, weaponPhase))
        return true;

    return false;
}

static inline bool IsLegendaryMovementMoveActiveNow(void* data, CameraStateSnapshot* cameraOut)
{
    gRuntimeDisableLM = ShouldDisableLegendaryMovementMovement(data, cameraOut);
    return gLMEnabled && DU_MoveAllowed() && !gForceDisableLM && !gRuntimeDisableLM;
}

static volatile LONG gMoveCalls = 0, gMoveAllowed = 0, gMoveYaw = 0, gMoveGate = 0;

// The main plugin is the only consumer of InputEventDispatcher. It forwards the held controls and the left stick
// here, so the movement vector can be rebuilt from the real held state (see RewriteMoveVecAndYaw).
extern "C" void __cdecl DU_MoveControl(const char* control, bool held)
{
    InputStringHolder* strings = InputStringHolder::GetSingleton();
    if (!control || !strings) return;
    if (strings->leftAttack.data && _stricmp(control, strings->leftAttack.data) == 0) { gLeftAttackHeld = held; return; }
    if (strings->rightAttack.data && _stricmp(control, strings->rightAttack.data) == 0) { gRightAttackHeld = held; return; }
    if (strings->dualAttack.data && _stricmp(control, strings->dualAttack.data) == 0) { gDualAttackHeld = held; return; }
    SetDigitalMoveState(control, held, strings);
}
extern "C" void __cdecl DU_MoveStick(float x, float y)
{
    gAnalogMoveX = x;
    gAnalogMoveY = y;
}
extern "C" void __cdecl DU_MoveClearInput()
{
    gForwardHeld = gBackHeld = gLeftHeld = gRightHeld = false;
    gLeftAttackHeld = gRightAttackHeld = gDualAttackHeld = false;
    gAnalogMoveX = gAnalogMoveY = 0.0f;
}
extern "C" void __cdecl DU_MoveStats(LONG* calls, LONG* allowed, LONG* yaw, LONG* gate)
{
    *calls = InterlockedCompareExchange(&gMoveCalls, 0, 0);
    *allowed = InterlockedCompareExchange(&gMoveAllowed, 0, 0);
    *yaw = InterlockedCompareExchange(&gMoveYaw, 0, 0);
    *gate = InterlockedCompareExchange(&gMoveGate, 0, 0);
}
static void RewriteMoveVecAndYaw(void* data)
{
    InterlockedIncrement(&gMoveCalls);
    if (!data) { InterlockedExchange(&gMoveGate, 1); return; }
    if (DU_TargetOwnsRotation()) { InterlockedExchange(&gMoveGate, 2); return; }
    CameraStateSnapshot camera;
    if (!IsLegendaryMovementMoveActiveNow(data, &camera)) { InterlockedExchange(&gMoveGate, 3); return; }
    if (camera.horse) { InterlockedExchange(&gMoveGate, 4); return; }
    InterlockedIncrement(&gMoveAllowed);
    float* x = (float*)((uintptr_t)data + gMoveVecX);
    float* y = (float*)((uintptr_t)data + gMoveVecY);
    if (!IsReadablePtr(x, sizeof(float) * 2) || !IsFinite(*x) || !IsFinite(*y))
    { InterlockedExchange(&gMoveGate, 5); return; }
    // The vector persists between events and the AlwaysForward rewrite below collapses it to (0, magnitude).
    // The next key event then only sets its own axis, so a diagonal (D then W, or releasing W while D is held)
    // is lost. Rebuild the vector from the held controls (analog stick has priority), not from the last event.
    float vx = *x, vy = *y;
    {
        float tx = 0.0f, ty = 0.0f;
        bool digital = false;
        BuildCurrentMoveInput(tx, ty, &digital);
        const float tm = sqrtf(tx * tx + ty * ty);
        if (IsFinite(tm) && tm >= 0.001f)
        {
            if (digital) NormalizeMove2D(tx, ty);
            vx = tx; vy = ty;
            *x = vx; *y = vy;
        }
    }
    void* tps = IsTPSFresh() ? gLastTPS : nullptr;
    if (tps && gDecoupleCam && gEnableYaw)
    {
        InterlockedIncrement(&gMoveYaw);
        ApplyTDMYawFromInput(tps, vx, vy);
        InterlockedExchange(&gMoveGate, 6);
    }
    else InterlockedExchange(&gMoveGate, 7);
    if (gAlwaysForward)
    {
        float magnitude = sqrtf(vx * vx + vy * vy);
        if (IsFinite(magnitude)) { *x = 0.0f; *y = magnitude > 1.0f ? 1.0f : magnitude; }
    }
}
// ---------------------------- Movement hook ----------------------------
using FnMoveProc = void(__thiscall*)(void*, void*, void*);

static void* gMoveOrig2 = nullptr;
static void* gMoveOrig4 = nullptr;

static void __fastcall Hook_MoveThumb(void* self, void*, void* ev, void* data)
{
    auto orig = (FnMoveProc)gMoveOrig2;
    if (orig) orig(self, ev, data);
    RewriteMoveVecAndYaw(data);
}

static void __fastcall Hook_MoveButton(void* self, void*, void* ev, void* data)
{
    auto orig = (FnMoveProc)gMoveOrig4;
    if (orig) orig(self, ev, data);
    RewriteMoveVecAndYaw(data);
}

static bool HookMovement()
{
    uintptr_t base = 0;
    if (!GetExeBase(base)) return false;

    void** mvV = (void**)(base + gMovementVtblRVA);
    Log("Movement vtable=%p (RVA=0x%08X)", mvV, gMovementVtblRVA);
    if (!IsReadablePtr(mvV, sizeof(void*) * 8)) return false;

    if (!PatchVFunc(mvV, 2, (void*)&Hook_MoveThumb, &gMoveOrig2)) return false;
    if (!PatchVFunc(mvV, 4, (void*)&Hook_MoveButton, &gMoveOrig4))
    {
        PatchVFunc(mvV, 2, gMoveOrig2, nullptr);
        return false;
    }

    Log("Movement hooks OK: orig2=%p orig4=%p", gMoveOrig2, gMoveOrig4);
    return true;
}

// ---------------------------- ThirdPersonState manager hook ----------------------------
using FnTPSBool = void(__thiscall*)(void*, bool);
static void* gTPS_OrigManager = nullptr;


static void __fastcall TPS_ManagerBody(void* tps, void*, bool weaponSheathed)
{


    auto orig = (FnTPSBool)gTPS_OrigManager;

    // TDM: IsFreeCamera() is false while AI-driven, so ThirdPersonState delegates to vanilla.
    // Do this before any Move freeRotation / soft-look / manager ownership writes.
    if (!DU_MoveAllowed() && !gManagerLMWasActive) { if (orig) orig(tps, weaponSheathed); return; }
    if (IsPlayerAIDriven_TDM_LE())
    {
        if (orig)
            orig(tps, weaponSheathed);
        return;
    }

    if (weaponSheathed)
        gLearnedTPS_Sheathed = tps;
    else
        gLearnedTPS_Unsheathed = tps;

    gLastTPS = tps;
    gLastTPSSeenMs = GetTickCount();
    gLastTPSWasSheathed = weaponSheathed;

    UpdatePOVGateStateMachine();

    CameraStateSnapshot tpsCamera;
    const bool haveTPSCamera = SampleCameraStateSnapshot(tpsCamera);
    AimStateSnapshot tpsAim;
    SampleAimStateHot(tpsAim);
    const bool isArcheryAimNow = tpsAim.archeryAim;
    const bool isMagicAimNow = tpsAim.magicAim;
    const bool vanillaAimNow = IsVanillaAimNowSampled(
        isArcheryAimNow, isMagicAimNow, haveTPSCamera && tpsCamera.horse);
    const bool aimDisableBuffered = ShouldDisableForAimSampled(
        isArcheryAimNow, isMagicAimNow, haveTPSCamera && tpsCamera.horse);
    const bool weaponStateChanged = (gLastWeaponWasSheathedForSave != weaponSheathed);
    const bool archeryStateChanged = (gWasArcheryAimLastFrame != isArcheryAimNow);
    const bool magicStateChanged = (gWasMagicAimLastFrame != isMagicAimNow);
    const bool vanillaAimEntered = vanillaAimNow && !gWasVanillaAimLastFrame;

    if (gVerbose && (weaponStateChanged || archeryStateChanged || magicStateChanged))
    {
        float rx = 0.0f, ry = 0.0f;
        float* x = TPS_FreeRotX(tps);
        float* y = TPS_FreeRotY(tps);
        if (IsReadablePtr(x, sizeof(float))) rx = *x;
        if (IsReadablePtr(y, sizeof(float))) ry = *y;
        const LMWeaponPhase logPhase = LMWeaponPhaseFromState(tpsAim.weaponState);
        Log("TPS transition: weaponChange=%d archeryChange=%d magicChange=%d aimBuffered=%d transitionBuffered=%d phase=%s freeRotNow=(%.3f, %.3f)",
            weaponStateChanged ? 1 : 0, archeryStateChanged ? 1 : 0, magicStateChanged ? 1 : 0, aimDisableBuffered ? 1 : 0, ShouldDisableForWeaponTransitionSampled(logPhase) ? 1 : 0, DescribeLMWeaponPhase(logPhase), rx, ry);
    }

    gLastWeaponWasSheathedForSave = weaponSheathed;

    const LMWeaponPhase weaponPhase = LMWeaponPhaseFromState(tpsAim.weaponState);
    const bool transitionDisableBuffered = ShouldDisableForWeaponTransitionSampled(weaponPhase);
    const bool stateEnabled = IsThirdPersonModeEnabledForPhase(weaponPhase);
    const bool externalLockOnActive = ShouldExternalLockOnDisableLM("TPSManager");
    const bool cameraCompatYield = ShouldYieldCameraCompatibility("TPSManager");
    const bool wantLM = gLMEnabled && DU_MoveAllowed() && !gForceDisableLM && gDecoupleCam && stateEnabled &&
        !aimDisableBuffered && !transitionDisableBuffered && !externalLockOnActive && !cameraCompatYield;
    const bool wasLM = gManagerLMWasActive;

    if (wasLM && vanillaAimEntered)
        ApplyVanillaAimEntryFollowPolicy(tps, isArcheryAimNow, isMagicAimNow);

    gWasArcheryAimLastFrame = isArcheryAimNow;
    gWasMagicAimLastFrame = isMagicAimNow;
    gWasVanillaAimLastFrame = vanillaAimNow;

    if (!wantLM)
    {
        const bool aimDisable = gAimReacquireFromCurrentCamera &&
            (vanillaAimNow || aimDisableBuffered);
        // External camera owners must always resume from the camera they leave on
        // screen. Reuse the proven AimReacquirePending re-entry path rather than
        // restoring/zeroing a pre-dialogue or pre-Enhanced-Camera snapshot.
        const bool externalCameraDisable = cameraCompatYield;
        const bool reacquireFromCurrentCamera = aimDisable || externalCameraDisable;

        if (wasLM && !gPOVHoldLatched && !gPOVRecovering)
        {
            if (reacquireFromCurrentCamera)
            {
                gAimReacquirePending = true;
                ClearLMFreeRotSnapshot(externalCameraDisable ? "ExternalCameraOwnershipYield" : "AimCameraOwnershipYield");
            }
            else
            {
                SaveLMFreeRotSnapshot(tps, "TPSManagerDisable");
            }
        }

        SetFreeRotEnabled(tps, false);
        if (wasLM && !gPOVHoldLatched)
        {
            if (!reacquireFromCurrentCamera)
                ZeroFreeRotNow(tps);
            gLastYawTickMs = 0;
            gLastSwimTickMs = 0;
        }

        gNeedOneShotOriginalTPSRearm = true;
        gManagerLMWasActive = false;

        if (orig)
            orig(tps, weaponSheathed);
        return;
    }

    bool didOneShotOrigRearm = false;
    if (!wasLM && gNeedOneShotOriginalTPSRearm && orig)
    {
        orig(tps, weaponSheathed);
        didOneShotOrigRearm = true;
    }

    SetFreeRotEnabled(tps, true);
    if (!wasLM && !gPOVHoldLatched && !gPOVRecovering)
    {
        if (gAimReacquirePending)
        {
            // Aim/external camera ownership moves the camera intentionally. Never
            // restore the old freeRot snapshot; adopt the visible camera as baseline.
            ClearLMFreeRotSnapshot("CameraReacquireCurrent");
            gAimReacquirePending = false;
        }
        else if (gNeedRestoreLMFreeRot)
            RestoreLMFreeRotSnapshot(tps, "TPSManagerEnable");
        else if (gZeroFreeRotOnEnable)
            ZeroFreeRotNow(tps);

        gLastYawTickMs = 0;
        gLastSwimTickMs = 0;

        if (gVerbose)
            Log("TPS re-entry: LM rearmed by manager; restorePending=%d aimReacquire=%d oneShotOrig=%d phase=%s transitionBuffered=%d",
                gNeedRestoreLMFreeRot ? 1 : 0, gAimReacquirePending ? 1 : 0, didOneShotOrigRearm ? 1 : 0, DescribeLMWeaponPhase(weaponPhase), transitionDisableBuffered ? 1 : 0);
    }

    gNeedOneShotOriginalTPSRearm = false;
    gManagerLMWasActive = true;

    TryFinishPOVRecovery(tps);


    if (!gPOVHoldLatched && !gPOVRecovering)
        ; // O alvo e controlado pelo Dragonborn Unleashed.

    if (gVerbose)
    {
        float frx = 0.f, fry = 0.f;
        float* x = TPS_FreeRotX(tps);
        float* y = TPS_FreeRotY(tps);
        if (IsReadablePtr(x, sizeof(float))) frx = *x;
        if (IsReadablePtr(y, sizeof(float))) fry = *y;

        uint32_t flags = 0;
        uint32_t* pFlags = (uint32_t*)((uint8_t*)tps + 0x7C);
        if (IsReadablePtr(pFlags, sizeof(uint32_t))) flags = *pFlags;
        int freeRotBool = -1;
        bool* pFreeRotBool = TPS_FreeRotEnabledBool(tps);
        if (IsReadablePtr(pFreeRotBool, sizeof(bool))) freeRotBool = *pFreeRotBool ? 1 : 0;

        Log("TPS OVERRIDE: tps=%p sheathedParam=%d phase=%s wantLM=%d wasLM=%d freeRot(%.3f,%.3f) flags@+0x7C=0x%08X freeRotEnabled@+0x%X=%d archeryAim=%d archeryBuffered=%d transitionBuffered=%d enabled=%d learnedSheathed=%p learnedUnsheathed=%p",
            tps, weaponSheathed ? 1 : 0, DescribeLMWeaponPhase(weaponPhase), wantLM ? 1 : 0, wasLM ? 1 : 0, frx, fry, flags, gTPS_FreeRotEnabled_Off, freeRotBool,
            isArcheryAimNow ? 1 : 0, aimDisableBuffered ? 1 : 0, transitionDisableBuffered ? 1 : 0,
            stateEnabled ? 1 : 0,
            gLearnedTPS_Sheathed,
            gLearnedTPS_Unsheathed);
    }

    if (gSkipManagerOriginal)
        return;

    if (orig)
        orig(tps, weaponSheathed);
}

extern "C" void __cdecl DU_AfterCameraUpdate();
// Unico dono do update da camara de 3a pessoa: primeiro o movimento/camara, depois o que o plugin principal quer segurar (corpo no alvo).
static void __fastcall Hook_TPS_Manager(void* tps, void* edx, bool weaponSheathed)
{
    TPS_ManagerBody(tps, edx, weaponSheathed);
    DU_AfterCameraUpdate();
}

static bool HookThirdPerson()
{
    uintptr_t base = 0;
    if (!GetExeBase(base)) return false;

    void** tpV = (void**)(base + gThirdPersonVtblRVA);
    Log("ThirdPersonState vtable=%p (RVA=0x%08X)", tpV, gThirdPersonVtblRVA);
    if (!IsReadablePtr(tpV, sizeof(void*) * 24)) return false;

    if (!PatchVFunc(tpV, gThirdPersonManagerIndex, (void*)&Hook_TPS_Manager, &gTPS_OrigManager))
        return false;

    Log("ThirdPerson manager hook OK: vfunc[%d] orig=%p", gThirdPersonManagerIndex, gTPS_OrigManager);
    return true;
}


#if defined(_M_IX86)
#endif


extern "C" bool __cdecl DU_StartMovement()
{
    static bool attempted = false;
    static bool active = false;
    if (attempted) return active;
    attempted = true;
    LoadIni();
    if (!HookMovement()) return false;
    if (!HookThirdPerson())
    {
        uintptr_t base = 0;
        if (GetExeBase(base))
        {
            auto table = (void**)(base + gMovementVtblRVA);
            PatchVFunc(table, 2, gMoveOrig2, nullptr);
            PatchVFunc(table, 4, gMoveOrig4, nullptr);
        }
        return false;
    }
    // Cavalo: sem gancho de camara nesta fase (a camara do cavalo e a do jogo).
    HookTogglePOVHandler();
    HookPOVStateProcessButtons();
    active = true;
    return true;
}
