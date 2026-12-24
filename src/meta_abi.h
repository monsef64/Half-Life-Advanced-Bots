// meta_abi.h - the slice of the Metamod plugin ABI this plugin uses.
//
// Written against the documented Metamod (metamod-hl1 / metamod-p)
// plugin interface, interface version "5:13".  Only the structures and
// macros the plugin actually needs are reproduced here; the engine and
// game-DLL function tables come from the Half-Life SDK headers in
// third_party/hlsdk.  GPL note: ABI struct layouts are facts of the
// interface, not creative code; see third_party/NOTICE.
#ifndef HLAB_META_ABI_H
#define HLAB_META_ABI_H

#include <extdll.h> // HL SDK: enginefuncs_t, DLL_FUNCTIONS, globalvars_t, ...

#ifndef C_DLLEXPORT
#if defined(__linux__) || defined(__APPLE__)
#define C_DLLEXPORT extern "C" __attribute__((visibility("default")))
#else
#define C_DLLEXPORT extern "C"
#endif
#endif

#define META_INTERFACE_VERSION "5:13"

// Flags for plugin to indicate when it can be loaded/unloaded.
typedef enum {
	PT_NEVER = 0,
	PT_STARTUP,
	PT_CHANGELEVEL,
	PT_ANYTIME,
	PT_ANYPAUSE
} PLUG_LOADTIME;

typedef enum {
	PNL_NULL = 0,
	PNL_INI_DELETED,
	PNL_FILE_NEWER,
	PNL_COMMAND,
	PNL_CMD_FORCED,
	PNL_DELAYED,
	PNL_PLUGIN,
	PNL_PLG_FORCED,
	PNL_RELOAD
} PL_UNLOAD_REASON;

typedef struct {
	const char *ifvers;
	const char *name;
	const char *version;
	const char *date;
	const char *author;
	const char *url;
	const char *logtag;
	PLUG_LOADTIME loadable;
	PLUG_LOADTIME unloadable;
} plugin_info_t;
typedef plugin_info_t *plid_t;
#define PLID (&Plugin_info)
extern plugin_info_t Plugin_info;

// Metamod utility table.  HLAB does not call metamod utility functions
// (logging goes through the engine), so the layout is opaque here.
struct mutil_funcs_s;
typedef struct mutil_funcs_s mutil_funcs_t;

// Flags returned by a plugin hook.
typedef enum {
	MRES_UNSET = 0,
	MRES_IGNORED,
	MRES_HANDLED,
	MRES_OVERRIDE,
	MRES_SUPERCEDE
} META_RES;

typedef struct meta_globals_s {
	META_RES mres;
	META_RES prev_mres;
	META_RES status;
	void *orig_ret;
	void *override_ret;
} meta_globals_t;

extern meta_globals_t *gpMetaGlobals;
#define SET_META_RESULT(result) gpMetaGlobals->mres = result
#define RETURN_META(result)      \
	do {                         \
		gpMetaGlobals->mres = result; \
		return;                  \
	} while (0)
#define RETURN_META_VALUE(result, value) \
	do {                                 \
		gpMetaGlobals->mres = result;    \
		return (value);                  \
	} while (0)
#define META_RESULT_PREVIOUS gpMetaGlobals->prev_mres

// Function-table getter typedefs (names per metamod dllapi.h).
typedef int (*GETENTITYAPI_FN)(DLL_FUNCTIONS *pFunctionTable, int interfaceVersion);
typedef int (*GETENTITYAPI2_FN)(DLL_FUNCTIONS *pFunctionTable, int *interfaceVersion);
typedef int (*GETNEWDLLFUNCTIONS_FN)(NEW_DLL_FUNCTIONS *pNewFunctionTable, int *interfaceVersion);
typedef int (*GET_ENGINE_FUNCTIONS_FN)(enginefuncs_t *pengfuncsFromEngine, int *interfaceVersion);

typedef struct {
	GETENTITYAPI_FN pfnGetEntityAPI;
	GETENTITYAPI_FN pfnGetEntityAPI_Post;
	GETENTITYAPI2_FN pfnGetEntityAPI2;
	GETENTITYAPI2_FN pfnGetEntityAPI2_Post;
	GETNEWDLLFUNCTIONS_FN pfnGetNewDLLFunctions;
	GETNEWDLLFUNCTIONS_FN pfnGetNewDLLFunctions_Post;
	GET_ENGINE_FUNCTIONS_FN pfnGetEngineFunctions;
	GET_ENGINE_FUNCTIONS_FN pfnGetEngineFunctions_Post;
} META_FUNCTIONS;

typedef struct {
	DLL_FUNCTIONS *dllapi_table;
	NEW_DLL_FUNCTIONS *newapi_table;
} gamedll_funcs_t;

extern gamedll_funcs_t *gpGamedllFuncs;
extern mutil_funcs_t *gpMetaUtilFuncs;

// Convenience macros for calling the original game-DLL functions.
#define MDLL_FUNC gpGamedllFuncs->dllapi_table
#define MDLL_GameInit MDLL_FUNC->pfnGameInit
#define MDLL_ClientDisconnect MDLL_FUNC->pfnClientDisconnect
#define MDLL_ClientKill MDLL_FUNC->pfnClientKill
#define MDLL_Spawn MDLL_FUNC->pfnSpawn
#define MDLL_ClientConnect MDLL_FUNC->pfnClientConnect
#define MDLL_ClientPutInServer MDLL_FUNC->pfnClientPutInServer
#define MDLL_ClientCommand MDLL_FUNC->pfnClientCommand
#define MDLL_ClientUserInfoChanged MDLL_FUNC->pfnClientUserInfoChanged
#define MDLL_ServerActivate MDLL_FUNC->pfnServerActivate
#define MDLL_ServerDeactivate MDLL_FUNC->pfnServerDeactivate
#define MDLL_PlayerPreThink MDLL_FUNC->pfnPlayerPreThink
#define MDLL_StartFrame MDLL_FUNC->pfnStartFrame

// Exported by meta_api.cpp; called by metamod.
#ifdef __cplusplus
extern "C" {
#endif
C_DLLEXPORT void Meta_Init(void);
C_DLLEXPORT int Meta_Query(const char *interfaceVersion, plugin_info_t **plinfo, mutil_funcs_t *pMetaUtilFuncs);
C_DLLEXPORT int Meta_Attach(PLUG_LOADTIME now, META_FUNCTIONS *pFunctionTable, meta_globals_t *pMGlobals, gamedll_funcs_t *pGamedllFuncs);
C_DLLEXPORT int Meta_Detach(PLUG_LOADTIME now, PL_UNLOAD_REASON reason);
#ifdef __cplusplus
}
#endif

#endif // HLAB_META_ABI_H
