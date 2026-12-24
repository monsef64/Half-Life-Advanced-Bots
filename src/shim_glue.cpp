// shim_glue.cpp - standalone-mod glue (no Metamod required).
//
// The engine loads this shared object as the game DLL: either as the
// "hlab" mod's dlls/hl_i386.so (via liblist.gam, assets fall back to
// valve/), or dropped in over valve/dlls/hl_i386.so with the original
// renamed to hl_i386.orig.so.
//
// We dlopen() Valve's original game DLL, forward GiveFnptrsToDll to
// it, copy its DLL_FUNCTIONS table, and then overwrite the few
// entries HLAB hooks with wrappers that run the original plus our
// bot logic - the same hook points and orderings as the Metamod glue
// in dllapi.cpp, minus Metamod itself.  Every other entry forwards
// verbatim to Valve's code.
//
// Original DLL search order:
//   1. $HLAB_ORIGDLL                    (operator override)
//   2. <gamedir>/dlls/hl_i386.orig.so   (drop-in mode)
//   3. valve/dlls/hl_i386.orig.so       (drop-in, pre-GiveFnptrs probe)
//   4. valve/dlls/hl_i386.so            (standalone -game hlab mode)
// The current gamedir's dlls/hl_i386.so is never tried: that is us.
//
// The engine may call GetEntityAPI2 before or after
// GiveFnptrsToDll, so original-DLL loading/forwarding is lazy and
// idempotent in both entry points.
#define _GNU_SOURCE 1 // for dladdr() in <dlfcn.h>
#include "engine_bot.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WINAPI
#define WINAPI
#endif

namespace hlab {
enginefuncs_t g_engfuncs;
globalvars_t *gpGlobals = NULL;
} // namespace hlab

using namespace hlab;

// Avoid linking to libstdc++ for operator new/delete (same pattern
// as h_export.cpp in the Metamod build).
#if defined(linux) || defined(__linux__)
extern "C" void __cxa_pure_virtual(void) {}

void *operator new(size_t size)
{
	return malloc(size);
}

void *operator new[](size_t size)
{
	return malloc(size);
}

void operator delete(void *ptr)
{
	free(ptr);
}

void operator delete[](void *ptr)
{
	free(ptr);
}

// Sized delete (referenced when built as C++14 and above).
void operator delete(void *ptr, size_t)
{
	free(ptr);
}

void operator delete[](void *ptr, size_t)
{
	free(ptr);
}

void *operator new(size_t size, void *ptr)
{
	(void)size;
	return ptr;
}

void *operator new[](size_t size, void *ptr)
{
	(void)size;
	return ptr;
}
#endif

extern "C" void WINAPI GiveFnptrsToDll(enginefuncs_t *pengfuncsFromEngine, globalvars_t *pGlobals);

