// dllapi.cpp - game-DLL hook table (GetEntityAPI2) and hook bodies.
//
// Each hook runs our bot logic, calls the original game function
// through metamod's table, and reports MRES_HANDLED so metamod does
// not call the original a second time.  Only the hooks HLAB needs are
// populated; everything else stays NULL (metamod chains straight to
// the game DLL).
#include "engine_bot.h"

using namespace hlab;

static void mm_GameInit(void)
{
	if (gpGamedllFuncs && MDLL_GameInit) MDLL_GameInit();
	OnGameInit();
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_ClientDisconnect(edict_t *pEntity)
{
	OnClientDisconnect(pEntity);
	if (gpGamedllFuncs && MDLL_ClientDisconnect) MDLL_ClientDisconnect(pEntity);
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_ClientKill(edict_t *pEntity)
{
	OnClientKill(pEntity);
	if (gpGamedllFuncs && MDLL_ClientKill) MDLL_ClientKill(pEntity);
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_ClientPutInServer(edict_t *pEntity)
{
	if (gpGamedllFuncs && MDLL_ClientPutInServer) MDLL_ClientPutInServer(pEntity);
	OnClientPutInServer(pEntity);
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_ClientCommand(edict_t *pEntity)
{
	if (OnClientCommand(pEntity)) {
		SET_META_RESULT(MRES_SUPERCEDE); // consumed by HLAB
		return;
	}
	if (gpGamedllFuncs && MDLL_ClientCommand) MDLL_ClientCommand(pEntity);
	SET_META_RESULT(MRES_HANDLED);
}

static int mm_Spawn(edict_t *pent)
{
	// Precaching is only legal inside spawn functions; the first
	// map-load spawn is our window to precache the gargantua
	// assets (its runtime Spawn would otherwise Host_Error).
	OnEntitySpawnPrecache(pent, "pfnSpawn hook");
	int ret = 0;
	if (gpGamedllFuncs && MDLL_Spawn) ret = MDLL_Spawn(pent);
	SET_META_RESULT(MRES_HANDLED);
	return ret;
}

static void mm_ServerActivate(edict_t *pEdictList, int edictCount, int clientMax)
{
	// Precache gargantua assets before the game sees
	// ServerActivate: still the loading state here, and earlier
	// than any client signon resource list is built.
	OnEntitySpawnPrecache(pEdictList, "ServerActivate (pre-game)");
	if (gpGamedllFuncs && MDLL_ServerActivate)
		MDLL_ServerActivate(pEdictList, edictCount, clientMax);
	OnServerActivate(edictCount, clientMax);
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_ServerDeactivate(void)
{
	OnServerDeactivate();
	if (gpGamedllFuncs && MDLL_ServerDeactivate) MDLL_ServerDeactivate();
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_PlayerPreThink(edict_t *pEntity)
{
	// Flag maintenance only; bot driving happens in StartFrame.
	OnPlayerPreThink(pEntity);
	if (gpGamedllFuncs && MDLL_PlayerPreThink) MDLL_PlayerPreThink(pEntity);
	SET_META_RESULT(MRES_HANDLED);
}

static void mm_StartFrame(void)
{
	OnStartFrame();
	if (gpGamedllFuncs && MDLL_StartFrame) MDLL_StartFrame();
	SET_META_RESULT(MRES_HANDLED);
}

static DLL_FUNCTIONS gFunctionTable =
{
	mm_GameInit,            // pfnGameInit
	mm_Spawn,               // pfnSpawn
	NULL,                   // pfnThink
	NULL,                   // pfnUse
	NULL,                   // pfnTouch
	NULL,                   // pfnBlocked
	NULL,                   // pfnKeyValue
	NULL,                   // pfnSave
	NULL,                   // pfnRestore
	NULL,                   // pfnSetAbsBox
	NULL,                   // pfnSaveWriteFields
	NULL,                   // pfnSaveReadFields
	NULL,                   // pfnSaveGlobalState
	NULL,                   // pfnRestoreGlobalState
	NULL,                   // pfnResetGlobalState
	NULL,                   // pfnClientConnect
	mm_ClientDisconnect,    // pfnClientDisconnect
	mm_ClientKill,          // pfnClientKill
	mm_ClientPutInServer,   // pfnClientPutInServer
	mm_ClientCommand,       // pfnClientCommand
	NULL,                   // pfnClientUserInfoChanged
	mm_ServerActivate,      // pfnServerActivate
	mm_ServerDeactivate,    // pfnServerDeactivate
	mm_PlayerPreThink,      // pfnPlayerPreThink
	NULL,                   // pfnPlayerPostThink
	mm_StartFrame,          // pfnStartFrame
	NULL,                   // pfnParmsNewLevel
	NULL,                   // pfnParmsChangeLevel
	NULL,                   // pfnGetGameDescription
	NULL,                   // pfnPlayerCustomization
	NULL,                   // pfnSpectatorConnect
	NULL,                   // pfnSpectatorDisconnect
	NULL,                   // pfnSpectatorThink
	NULL,                   // pfnSys_Error
	NULL,                   // pfnPM_Move
	NULL,                   // pfnPM_Init
	NULL,                   // pfnPM_FindTextureType
	NULL,                   // pfnSetupVisibility
	NULL,                   // pfnUpdateClientData
	NULL,                   // pfnAddToFullPack
	NULL,                   // pfnCreateBaseline
	NULL,                   // pfnRegisterEncoders
	NULL,                   // pfnGetWeaponData
	NULL,                   // pfnCmdStart
	NULL,                   // pfnCmdEnd
	NULL,                   // pfnConnectionlessPacket
	NULL,                   // pfnGetHullBounds
	NULL,                   // pfnCreateInstancedBaselines
	NULL,                   // pfnInconsistentFile
	NULL,                   // pfnAllowLagCompensation
};

C_DLLEXPORT int GetEntityAPI2(DLL_FUNCTIONS *pFunctionTable, int *interfaceVersion)
{
	if (!pFunctionTable) {
		Log("GetEntityAPI2 called with null pFunctionTable");
		return FALSE;
	} else if (*interfaceVersion != INTERFACE_VERSION) {
		Log("GetEntityAPI2 version mismatch; requested=%d ours=%d",
			*interfaceVersion, INTERFACE_VERSION);
		*interfaceVersion = INTERFACE_VERSION;
		return FALSE;
	}
	memcpy(pFunctionTable, &gFunctionTable, sizeof(DLL_FUNCTIONS));
	return TRUE;
}
