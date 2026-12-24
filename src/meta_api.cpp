// meta_api.cpp - metamod plugin interface (Meta_Query/Attach/Detach).
//
// Implements the documented metamod plugin ABI (interface "5:13"):
// metamod calls Meta_Query to learn about the plugin, Meta_Attach to
// hook it into the game, and Meta_Detach on unload.
#include "engine_bot.h"

using namespace hlab;

// Defined in dllapi.cpp.
C_DLLEXPORT int GetEntityAPI2(DLL_FUNCTIONS *pFunctionTable, int *interfaceVersion);

// Must provide at least one of these..
static META_FUNCTIONS gMetaFunctionTable = {
	NULL,                 // pfnGetEntityAPI
	NULL,                 // pfnGetEntityAPI_Post
	GetEntityAPI2,        // pfnGetEntityAPI2
	NULL,                 // pfnGetEntityAPI2_Post
	NULL,                 // pfnGetNewDLLFunctions
	NULL,                 // pfnGetNewDLLFunctions_Post
	NULL,                 // pfnGetEngineFunctions (we don't hook engine funcs)
	NULL,                 // pfnGetEngineFunctions_Post
};

// Description of plugin
plugin_info_t Plugin_info = {
	META_INTERFACE_VERSION, // ifvers
	"HL Advanced Bots (HLAB)", // name
	"1.0.0",                  // version
	"2026-12-23",             // date
	"Monsef64",               // author
	"https://github.com/monsef64/Half-Life-Advanced-Bots", // url
	"HLAB",                   // logtag, all caps please
	PT_ANYTIME,               // loadable
	PT_ANYPAUSE,              // unloadable
};

// Global vars from metamod:
meta_globals_t *gpMetaGlobals;
gamedll_funcs_t *gpGamedllFuncs;
mutil_funcs_t *gpMetaUtilFuncs;

// Optional; nothing needed at this stage.
C_DLLEXPORT void Meta_Init(void) {}

// Metamod requesting info about this plugin.
C_DLLEXPORT int Meta_Query(const char * /*ifvers*/, plugin_info_t **pPlugInfo,
	mutil_funcs_t *pMetaUtilFuncs)
{
	*pPlugInfo = &Plugin_info;
	gpMetaUtilFuncs = pMetaUtilFuncs;
	return TRUE;
}

// Metamod attaching plugin to the server.
C_DLLEXPORT int Meta_Attach(PLUG_LOADTIME /*now*/,
	META_FUNCTIONS *pFunctionTable, meta_globals_t *pMGlobals,
	gamedll_funcs_t *pGamedllFuncs)
{
	if (!pMGlobals) {
		Log("Meta_Attach called with null pMGlobals");
		return FALSE;
	}
	gpMetaGlobals = pMGlobals;
	if (!pFunctionTable) {
		Log("Meta_Attach called with null pFunctionTable");
		return FALSE;
	}
	memcpy(pFunctionTable, &gMetaFunctionTable, sizeof(META_FUNCTIONS));
	gpGamedllFuncs = pGamedllFuncs;
	if (gpGamedllFuncs && MDLL_ClientUserInfoChanged)
		pfnOrigClientUserInfoChanged = MDLL_ClientUserInfoChanged;
	if (gpGamedllFuncs && MDLL_ClientConnect)
		pfnOrigClientConnect = MDLL_ClientConnect;
	if (gpGamedllFuncs && MDLL_ClientPutInServer)
		pfnOrigClientPutInServer = MDLL_ClientPutInServer;
	if (gpGamedllFuncs && MDLL_FUNC->pfnClientKill)
		pfnOrigClientKill = MDLL_FUNC->pfnClientKill;
	if (gpGamedllFuncs && MDLL_FUNC->pfnSpawn)
		pfnOrigSpawn = MDLL_FUNC->pfnSpawn;
	if (gpGamedllFuncs && MDLL_FUNC->pfnKeyValue)
		pfnOrigKeyValue = MDLL_FUNC->pfnKeyValue;
	if (gpGamedllFuncs && MDLL_FUNC->pfnUse)
		pfnOrigUse = MDLL_FUNC->pfnUse;
	OnPluginAttach();
	return TRUE;
}

// Metamod detaching plugin from the server.
C_DLLEXPORT int Meta_Detach(PLUG_LOADTIME /*now*/, PL_UNLOAD_REASON /*reason*/)
{
	OnPluginDetach();
	return TRUE;
}