namespace {

typedef void (*GIVEFNPTRS_FN)(enginefuncs_t *, globalvars_t *);

DLL_FUNCTIONS g_origFuncs;
void *g_origHandle = NULL;
GIVEFNPTRS_FN g_origGiveFnptrs = NULL;
GETENTITYAPI2_FN g_origGetEntityAPI2 = NULL;
GETNEWDLLFUNCTIONS_FN g_origGetNewDllFunctions = NULL;
bool g_origForwarded = false;
bool g_attached = false;
char g_origPath[512] = "";
enginefuncs_t *g_pendingEngfuncs = NULL;
globalvars_t *g_pendingGlobals = NULL;

// ------------------------------------------------------------ hooks
// Same bodies/orderings as dllapi.cpp (the Metamod glue), calling the
// original through g_origFuncs instead of metamod's table.

void ShimMilestone(const char *msg); // defined below, before TryLoadOriginal

void shim_GameInit(void)
{
	ShimMilestone("GameInit: calling original");
	if (g_origFuncs.pfnGameInit) g_origFuncs.pfnGameInit();
	ShimMilestone("GameInit: original returned, calling HLAB");
	OnGameInit();
	ShimMilestone("GameInit: HLAB done");
}

void shim_ClientDisconnect(edict_t *pEntity)
{
	OnClientDisconnect(pEntity);
	if (g_origFuncs.pfnClientDisconnect) g_origFuncs.pfnClientDisconnect(pEntity);
}

void shim_ClientKill(edict_t *pEntity)
{
	OnClientKill(pEntity);
	if (g_origFuncs.pfnClientKill) g_origFuncs.pfnClientKill(pEntity);
}

void shim_ClientPutInServer(edict_t *pEntity)
{
	if (g_origFuncs.pfnClientPutInServer) g_origFuncs.pfnClientPutInServer(pEntity);
	OnClientPutInServer(pEntity);
}

void shim_ClientCommand(edict_t *pEntity)
{
	if (OnClientCommand(pEntity)) return; // consumed by HLAB
	if (g_origFuncs.pfnClientCommand) g_origFuncs.pfnClientCommand(pEntity);
}

int shim_Spawn(edict_t *pent)
{
	// Same precache-window trick as the Metamod glue (see dllapi).
	OnEntitySpawnPrecache(pent, "pfnSpawn hook");
	return g_origFuncs.pfnSpawn ? g_origFuncs.pfnSpawn(pent) : 0;
}

void shim_ServerActivate(edict_t *pEdictList, int edictCount, int clientMax)
{
	// Precache gargantua assets before the game sees
	// ServerActivate (still the loading state at this point).
	OnEntitySpawnPrecache(pEdictList, "ServerActivate (pre-game)");
	if (g_origFuncs.pfnServerActivate)
		g_origFuncs.pfnServerActivate(pEdictList, edictCount, clientMax);
	OnServerActivate(edictCount, clientMax);
}

void shim_ServerDeactivate(void)
{
	OnServerDeactivate();
	if (g_origFuncs.pfnServerDeactivate) g_origFuncs.pfnServerDeactivate();
}

void shim_PlayerPreThink(edict_t *pEntity)
{
	// Flag maintenance only; bot driving happens in StartFrame.
	OnPlayerPreThink(pEntity);
	if (g_origFuncs.pfnPlayerPreThink) g_origFuncs.pfnPlayerPreThink(pEntity);
}

void shim_StartFrame(void)
{
	OnStartFrame();
	if (g_origFuncs.pfnStartFrame) g_origFuncs.pfnStartFrame();
}

// ------------------------------------------------- original loading

// Milestone logging for the shim load sequence: always to the
// engine console ([HLAB] prefix), and additionally appended to
// hlab/shim_debug.log when HLAB_SHIM_DEBUG is set (used by CI to
// pinpoint early-load crashes even if the console dies with us).
void ShimMilestone(const char *msg)
{
	Log("shim: %s", msg);
	fprintf(stderr, "[HLAB-SHIM] %s\n", msg); // unbuffered: survives stdout buffering
	fflush(stderr);
	if (getenv("HLAB_SHIM_DEBUG")) {
		static char path[512] = "";
		if (!path[0]) {
			// Resolve "<shimdir>/../shim_debug.log" so the file lands
			// next to the game dir regardless of the server CWD.
			Dl_info info;
			if (dladdr((void *)&ShimMilestone, &info) && info.dli_fname) {
				const char *slash = strrchr(info.dli_fname, '/');
				if (slash)
					snprintf(path, sizeof(path), "%.*s/../shim_debug.log", (int)(slash - info.dli_fname), info.dli_fname);
			}
			if (!path[0])
				snprintf(path, sizeof(path), "hlab/shim_debug.log");
		}
		FILE *f = fopen(path, "a");
		if (f) {
			fprintf(f, "%s\n", msg);
			fclose(f);
		}
	}
}

bool TryLoadOriginal(const char *path)
{
	if (!path || !path[0]) return false;
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!handle) {
		const char *err = dlerror();
		char buf[640];
		snprintf(buf, sizeof(buf), "dlopen(%s) failed: %s", path, err ? err : "?");
		ShimMilestone(buf);
		return false;
	}
	GIVEFNPTRS_FN giveFnptrs = (GIVEFNPTRS_FN)dlsym(handle, "GiveFnptrsToDll");
	// Refuse to wrap ourselves (if a search path ever points back at
	// this very library, forwarding would recurse forever).
	if (!giveFnptrs || giveFnptrs == (GIVEFNPTRS_FN)&GiveFnptrsToDll) {
		dlclose(handle);
		return false;
	}
	g_origHandle = handle;
	g_origGiveFnptrs = giveFnptrs;
	g_origGetEntityAPI2 = (GETENTITYAPI2_FN)dlsym(handle, "GetEntityAPI2");
	g_origGetNewDllFunctions = (GETNEWDLLFUNCTIONS_FN)dlsym(handle, "GetNewDLLFunctions");
	snprintf(g_origPath, sizeof(g_origPath), "%s", path);
	{
		char buf[640];
		snprintf(buf, sizeof(buf), "loaded original DLL candidate: %s", path);
		ShimMilestone(buf);
	}
	return true;
}

