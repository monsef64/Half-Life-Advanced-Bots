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

// Original game-DLL ClientConnect / ClientPutInServer, same deal.
// Spawn sequence for a fake client (PODBot-style): after
// CreateFakeClient, the plugin must call these itself - the engine
// does not run them for fake clients.  May be NULL.
extern qboolean (*pfnOrigClientConnect)(edict_t *ent, const char *name,
	const char *address, char rejectReason[128]);
extern void (*pfnOrigClientPutInServer)(edict_t *ent);

// Original game-DLL dispatch/kill entry points, same deal.  Used to
// spawn the gargantua (monster_gargantua + pfnSpawn), to run its
// keyvalues, to fire env_explosion for crowbar-vs-gargantua damage,
// and to run the game's own death path for lethal crowbar hits.
extern void (*pfnOrigClientKill)(edict_t *ent);
extern int (*pfnOrigSpawn)(edict_t *ent);
extern void (*pfnOrigKeyValue)(edict_t *ent, KeyValueData *pkvd);
extern void (*pfnOrigUse)(edict_t *entUsed, edict_t *entOther);

// Called from the game-DLL pfnSpawn hook (both glues) for every
// entity spawn.  Precaches the gargantua's assets on the first
// map-load spawn, the only window the engine allows precaching in.
void OnEntitySpawnPrecache(edict_t *ent, const char *where);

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
