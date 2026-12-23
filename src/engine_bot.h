// engine_bot.h - boundary between the metamod glue (dllapi.cpp /
// meta_api.cpp) and the HLDS-facing implementation (engine_bot.cpp).
#ifndef HLAB_ENGINE_BOT_H
#define HLAB_ENGINE_BOT_H

#include "meta_abi.h"

namespace hlab {

// Engine/game globals, filled by GiveFnptrsToDll.
extern enginefuncs_t g_engfuncs;
extern globalvars_t *gpGlobals;

// Original game-DLL ClientUserInfoChanged, provided by whichever glue
// is linked in (Metamod: game's own table entry; standalone shim: the
// forwarded original valve DLL entry).  May be NULL (model change is
// then skipped).
extern void (*pfnOrigClientUserInfoChanged)(edict_t *ent, char *infobuffer);

// Entry points called from the metamod glue files.
void OnPluginAttach();
void OnPluginDetach();
void OnGameInit();
void OnServerActivate(int edictCount, int maxClients);
void OnServerDeactivate();
void OnClientPutInServer(edict_t *ent);
void OnClientDisconnect(edict_t *ent);
void OnClientKill(edict_t *ent);
bool OnClientCommand(edict_t *ent); // true = command consumed
void OnPlayerPreThink(edict_t *ent);
void OnStartFrame();

// Console logging: "[HLAB] ..." via the engine alert system.
void Log(const char *fmt, ...);
void LogDebug(const char *fmt, ...);

} // namespace hlab

#endif // HLAB_ENGINE_BOT_H