// Idempotent: safe to call from both GiveFnptrsToDll and
// GetEntityAPI2, in whichever order the engine uses.
void LoadOriginalDll()
{
	if (g_origGiveFnptrs) return; // already loaded
	ShimMilestone("LoadOriginalDll: probing for original game DLL");

	bool loaded = false;
	const char *envPath = getenv("HLAB_ORIGDLL");
	if (envPath && envPath[0])
		loaded = TryLoadOriginal(envPath);

	if (!loaded && g_engfuncs.pfnGetGameDir) {
		char gameDir[256] = "";
		// Pass (buf, maxlength): correct for the newer 2-arg engine
		// signature and harmless for the old 1-arg one (x86 cdecl).
		typedef void (*PFN_GetGameDir2)(char *, int);
		((PFN_GetGameDir2)g_engfuncs.pfnGetGameDir)(gameDir, (int)sizeof(gameDir));
		if (gameDir[0]) {
			char path[512];
			snprintf(path, sizeof(path), "%s/dlls/hl_i386.orig.so", gameDir);
			loaded = TryLoadOriginal(path);
		}
	}
	if (!loaded) {
		// CWD-independent candidates derived from the shim library
		// path itself ("<root>/<gamedir>/dlls/hl_i386.so"): the
		// sibling hl_i386.orig.so (drop-in mode) and <root>/valve/dlls/*.
		// These matter when HLDS was launched from a different working
		// directory (systemd unit, desktop shortcut, ...).
		Dl_info info;
		if (dladdr((void *)&GiveFnptrsToDll, &info) && info.dli_fname && info.dli_fname[0]) {
			const char *fname = info.dli_fname;
			const char *slash = strrchr(fname, '/');
			if (slash) {
				char path[512];
				size_t dirLen = (size_t)(slash - fname); // ".../<gamedir>/dlls"
				snprintf(path, sizeof(path), "%.*s/hl_i386.orig.so", (int)dirLen, fname);
				loaded = TryLoadOriginal(path);
				if (!loaded) {
					// Walk back two components ("dlls", "<gamedir>") to the HLDS root.
					size_t i = dirLen;
					int comps = 0;
					while (i > 0 && comps < 2) {
						i--;
						if (fname[i] == '/') comps++;
					}
					if (i > 0) {
						char root[512];
						snprintf(root, sizeof(root), "%.*s", (int)i, fname);
						snprintf(path, sizeof(path), "%s/valve/dlls/hl_i386.orig.so", root);
						loaded = TryLoadOriginal(path);
						if (!loaded) {
							snprintf(path, sizeof(path), "%s/valve/dlls/hl_i386.so", root);
							loaded = TryLoadOriginal(path);
						}
					}
				}
			}
		}
	}
	if (!loaded)
		loaded = TryLoadOriginal("valve/dlls/hl_i386.orig.so");
	if (!loaded)
		loaded = TryLoadOriginal("valve/dlls/hl_i386.so");

	if (!loaded) {
		Log("ERROR: could not load the original Half-Life game DLL.");
		Log("Looked for $HLAB_ORIGDLL, <gamedir>/dlls/hl_i386.orig.so and valve/dlls/hl_i386.so.");
		Log("Standalone mode: install into a stock HLDS tree (valve/dlls/hl_i386.so must exist).");
		Log("Drop-in mode: rename valve/dlls/hl_i386.so to hl_i386.orig.so and put this shim in its place.");
	}
}

// Hand the engine's real tables to the original game DLL, once we
// have both the original loaded and the engine's pointers.
void ForwardGiveFnptrs()
{
	if (!g_origGiveFnptrs || g_origForwarded || !g_pendingEngfuncs) return;
	ShimMilestone("forwarding GiveFnptrsToDll to original");
	g_origGiveFnptrs(g_pendingEngfuncs, g_pendingGlobals);
	g_origForwarded = true;
	ShimMilestone("original GiveFnptrsToDll returned");
	Log("standalone shim wrapping original game DLL: %s", g_origPath);
}

void AttachOnce()
{
	if (g_attached) return;
	g_attached = true;
	OnPluginAttach();
}

} // namespace

extern "C" void WINAPI GiveFnptrsToDll(enginefuncs_t *pengfuncsFromEngine, globalvars_t *pGlobals)
{
	memcpy(&g_engfuncs, pengfuncsFromEngine, sizeof(enginefuncs_t));
	gpGlobals = pGlobals;
	g_pendingEngfuncs = pengfuncsFromEngine;
	g_pendingGlobals = pGlobals;
	LoadOriginalDll();
	ForwardGiveFnptrs();
	AttachOnce();
}

C_DLLEXPORT int GetEntityAPI2(DLL_FUNCTIONS *pFunctionTable, int *interfaceVersion)
{
	if (!pFunctionTable) {
		Log("GetEntityAPI2 called with null pFunctionTable");
		return FALSE;
	} else if (!interfaceVersion || *interfaceVersion != INTERFACE_VERSION) {
		if (interfaceVersion)
			*interfaceVersion = INTERFACE_VERSION;
		Log("GetEntityAPI2 version mismatch; requested=%d ours=%d",
			interfaceVersion ? *interfaceVersion : -1, INTERFACE_VERSION);
		return FALSE;
	}

	LoadOriginalDll();
	ForwardGiveFnptrs();
	AttachOnce();

	memset(&g_origFuncs, 0, sizeof(g_origFuncs));
	if (g_origGetEntityAPI2) {
		int version = *interfaceVersion;
		if (!g_origGetEntityAPI2(&g_origFuncs, &version)) {
			*interfaceVersion = version;
			Log("original game DLL refused GetEntityAPI2 (its interface version is %d)", version);
			return FALSE;
		}
	} else {
		Log("warning: original game DLL has no GetEntityAPI2 export; only bot hooks will be installed.");
	}

	pfnOrigClientUserInfoChanged = g_origFuncs.pfnClientUserInfoChanged;
	pfnOrigClientConnect = g_origFuncs.pfnClientConnect;
	pfnOrigClientPutInServer = g_origFuncs.pfnClientPutInServer;
	pfnOrigClientKill = g_origFuncs.pfnClientKill;
	pfnOrigSpawn = g_origFuncs.pfnSpawn;
	pfnOrigKeyValue = g_origFuncs.pfnKeyValue;
	pfnOrigUse = g_origFuncs.pfnUse;

	ShimMilestone("GetEntityAPI2: installing hook table");
	// Start from a verbatim copy of the original table (every entry
	// forwards to Valve's code), then splice in our hooks.
	memcpy(pFunctionTable, &g_origFuncs, sizeof(DLL_FUNCTIONS));
	pFunctionTable->pfnGameInit = shim_GameInit;
	pFunctionTable->pfnSpawn = shim_Spawn;
	pFunctionTable->pfnClientDisconnect = shim_ClientDisconnect;
	pFunctionTable->pfnClientKill = shim_ClientKill;
	pFunctionTable->pfnClientPutInServer = shim_ClientPutInServer;
	pFunctionTable->pfnClientCommand = shim_ClientCommand;
	pFunctionTable->pfnServerActivate = shim_ServerActivate;
	pFunctionTable->pfnServerDeactivate = shim_ServerDeactivate;
	pFunctionTable->pfnPlayerPreThink = shim_PlayerPreThink;
	pFunctionTable->pfnStartFrame = shim_StartFrame;
	return TRUE;
}

// Forwarded verbatim to the original game DLL (engines that ask for
// the "new" table, e.g. for pfnOnFreeEntPrivateData, get Valve's own
// entry; we have no hooks in that table).
C_DLLEXPORT int GetNewDLLFunctions(NEW_DLL_FUNCTIONS *pNewFunctionTable, int *interfaceVersion)
{
	if (!pNewFunctionTable || !interfaceVersion) {
		Log("GetNewDLLFunctions called with null argument(s)");
		return FALSE;
	} else if (*interfaceVersion != INTERFACE_VERSION) {
		*interfaceVersion = INTERFACE_VERSION;
		Log("GetNewDLLFunctions version mismatch; requested=%d ours=%d",
			*interfaceVersion, INTERFACE_VERSION);
		return FALSE;
	}
	LoadOriginalDll();
	ForwardGiveFnptrs();
	if (!g_origGetNewDllFunctions) {
		Log("warning: original game DLL has no GetNewDLLFunctions export.");
		return FALSE;
	}
	return g_origGetNewDllFunctions(pNewFunctionTable, interfaceVersion);
}
