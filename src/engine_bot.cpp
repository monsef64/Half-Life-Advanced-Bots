// engine_bot.cpp - HLDS-facing implementation of HLAB.
//
// Responsibilities:
//  * fake-client lifecycle (names, models, tracking, kicking),
//  * cvars + server console commands (the intelligence controls),
//  * the engine tracer used by the nav builder and path smoothing,
//  * per-frame sense snapshots for the brain (players, LOS cache,
//    firing-noise events, pickups, damage attribution),
//  * applying brain commands with RunPlayerMove,
//  * bot quota management and chat flavour.
#include "engine_bot.h"
#include "botbrain.h"
#include "navbuilder.h"

#include <in_buttons.h>
#include <sys/stat.h>
#include <sys/types.h>

namespace hlab {

// Build stamp printed at load so console logs prove which .so is
// actually running (metamod does not reload plugins on map change).
#define HLAB_BUILD_STAMP "2026-12-24i"

namespace {

// ------------------------------------------------------------- utilities
Vec3 ToVec(const vec3_t v) { return Vec3(v[0], v[1], v[2]); }
void ToArr(const Vec3 &v, float out[3]) { out[0] = v.x; out[1] = v.y; out[2] = v.z; }
const char *Sz(int stringIndex)
{
	return g_engfuncs.pfnSzFromIndex ? g_engfuncs.pfnSzFromIndex(stringIndex) : "";
}
edict_t *ClientEnt(int index) { return g_engfuncs.pfnPEntityOfEntIndex(index); }
int EntIndex(edict_t *ent) { return g_engfuncs.pfnIndexOfEdict(ent); }

// HL_WEAPON_* ids from the game DLL (dlls/weapons.h): the bitmask in
// pev->weapons uses these ids, not our internal Wid values.
struct WidBit { int wid; int bit; };
const WidBit kWidBits[] = {
	{ WID_CROWBAR, 1 << 1 }, { WID_GLOCK, 1 << 2 }, { WID_MAGNUM, 1 << 3 },
	{ WID_MP5, 1 << 4 },     { WID_CROSSBOW, 1 << 6 }, { WID_SHOTGUN, 1 << 7 },
	{ WID_RPG, 1 << 8 },     { WID_GAUSS, 1 << 9 },  { WID_EGON, 1 << 10 },
	{ WID_HORNETGUN, 1 << 11 }, { WID_HANDGRENADE, 1 << 12 },
	{ WID_TRIPMINE, 1 << 13 }, { WID_SATCHEL, 1 << 14 },
};

int WeaponsMaskToWidMask(int gameMask)
{
	int mask = 0;
	for (unsigned i = 0; i < sizeof(kWidBits) / sizeof(kWidBits[0]); i++)
		if (gameMask & kWidBits[i].bit)
			mask |= (1 << kWidBits[i].wid);
	return mask;
}

// --------------------------------------------------------------- config
struct Config {
	bool enable;
	int difficulty;
	float skill;
	int quota;
	int minBots;
	int maxBots;
	bool autofill;
	float joinDelay;
	int reserve;
	bool chat;
	int debug;
	bool navAutobuild;
	bool autocfg;
	bool crowbarThrow;
	bool gargantua; // keep a gargantua up (auto-spawn when 1)
	Config()
		: enable(true), difficulty(2), skill(0), quota(-1), minBots(0), maxBots(10),
		  autofill(true), joinDelay(2.5f), reserve(2), chat(true), debug(0),
		  navAutobuild(true), autocfg(true), crowbarThrow(true), gargantua(true) {}
};

struct CvarDef {
	const char *name;
	const char *def;
};
const CvarDef kCvarDefs[] = {
	{ "hlab_enable", "1" },       { "hlab_difficulty", "2" }, { "hlab_skill", "0" },
	{ "hlab_botquota", "-1" },    { "hlab_minbots", "0" },    { "hlab_maxbots", "10" },
	{ "hlab_autofill", "1" },     { "hlab_join_delay", "2.5" }, { "hlab_reserve", "2" },
	{ "hlab_chat", "1" },         { "hlab_debug", "0" },      { "hlab_nav_autobuild", "1" },
	{ "hlab_autocfg", "1" },    { "hlab_crowbar_throw", "1" },
	{ "hlab_gargantua", "1" },
};
const int kCvarCount = (int)(sizeof(kCvarDefs) / sizeof(kCvarDefs[0])) - 1 + 1;
cvar_t g_cvarStorage[20];
char g_cvarStrings[20][24];

struct NameEntry { char name[32]; };
enum ChatCategory { CH_SPAWN = 0, CH_KILL, CH_DEATH, CH_FIRST, CH_GREET, CH_COUNT };
struct ChatEntry {
	int category;
	char text[96];
};

struct PickupEnt {
	edict_t *ent;
	Vec3 pos;
	int kind;
	int wid;
	int ammoPool;
	float value;
	PickupEnt() : ent(NULL), kind(IP_WEAPON), wid(0), ammoPool(-1), value(0) {}
};

struct NoiseEvent {
	Vec3 pos;
	float time;
	float loudness;
	int source;
	NoiseEvent() : time(-1000), loudness(0), source(-1) {}
};

struct BotRecord {
	edict_t *ent;
	int index;
	char name[32];
	Bot *brain;
	float skillOverride;  // -1 = follow server settings
	float appliedSkill;   // last skill pushed into the brain
	float lastHealth;
	bool wasAlive;
	bool putInServer;
	float joinedAt;
	float lastThinkAt;
	float nextPickupCheck;
	float gainedAmmo[AP_COUNT];
	float losNext[64];
	bool losCache[64];
	float lastDamageAt;
	int lastDamager;
	float lastKillSeen;
	float lastChatAt;
	float lastWeaponCmdAt; // stuffcmd throttle (see ApplyCmd)
	int lastWeaponCmdWid;
	float nextCrowbarThrowAt;
	float crowbarThrowUntil; // IN_ATTACK2 hold deadline while tossing
	Vec<char> pickupWasTaken; // per-pickup taken state (ammo credit)
	BotRecord()
		: ent(NULL), index(-1), brain(NULL), skillOverride(-1), appliedSkill(-999.0f),
		  lastHealth(100), wasAlive(false), putInServer(false), joinedAt(0),
		  lastThinkAt(0), nextPickupCheck(0), lastDamageAt(-1000), lastDamager(-1),
		  lastKillSeen(-1000), lastChatAt(-100),
		  lastWeaponCmdAt(-1000.0f), lastWeaponCmdWid(-1),
		  nextCrowbarThrowAt(-1000.0f), crowbarThrowUntil(0.0f)
	{
		name[0] = 0;
		memset(gainedAmmo, 0, sizeof(gainedAmmo));
		memset(losNext, 0, sizeof(losNext));
		memset(losCache, 0, sizeof(losCache));
	}
};

struct EngineTracer;

// Per-bot IBotWorld implementation (defined below EngineTracer).
struct EngineBotWorld : IBotWorld {
	edict_t *self;
	NavGraph *graph;
	EngineTracer *tracer;
	EngineBotWorld(edict_t *s, NavGraph *g, EngineTracer *t) : self(s), graph(g), tracer(t) {}
	bool FindPath(const Vec3 &from, const Vec3 &to, Vec<PathPoint> &out, float now);
	int NearestNode(const Vec3 &pos, float maxDist) const;
	int RandomFarNode(Rng &rng, const Vec3 &from, float minDist) const;
	Vec3 NodePos(int node) const;
	void BlockEdgeNear(const Vec3 &a, const Vec3 &b, float until);
	bool LosClear(const Vec3 &a, const Vec3 &b) const;
};

struct ThrownProp {
	edict_t *ent;
	edict_t *owner;   // who threw it (kill credit)
	bool damaging;    // straight flight + contact damage
	float expiresAt;
	ThrownProp() : ent(NULL), owner(NULL), damaging(false), expiresAt(0) {}
};

struct EngineState {
	bool cvarsRegistered;
	bool cmdsRegistered;
	bool assetsLoaded;
	bool autocfgDone;
	Config cfg;
	char gameDir[256];
	char addonDir[256];
	char mapName[128];
	int edictCount;
	int maxClients;
	NavGraph graph;
	bool navReady;
	bool mapActive;
	float nextJoinAt;
	float nextManagerAt;
	float lastChatAt;
	bool firstBloodDone;
	Rng rng;
	Vec<NameEntry> names;
	Vec<ChatEntry> chatLines;
	Vec<PickupEnt> pickups;
	Vec<NoiseEvent> noises;
	Vec<ThrownProp> thrownProps; // thrown crowbars (damaging or cosmetic)
	bool prevFiring[64];
	bool prevAttack2[64]; // human crowbar-toss edge detection
	float nextPlayerThrowAt[64];
	float mapActivatedAt;
	int rememberedBotCount; // bots present at last deactivation (restart restore)
	edict_t *gargEnt;            // live gargantua, NULL when none
	float nextGargCheckAt;       // spawn/enemy-refresh throttle
	bool bossAssetsPrecached;    // garg assets precached this map
	bool gargQueued;             // spawn requested before precache; retry each map
	float gargSpawnAt;
	int gargRespawns;            // auto-spawns this map (capped: edict pool)
	float gargDiedAt;            // last death time (respawn cooldown)
	edict_t *gargCorpse;         // dead gargantua awaiting edict reap
	float gargCorpseRemoveAt;
	Vec3 gargSpawnPos;           // where the live gargantua was spawned
	float gargBornAt;            // spawn time (settle re-ground check)
	bool gargSettled;            // settle check already done
	EngineState()
		: cvarsRegistered(false), cmdsRegistered(false), assetsLoaded(false),
		  autocfgDone(false), edictCount(0), maxClients(32), navReady(false),
		  mapActive(false), nextJoinAt(0), nextManagerAt(0), lastChatAt(-100),
		  firstBloodDone(false), mapActivatedAt(0), rememberedBotCount(0),
		  gargEnt(NULL), nextGargCheckAt(0.0f), bossAssetsPrecached(false),
		  gargQueued(false), gargSpawnAt(0.0f), gargRespawns(0),
		  gargDiedAt(-1000.0f), gargCorpse(NULL), gargCorpseRemoveAt(0.0f),
		  gargSpawnPos(), gargBornAt(0.0f), gargSettled(true)
	{
		gameDir[0] = 0;
		strncpy(addonDir, "addons/hlab", sizeof(addonDir) - 1);
		addonDir[sizeof(addonDir) - 1] = 0;
		mapName[0] = 0;
		memset(prevFiring, 0, sizeof(prevFiring));
		memset(prevAttack2, 0, sizeof(prevAttack2));
		memset(nextPlayerThrowAt, 0, sizeof(nextPlayerThrowAt));
	}
};

EngineState g_state;
BotRecord *g_bots[64];

float CvarFloat(const char *name, float fallback)
{
	if (!g_engfuncs.pfnCVarGetFloat && !g_engfuncs.pfnCVarGetPointer)
		return fallback;
	if (g_engfuncs.pfnCVarGetPointer) {
		cvar_t *p = g_engfuncs.pfnCVarGetPointer(name);
		if (p) return p->value;
	}
	// Unregistered cvars read back as 0 in GoldSrc; only trust the
	// float getter once registration has happened.
	return g_state.cvarsRegistered ? g_engfuncs.pfnCVarGetFloat(name) : fallback;
}

void ReadCvars()
{
	Config &c = g_state.cfg;
	c.enable = CvarFloat("hlab_enable", 1.0f) != 0.0f;
	c.difficulty = (int)CvarFloat("hlab_difficulty", 2.0f);
	c.skill = CvarFloat("hlab_skill", 0.0f);
	c.quota = (int)CvarFloat("hlab_botquota", -1.0f);
	c.minBots = (int)CvarFloat("hlab_minbots", 0.0f);
	c.maxBots = (int)CvarFloat("hlab_maxbots", 10.0f);
	c.autofill = CvarFloat("hlab_autofill", 1.0f) != 0.0f;
	c.joinDelay = CvarFloat("hlab_join_delay", 2.5f);
	c.reserve = (int)CvarFloat("hlab_reserve", 2.0f);
	c.chat = CvarFloat("hlab_chat", 1.0f) != 0.0f;
	c.debug = (int)CvarFloat("hlab_debug", 0.0f);
	c.navAutobuild = CvarFloat("hlab_nav_autobuild", 1.0f) != 0.0f;
	c.autocfg = CvarFloat("hlab_autocfg", 1.0f) != 0.0f;
	c.crowbarThrow = CvarFloat("hlab_crowbar_throw", 1.0f) != 0.0f;
	c.gargantua = CvarFloat("hlab_gargantua", 1.0f) != 0.0f;
}

float EffectiveSkill()
{
	if (g_state.cfg.skill > 0.01f)
		return Clamp(g_state.cfg.skill, 0.0f, 100.0f);
	return SkillForLevel((float)g_state.cfg.difficulty).skill;
}

// --------------------------------------------------------------- paths
bool FileExistsPath(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	fclose(f);
	return true;
}

void ResolveGameDir()
{
	if (g_state.gameDir[0]) return;
	if (g_engfuncs.pfnGetGameDir) {
		// The vendored SDK header carries the old 1-arg form, but
		// Anniversary-era engines take (char*, int maxlength).
		// Passing both args is safe on x86 cdecl either way: a
		// 1-arg callee ignores the extra stack slot and the caller
		// still cleans up.  (Calling a 2-arg callee with one arg
		// would hand it garbage as the buffer length.)
		typedef void (*PFN_GetGameDir2)(char *, int);
		((PFN_GetGameDir2)g_engfuncs.pfnGetGameDir)(g_state.gameDir, (int)sizeof(g_state.gameDir));
	}
	if (!g_state.gameDir[0])
		strncpy(g_state.gameDir, "valve", sizeof(g_state.gameDir) - 1);
}

void ResolveAddonDir()
{
	char path[512];
	// Standalone mod layout: assets live in the game dir root itself
	// (hlab/names.txt when running -game hlab).
	Format(path, (int)sizeof(path), "%s/names.txt", g_state.gameDir);
	if (FileExistsPath(path)) {
		StrCopy(g_state.addonDir, (int)sizeof(g_state.addonDir), g_state.gameDir);
		return;
	}
	Format(path, (int)sizeof(path), "addons/hlab/names.txt");
	if (FileExistsPath(path)) {
		strncpy(g_state.addonDir, "addons/hlab", sizeof(g_state.addonDir) - 1);
		return;
	}
	Format(path, (int)sizeof(path), "%s/addons/hlab/names.txt", g_state.gameDir);
	if (FileExistsPath(path)) {
		Format(g_state.addonDir, (int)sizeof(g_state.addonDir), "%s/addons/hlab", g_state.gameDir);
		return;
	}
	strncpy(g_state.addonDir, "addons/hlab", sizeof(g_state.addonDir) - 1);
}

void AddonJoin(char *out, int size, const char *rel)
{
	Format(out, size, "%s/%s", g_state.addonDir, rel);
}

bool BspSignature(const char *mapName, unsigned int &outSize, unsigned int &outHash)
{
	char path[512];
	const char *prefixes[4];
	char bufDir[512];
	Format(bufDir, (int)sizeof(bufDir), "%s/maps", g_state.gameDir);
	prefixes[0] = bufDir;
	prefixes[1] = "valve/maps"; // standalone mod: fallback_dir assets
	prefixes[2] = "maps";
	prefixes[3] = g_state.gameDir;
	for (int i = 0; i < 4; i++) {
		Format(path, (int)sizeof(path), "%s/%s.bsp", prefixes[i], mapName);
		FILE *f = fopen(path, "rb");
		if (!f) continue;
		outSize = 0;
		outHash = 2166136261u;
		unsigned char block[65536];
		size_t n;
		while ((n = fread(block, 1, sizeof(block), f)) > 0) {
			outHash = Fnv1a(block, (int)n, outHash);
			outSize += (unsigned int)n;
		}
		fclose(f);
		return outSize > 0;
	}
	outSize = 0;
	outHash = 0;
	return false;
}

// ------------------------------------------------------------ assets
const char *const kBuiltinNames[] = {
	"Gordon", "Barney", "Alyx", "Eli", "Kleiner", "Breen", "Grigori", "Odess",
	"Vortigaunt", "Headcrab", "Zombie", "Soldier", "Mossman", "Otis", "Rosenberg",
	"Walter", "Grunt", "Assassin", "Panthera", "Rogue", "Doc", "Sheckley", "Cross",
	"Gina", "Colette", "Foster", "Simmons", "Striker", "Venom", "Nova", "Pixel",
	"Fragger", "Warden", "Ghost", "Raven", "Havoc", "Viper", "Cobra", "Nomad",
};
const char *const kBuiltinChat[CH_COUNT][8] = {
	{ "hi all", "hey, glhf", "ready to frag", "let's go", "hello everyone", "yo", "time to hunt", "" },
	{ "gotcha", "nice try", "see ya", "boom", "haha got you", "owned", "better luck next time", "" },
	{ "damn", "nice shot", "ow...", "you got me", "ouch", "wtf was that", "unlucky", "" },
	{ "first frag!", "first blood!", "drew first blood", "", "", "", "", "" },
	{ "hey everyone", "hi all, have fun", "hello!", "", "", "", "", "" },
};

void LoadNames()
{
	g_state.names.Free();
	char path[512];
	AddonJoin(path, (int)sizeof(path), "names.txt");
	FILE *f = fopen(path, "rb");
	if (!f) { // standalone layout fallback: <gamedir>/names.txt
		Format(path, (int)sizeof(path), "%s/names.txt", g_state.gameDir);
		f = fopen(path, "rb");
	}
	if (f) {
		char line[128];
		while (fgets(line, (int)sizeof(line), f)) {
			// Trim CR/LF and leading space.
			int len = StrLenN(line, (int)sizeof(line));
			while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' '))
				line[--len] = 0;
			int start = 0;
			while (line[start] == ' ' || line[start] == '\t') start++;
			if (line[start] == '#' || line[start] == 0) continue;
			NameEntry e;
			StrCopy(e.name, (int)sizeof(e.name), line + start);
			if (e.name[0]) g_state.names.Push(e);
		}
		fclose(f);
	}
	if (g_state.names.Empty()) {
		for (unsigned i = 0; i < sizeof(kBuiltinNames) / sizeof(kBuiltinNames[0]); i++) {
			NameEntry e;
			StrCopy(e.name, (int)sizeof(e.name), kBuiltinNames[i]);
			g_state.names.Push(e);
		}
	}
}

int ChatCategoryFromName(const char *s)
{
	if (StrEqualCI(s, "spawn")) return CH_SPAWN;
	if (StrEqualCI(s, "kill")) return CH_KILL;
	if (StrEqualCI(s, "death")) return CH_DEATH;
	if (StrEqualCI(s, "first")) return CH_FIRST;
	if (StrEqualCI(s, "greet")) return CH_GREET;
	return -1;
}

void LoadChatBanks()
{
	g_state.chatLines.Free();
	char path[512];
	AddonJoin(path, (int)sizeof(path), "chat.txt");
	FILE *f = fopen(path, "rb");
	if (!f) { // standalone layout fallback: <gamedir>/chat.txt
		Format(path, (int)sizeof(path), "%s/chat.txt", g_state.gameDir);
		f = fopen(path, "rb");
	}
	if (f) {
		char line[256];
		while (fgets(line, (int)sizeof(line), f)) {
			int len = StrLenN(line, (int)sizeof(line));
			while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
				line[--len] = 0;
			if (line[0] == '#' || line[0] == 0) continue;
			char *bar = strchr(line, '|');
			if (!bar) continue;
			*bar = 0;
			int cat = ChatCategoryFromName(line);
			if (cat < 0) continue;
			ChatEntry e;
			e.category = cat;
			StrCopy(e.text, (int)sizeof(e.text), bar + 1);
			if (e.text[0]) g_state.chatLines.Push(e);
		}
		fclose(f);
	}
}

const char *PickChatLine(int category, Rng &rng)
{
	int count = 0;
	for (int i = 0; i < g_state.chatLines.Size(); i++)
		if (g_state.chatLines[i].category == category) count++;
	if (count > 0) {
		int want = rng.RangeInt(0, count - 1);
		for (int i = 0; i < g_state.chatLines.Size(); i++) {
			if (g_state.chatLines[i].category != category) continue;
			if (want-- == 0) return g_state.chatLines[i].text;
		}
	}
	int builtin = 0;
	while (builtin < 8 && kBuiltinChat[category][builtin][0]) builtin++;
	if (builtin == 0) return NULL;
	return kBuiltinChat[category][rng.RangeInt(0, builtin - 1)];
}

// ------------------------------------------------------------- tracer
// Engine-backed INavTracer.  Coordinates are player-origin space
// (pev->origin, i.e. 36u above the floor surface when standing), the
// same space the brain's BotSense::pos uses.  Hull 1 is the engine's
// human hull; traces ignore monsters so players never block probing.
struct EngineTracer : INavTracer {
	int PointContentsAt(float x, float y, float z) const
	{
		float p[3] = { x, y, z };
		return g_engfuncs.pfnPointContents(p);
	}
	bool PointSolid(float x, float y, float z) const
	{
		return PointContentsAt(x, y, z) == CONTENTS_SOLID;
	}

	bool ProbeFloor(float x, float y, float zTop, float zBottom,
		float &outFloorZ, float &outNormalZ, int &outContents) const
	{
		// Feet-level point trace (hull 0) avoids start-solid issues
		// when probing below an upper floor slab: if the start point
		// is inside brush we step down until open air, then trace.
		float topFeet = zTop - 36.0f;
		float botFeet = zBottom - 36.0f;
		float a[3] = { x, y, topFeet };
		float b[3] = { x, y, botFeet };
		TraceResult tr;
		memset(&tr, 0, sizeof(tr));
		g_engfuncs.pfnTraceLine(a, b, TRUE, NULL, &tr);
		if (tr.fStartSolid) {
			float z = topFeet;
			bool escaped = false;
			while (z > botFeet) {
				z -= 6.0f;
				if (PointContentsAt(x, y, z) != CONTENTS_SOLID) {
					a[2] = z;
					memset(&tr, 0, sizeof(tr));
					g_engfuncs.pfnTraceLine(a, b, TRUE, NULL, &tr);
					escaped = !tr.fStartSolid;
					break;
				}
			}
			if (!escaped) return false;
		}
		if (tr.flFraction >= 1.0f) return false;
		float surfaceZ = tr.vecEndPos[2];
		outFloorZ = surfaceZ + 36.0f; // origin-space floor
		outNormalZ = tr.vecPlaneNormal[2];
		outContents = PointContentsAt(x, y, surfaceZ - 2.0f);
		return true;
	}

	bool HullFitsStanding(const Vec3 &pos) const
	{
		return HullFits(pos, 30.0f);
	}
	bool HullFitsCrouching(const Vec3 &pos) const
	{
		return HullFits(pos, 13.0f);
	}
	bool HullFits(const Vec3 &pos, float halfHeight) const
	{
		const float heights[3] = { -halfHeight, 0.0f, halfHeight };
		for (int h = 0; h < 3; h++) {
			float z = pos.z + heights[h];
			if (PointSolid(pos.x, pos.y, z)) return false;
			if (PointSolid(pos.x - 13.0f, pos.y - 13.0f, z)) return false;
			if (PointSolid(pos.x + 13.0f, pos.y - 13.0f, z)) return false;
			if (PointSolid(pos.x - 13.0f, pos.y + 13.0f, z)) return false;
			if (PointSolid(pos.x + 13.0f, pos.y + 13.0f, z)) return false;
		}
		return true;
	}

	bool SegmentWalkable(const Vec3 &a, const Vec3 &b) const
	{
		float dist = Distance2D(a, b);
		int steps = (int)ceilf(dist / 24.0f);
		if (steps < 1) steps = 1;
		float prevFloor = a.z;
		bool first = true;
		for (int i = 1; i <= steps; i++) {
			float t = (float)i / (float)steps;
			Vec3 expected = LerpVec(a, b, t);
			float floorZ = 0, normalZ = 0;
			int contents = 0;
			if (!ProbeFloor(expected.x, expected.y, expected.z + 60.0f, expected.z - 90.0f,
					floorZ, normalZ, contents))
				return false;
			if (fabsf(floorZ - expected.z) > 36.0f) return false;
			if (!first && fabsf(floorZ - prevFloor) > 42.0f) return false;
			Vec3 at(expected.x, expected.y, floorZ);
			if (!HullFitsStanding(at) && !HullFitsCrouching(at)) return false;
			prevFloor = floorZ;
			first = false;
		}
		return true;
	}

	bool SegmentJumpable(const Vec3 &a, const Vec3 &b) const
	{
		float dist = Distance2D(a, b);
		int steps = (int)ceilf(dist / 20.0f);
		if (steps < 2) steps = 2;
		const float kJumpRise = 42.0f; // HL jump apex above take-off (origin space)
		for (int i = 1; i < steps; i++) {
			float t = (float)i / (float)steps;
			float x = Lerp(a.x, b.x, t);
			float y = Lerp(a.y, b.y, t);
			float z = Lerp(a.z, b.z, t) + 4.0f * t * (1.0f - t) * kJumpRise;
			if (PointSolid(x, y, z)) return false;
			if (PointSolid(x, y, z + 30.0f)) return false;
			if (PointSolid(x, y, z - 32.0f)) return false;
		}
		return true;
	}

	bool SegmentFallClear(const Vec3 &a, const Vec3 &b) const
	{
		float s[3] = { a.x, a.y, a.z + 20.0f };
		float e[3] = { b.x, b.y, b.z + 20.0f };
		TraceResult tr;
		memset(&tr, 0, sizeof(tr));
		g_engfuncs.pfnTraceHull(s, e, TRUE, 1, NULL, &tr);
		return tr.flFraction >= 0.999f;
	}

	// Same-level segment blocked only by a door/gate panel.
	// Floors at the quarter points must line up with the segment
	// height (the midpoint sits inside the shut door brush, so
	// it is not probed).
	bool SegmentDoorway(const Vec3 &a, const Vec3 &b, Vec3 &outDoorPos) const
	{
		if (!g_engfuncs.pfnTraceHull) return false;
		float s[3] = { a.x, a.y, a.z + 10.0f };
		float e[3] = { b.x, b.y, b.z + 10.0f };
		TraceResult tr;
		memset(&tr, 0, sizeof(tr));
		g_engfuncs.pfnTraceHull(s, e, TRUE, 1, NULL, &tr);
		if (tr.flFraction >= 0.999f) return false; // clear: walkable's job
		edict_t *hit = tr.pHit;
		if (!hit || hit->free) return false;
		const char *cn = Sz(hit->v.classname);
		if (!StrContainsCI(cn, "door") && !StrContainsCI(cn, "gate"))
			return false;
		const float qs[2] = { 0.25f, 0.75f };
		for (int i = 0; i < 2; i++) {
			float t = qs[i];
			float x = a.x + (b.x - a.x) * t;
			float y = a.y + (b.y - a.y) * t;
			float ze = a.z + (b.z - a.z) * t;
			float fz = 0, nz = 0;
			int contents = 0;
			if (!ProbeFloor(x, y, ze + 60.0f, ze - 90.0f, fz, nz, contents))
				return false;
			if (fabsf(fz - ze) > 40.0f) return false;
		}
		outDoorPos = ToVec(tr.vecEndPos);
		return true;
	}

	bool PointInWater(const Vec3 &pos) const
	{
		return PointContentsAt(pos.x, pos.y, pos.z) == CONTENTS_WATER;
	}
};

EngineTracer g_tracer;

bool WalkSegmentCallback(void *ctx, const Vec3 &a, const Vec3 &b)
{
	return ((EngineTracer *)ctx)->SegmentWalkable(a, b);
}

bool EngineBotWorld::FindPath(const Vec3 &from, const Vec3 &to, Vec<PathPoint> &out, float now)
{
	out.Clear();
	if (!graph || graph->Empty()) return false;
	PathOptions opt;
	if (!graph->FindPathBetween(from, to, out, opt, now, 400.0f))
		return false;
	graph->SmoothPath(out, WalkSegmentCallback, tracer);
	return out.Size() >= 1;
}

int EngineBotWorld::NearestNode(const Vec3 &pos, float maxDist) const
{
	return graph ? graph->NearestNode(pos, maxDist) : -1;
}

int EngineBotWorld::RandomFarNode(Rng &rng, const Vec3 &from, float minDist) const
{
	return graph ? graph->RandomFarNode(rng, from, minDist) : -1;
}

Vec3 EngineBotWorld::NodePos(int node) const
{
	return (graph && node >= 0 && node < graph->NodeCount()) ? graph->Node(node).pos : Vec3(0, 0, 0);
}

void EngineBotWorld::BlockEdgeNear(const Vec3 &a, const Vec3 &b, float until)
{
	if (!graph) return;
	int na = graph->NearestNode(a, 220.0f);
	int nb = graph->NearestNode(b, 220.0f);
	if (na >= 0 && nb >= 0 && na != nb)
		graph->BlockEdge(na, nb, until);
}

bool EngineBotWorld::LosClear(const Vec3 &a, const Vec3 &b) const
{
	float s[3], e[3];
	ToArr(a, s);
	ToArr(b, e);
	TraceResult tr;
	memset(&tr, 0, sizeof(tr));
	g_engfuncs.pfnTraceLine(s, e, TRUE, self, &tr);
	return tr.flFraction >= 0.99f;
}

// ---------------------------------------------------------- client util
bool GlobalIsClient(edict_t *ent, int index)
{
	if (!ent || ent->free) return false;
	if (index < 1 || index > g_state.maxClients) return false;
	const char *cn = Sz(ent->v.classname);
	return StrEqual(cn, "player");
}

bool ClientAlive(entvars_t *pev)
{
	return pev->health > 0 && pev->deadflag == 0 && !(pev->flags & FL_SPECTATOR);
}

Vec3 EyePosOf(edict_t *ent)
{
	Vec3 origin = ToVec(ent->v.origin);
	Vec3 ofs = ToVec(ent->v.view_ofs);
	if (ofs.x == 0 && ofs.y == 0 && ofs.z == 0) ofs.z = 17.0f;
	return origin + ofs;
}

void ClientName(edict_t *ent, char *buf, int size)
{
	buf[0] = 0;
	if (!ent || !g_engfuncs.pfnGetInfoKeyBuffer) return;
	char *info = g_engfuncs.pfnGetInfoKeyBuffer(ent);
	const char *name = g_engfuncs.pfnInfoKeyValue(info, "name");
	StrCopy(buf, size, name ? name : "");
}

void CopyNameFromClient(BotRecord &rec)
{
	char buf[64];
	ClientName(rec.ent, buf, (int)sizeof(buf));
	if (buf[0])
		StrCopy(rec.name, (int)sizeof(rec.name), buf);
}

int CurrentMaxClients()
{
	if (gpGlobals && gpGlobals->maxClients > 0) return gpGlobals->maxClients;
	return g_state.maxClients > 0 ? g_state.maxClients : 32;
}

// A slot counts as occupied from the moment a client (human or fake)
// starts connecting, not only once its classname becomes "player".
// Counting only spawned players undercounts connecting clients and
// lets the manager overfill the server (bots "joining" when full).
bool SlotOccupied(edict_t *ent, int index)
{
	if (!ent || ent->free) return false;
	if (index < 1 || index > CurrentMaxClients()) return false;
	const char *cn = Sz(ent->v.classname);
	if (StrEqual(cn, "player")) return true;
	const char *nn = Sz(ent->v.netname);
	return nn && nn[0];
}

int CountClients(bool bots)
{
	int n = 0;
	for (int i = 1; i <= CurrentMaxClients() && i < 64; i++) {
		edict_t *e = ClientEnt(i);
		if (!SlotOccupied(e, i)) continue;
		bool isBot = g_bots[i] != NULL;
		if (isBot == bots) n++;
	}
	return n;
}

BotRecord *FindRecordByArg(const char *arg)
{
	if (!arg || !*arg) return NULL;
	int numeric = atoi(arg);
	if (numeric >= 1 && numeric < 64 && g_bots[numeric]) return g_bots[numeric];
	// Exact index form "5" handled above; otherwise match by name.
	for (int i = 1; i < 64; i++)
		if (g_bots[i] && StrEqualCI(g_bots[i]->name, arg)) return g_bots[i];
	return NULL;
}

// Resolve any player (human or bot) by slot number, exact name, or a
// unique case-insensitive substring of the name (for get_pos).
// *outIndex receives the slot, 0 = not found, negative = -count when
// the substring matches several players (ambiguous).
edict_t *FindPlayerByArg(const char *arg, int *outIndex)
{
	if (outIndex) *outIndex = 0;
	if (!arg || !*arg) return NULL;
	int numeric = atoi(arg);
	if (numeric >= 1 && numeric < 64) {
		edict_t *e = ClientEnt(numeric);
		if (!SlotOccupied(e, numeric)) return NULL; // empty slot
		if (outIndex) *outIndex = numeric;
		return e;
	}
	edict_t *partial = NULL;
	int partialIndex = 0, partialCount = 0;
	for (int i = 1; i <= CurrentMaxClients() && i < 64; i++) {
		edict_t *e = ClientEnt(i);
		if (!SlotOccupied(e, i)) continue;
		char name[64];
		ClientName(e, name, (int)sizeof(name));
		if (!name[0]) StrCopy(name, (int)sizeof(name), Sz(e->v.netname));
		if (!name[0] && g_bots[i])
			StrCopy(name, (int)sizeof(name), g_bots[i]->name);
		if (!name[0]) continue;
		if (StrEqualCI(name, arg)) {
			if (outIndex) *outIndex = i;
			return e;
		}
		if (StrContainsCI(name, arg)) {
			partial = e;
			partialIndex = i;
			partialCount++;
		}
	}
	if (partialCount == 1) {
		if (outIndex) *outIndex = partialIndex;
		return partial;
	}
	if (partialCount > 1 && outIndex) *outIndex = -partialCount;
	return NULL;
}

const char *PlayerStateName(edict_t *ent, int index)
{
	if (!GlobalIsClient(ent, index)) return "connecting";
	if ((ent->v.flags & FL_SPECTATOR) != 0) return "spectator";
	return ClientAlive(&ent->v) ? "alive" : "dead";
}

// One-line position report for get_pos: name, slot, kind, state,
// origin, view angles, health/armor.
void FormatPlayerPos(edict_t *ent, int index, char *buf, int bufSize)
{
	char name[64];
	ClientName(ent, name, (int)sizeof(name));
	if (!name[0]) StrCopy(name, (int)sizeof(name), Sz(ent->v.netname));
	if (!name[0] && index >= 1 && index < 64 && g_bots[index])
		StrCopy(name, (int)sizeof(name), g_bots[index]->name);
	if (!name[0]) StrCopy(name, (int)sizeof(name), "(unknown)");
	Format(buf, bufSize,
		"\"%s\" slot %d [%s, %s] origin (%.1f, %.1f, %.1f) angles (%.1f, %.1f, %.1f) health %.0f armor %.0f",
		name, index, (index >= 1 && index < 64 && g_bots[index]) ? "bot" : "player",
		PlayerStateName(ent, index),
		ent->v.origin[0], ent->v.origin[1], ent->v.origin[2],
		ent->v.v_angle[0], ent->v.v_angle[1], ent->v.v_angle[2],
		ent->v.health, ent->v.armorvalue);
}

// --------------------------------------------------------------- chat
void MaybeSay(BotRecord &rec, int category, float chance)
{
	if (!g_state.cfg.chat || !rec.ent) return;
	float now = gpGlobals->time;
	if (now - g_state.lastChatAt < 1.4f) return;
	if (now - rec.lastChatAt < 7.0f) return;
	if (!g_state.rng.Chance(chance)) return;
	const char *line = PickChatLine(category, g_state.rng);
	if (!line || !*line) return;
	char clean[96];
	StrCopy(clean, (int)sizeof(clean), line);
	for (int i = 0; clean[i]; i++)
		if (clean[i] == '"' || clean[i] == '\n') clean[i] = '\'';
	g_engfuncs.pfnClientCommand(rec.ent, "say \"%s\"\n", clean);
	g_state.lastChatAt = now;
	rec.lastChatAt = now;
}

// ----------------------------------------------------------- lifecycle
void CleanupRecord(int index)
{
	if (index < 0 || index >= 64) return;
	BotRecord *rec = g_bots[index];
	if (rec) {
		delete rec->brain;
		delete rec;
		g_bots[index] = NULL;
	}
}

void KickRecord(BotRecord *rec)
{
	if (!rec) return;
	// Strip quotes so the quoted kick command cannot break
	// (names come from names.txt / engine-assigned text).
	char safe[64];
	StrCopy(safe, (int)sizeof(safe), rec->name);
	for (int i = 0; safe[i]; i++)
		if (safe[i] == '"') safe[i] = '\'';
	char buf[160];
	Format(buf, (int)sizeof(buf), "kick \"%s\"\n", safe);
	g_engfuncs.pfnServerCommand(buf);
}

bool PickUnusedName(char *out, int size)
{
	int pool = g_state.names.Size();
	if (pool == 0) {
		Format(out, size, "Bot_%d", g_state.rng.RangeInt(100, 999));
		return true;
	}
	int start = g_state.rng.RangeInt(0, pool - 1);
	for (int tries = 0; tries < pool; tries++) {
		const char *cand = g_state.names[(start + tries) % pool].name;
		bool used = false;
		for (int i = 1; i <= g_state.maxClients && i < 64 && !used; i++) {
			edict_t *e = ClientEnt(i);
			if (!SlotOccupied(e, i)) continue;
			char existing[64];
			ClientName(e, existing, (int)sizeof(existing));
			if (StrEqualCI(existing, cand)) used = true;
		}
		if (!used) {
			StrCopy(out, size, cand);
			return true;
		}
	}
	Format(out, size, "Bot_%d", g_state.rng.RangeInt(100, 999));
	return true;
}

// Stock HL player spawn resets pev->flags to FL_CLIENT, erasing the
// FL_FAKECLIENT bit the engine set for CreateFakeClient's slot.
// Restore it (after PutInServer, and every frame thereafter) so the
// engine never tries to send network messages to a fake client.
void MarkBotFlags(edict_t *ent)
{
	if (ent && !ent->free)
		ent->v.flags |= FL_CLIENT | FL_FAKECLIENT;
}

bool ApplyBotModel(BotRecord &rec);

bool AddBot(float skillOverride)
{
	if (!g_engfuncs.pfnCreateFakeClient) {
		Log("CreateFakeClient is not available in this engine build.");
		return false;
	}
	int cap = CurrentMaxClients();
	int present = CountClients(false) + CountClients(true);
	if (present >= cap) {
		LogDebug("AddBot: server is full (%d/%d).", present, cap);
		return false;
	}
	char name[32];
	PickUnusedName(name, (int)sizeof(name));
	edict_t *ent = g_engfuncs.pfnCreateFakeClient(name);
	if (!ent) {
		LogDebug("CreateFakeClient(\"%s\") failed (no free slot?).", name);
		return false;
	}
	int index = EntIndex(ent);
	if (index < 1 || index >= 64) return false;
	CleanupRecord(index); // stale record for a recycled slot, if any
	BotRecord *rec = new BotRecord();
	rec->ent = ent;
	rec->index = index;
	StrCopy(rec->name, (int)sizeof(rec->name), name);
	rec->skillOverride = skillOverride;
	rec->joinedAt = gpGlobals ? gpGlobals->time : 0;
	rec->brain = new Bot();
	float skill = skillOverride >= 0.0f ? skillOverride : EffectiveSkill();
	rec->brain->Init(index, name, skill, g_state.rng);
	rec->appliedSkill = skill;
	g_bots[index] = rec;
	MarkBotFlags(ent);
	// Complete the fake-client handshake right away (name/model +
	// game ClientConnect/ClientPutInServer - see ApplyBotModel).
	// Without it no player entity is ever created for the slot:
	// the bot sits in "connecting" limbo, never spawns, and never
	// appears on the map.
	if (!ApplyBotModel(*rec)) {
		KickRecord(rec);
		CleanupRecord(index);
		return false;
	}
	Log("bot \"%s\" (slot %d) joining, skill %.0f%s", name, index, skill,
		skillOverride >= 0.0f ? " [override]" : "");
	return true;
}

bool ApplyBotModel(BotRecord &rec)
{
	static const char *const kModels[] = { "gordon", "barney", "scientist", "hgrunt", "zombie" };
	char valid[5][24];
	int validCount = 0;
	for (unsigned i = 0; i < sizeof(kModels) / sizeof(kModels[0]); i++) {
		char path[512];
		Format(path, (int)sizeof(path), "%s/models/player/%s/%s.mdl", g_state.gameDir, kModels[i], kModels[i]);
		if (!FileExistsPath(path))
			Format(path, (int)sizeof(path), "models/player/%s/%s.mdl", kModels[i], kModels[i]);
		if (FileExistsPath(path)) {
			StrCopy(valid[validCount], (int)sizeof(valid[validCount]), kModels[i]);
			validCount++;
		}
	}
	char *info = g_engfuncs.pfnGetInfoKeyBuffer(rec.ent);
	if (!info) return false;
	g_engfuncs.pfnSetClientKeyValue(rec.index, info, "name", rec.name);
	if (validCount > 0) {
		const char *model = valid[g_state.rng.RangeInt(0, validCount - 1)];
		g_engfuncs.pfnSetClientKeyValue(rec.index, info, "model", (char *)model);
	}
	g_engfuncs.pfnSetClientKeyValue(rec.index, info, "topcolor", (char *)"100");
	g_engfuncs.pfnSetClientKeyValue(rec.index, info, "bottomcolor", (char *)"50");
	if (pfnOrigClientUserInfoChanged)
		pfnOrigClientUserInfoChanged(rec.ent, info);
	MarkBotFlags(rec.ent);
	if (rec.putInServer) return true;

	// Finish connecting the fake client the way PODBot does: call
	// the game DLL's ClientConnect and ClientPutInServer ourselves.
	// CreateFakeClient only reserves the slot; the engine does not
	// run the connect/put-in-server handshake for fake clients, and
	// ClientUserInfoChanged alone never creates the player entity -
	// the bot would never spawn or appear on the map.
	if (pfnOrigClientConnect) {
		const char *connectName = Sz(rec.ent->v.netname);
		if (!connectName || !connectName[0]) connectName = rec.name;
		char reject[128];
		reject[0] = 0;
		if (!pfnOrigClientConnect(rec.ent, connectName, "127.0.0.1", reject)) {
			Log("bot \"%s\" refused by the game (slot %d): %s", rec.name,
				rec.index, reject[0] ? reject : "no reason given");
			return false;
		}
	}
	if (pfnOrigClientPutInServer) {
		pfnOrigClientPutInServer(rec.ent);
		rec.putInServer = true;
		rec.joinedAt = gpGlobals ? gpGlobals->time : 0;
		// Player spawn inside PutInServer clears FL_FAKECLIENT;
		// put it back before the engine's next frame.
		MarkBotFlags(rec.ent);
	} else {
		LogDebug("no original ClientPutInServer available; bot \"%s\" may not spawn", rec.name);
	}
	return true;
}

// ------------------------------------------------------------ nav load
void AfterNavReady()
{
	// Pickup entities are (re)collected in BuildCurrentMapNav.
}

struct ScannedEnt {
	edict_t *ent;
	WorldEntInfo info;
};

void CollectPickupEnts();

void BuildCurrentMapNav(bool forceRebuild)
{
	g_state.navReady = false;
	const char *mapName = Sz(gpGlobals->mapname);
	StrCopy(g_state.mapName, (int)sizeof(g_state.mapName), mapName);

	unsigned int bspSize = 0, bspHash = 0;
	bool haveSig = BspSignature(mapName, bspSize, bspHash);
	if (!haveSig)
		Log("warning: could not read maps/%s.bsp for a nav signature; nav cache will be rebuilt every map.", mapName);

	char navPath[512];
	{
		char rel[256];
		Format(rel, (int)sizeof(rel), "nav/%s.nav", mapName);
		AddonJoin(navPath, (int)sizeof(navPath), rel);
	}

	if (!forceRebuild && haveSig && g_state.graph.Load(navPath, mapName, bspSize, bspHash)) {
		g_state.navReady = true;
		Log("navgraph loaded for %s: %d nodes, %d edges, %d interest points.",
			mapName, g_state.graph.NodeCount(), g_state.graph.TotalEdgeCount(),
			(int)g_state.graph.Interest().Size());
	} else if (g_state.cfg.navAutobuild || forceRebuild) {
		// Scan the live map entities.
		Vec<ScannedEnt> scanned;
		Vec3 boundsMins(1e9f, 1e9f, 1e9f), boundsMaxs(-1e9f, -1e9f, -1e9f);
		bool haveWorldspawn = false;
		for (int i = 1; i < g_state.edictCount; i++) {
			edict_t *e = ClientEnt(i);
			if (!e || e->free) continue;
			const char *cn = Sz(e->v.classname);
			if (!cn || !*cn || StrEqual(cn, "player")) continue;
			ScannedEnt se;
			se.ent = e;
			StrCopy(se.info.classname, (int)sizeof(se.info.classname), cn);
			se.info.origin = ToVec(e->v.origin);
			Vec3 mins = ToVec(e->v.mins), maxs = ToVec(e->v.maxs);
			se.info.mins = se.info.origin + mins;
			se.info.maxs = se.info.origin + maxs;
			scanned.Push(se);
			if (StrEqual(cn, "worldspawn")) {
				haveWorldspawn = true;
				boundsMins = se.info.mins;
				boundsMaxs = se.info.maxs;
			}
		}
		if (!haveWorldspawn) {
			for (int i = 0; i < scanned.Size(); i++) {
				const Vec3 &o = scanned[i].info.origin;
				if (o.x < boundsMins.x) boundsMins.x = o.x;
				if (o.y < boundsMins.y) boundsMins.y = o.y;
				if (o.z < boundsMins.z) boundsMins.z = o.z;
				if (o.x > boundsMaxs.x) boundsMaxs.x = o.x;
				if (o.y > boundsMaxs.y) boundsMaxs.y = o.y;
				if (o.z > boundsMaxs.z) boundsMaxs.z = o.z;
			}
			boundsMins -= Vec3(512, 512, 256);
			boundsMaxs += Vec3(512, 512, 512);
		}
		// Builder works in player-origin space; shift bounds down by
		// the half-height so floors near the map floor are probed.
		Vec3 buildMins(boundsMins.x - 128.0f, boundsMins.y - 128.0f, boundsMins.z - 400.0f);
		Vec3 buildMaxs(boundsMaxs.x + 128.0f, boundsMaxs.y + 128.0f, boundsMaxs.z + 400.0f);

		Vec<WorldEntInfo> worldEnts;
		for (int i = 0; i < scanned.Size(); i++)
			worldEnts.Push(scanned[i].info);

		Log("building navgraph for %s (one-time; cached afterwards)...", mapName);
		NavBuildParams params;
		NavBuildStats stats;
		bool ok = BuildNavGraph(g_tracer, worldEnts.Data(), worldEnts.Size(),
			buildMins, buildMaxs, g_state.graph, params, stats);
		g_state.graph.SetMapSignature(mapName, bspSize, bspHash);
		if (ok) {
			g_state.navReady = true;
			Log("navgraph built: %d nodes (%d pruned as unreachable), %d walk / %d jump / %d fall / %d ladder edges, %d interest points, %d probes.",
				stats.nodesKept, stats.pruned, stats.edgesWalk, stats.edgesJump,
				stats.edgesFall, stats.edgesLadder, stats.interestPoints, stats.probes);
			// Ensure the cache directory exists, then save.
			char navDir[512];
			AddonJoin(navDir, (int)sizeof(navDir), "nav");
			mkdir(navDir, 0777);
			if (g_state.graph.Save(navPath)) {
				LogDebug("navgraph cached to %s", navPath);
			} else {
				Log("warning: could not write nav cache %s (check folder permissions).", navPath);
			}
		} else {
			Log("error: navgraph build for %s produced no nodes (bounds %.0f..%.0f). Bots will steer directly without pathfinding.",
				mapName, buildMins.z, buildMaxs.z);
		}

	} else if (!g_state.graph.Load(navPath, mapName, bspSize, bspHash)) {
		Log("navgraph for %s not built (hlab_nav_autobuild 0). Run: hlab_nav_rebuild", mapName);
	} else {
		g_state.navReady = true;
	}
	// Collect live pickup entities (with edict pointers) for the sense
	// builder on *every* path (cache hit included): taken-state
	// detection needs the real ents.
	CollectPickupEnts();
	AfterNavReady();
}

// Scan the live map for weapon/ammo/item entities and remember them
// (with edict pointers) so BuildSense can tell whether each pickup is
// currently available.
void CollectPickupEnts()
{
	g_state.pickups.Free();
	for (int i = 1; i < g_state.edictCount; i++) {
		edict_t *e = ClientEnt(i);
		if (!e || e->free) continue;
		const char *cn = Sz(e->v.classname);
		if (!cn || !*cn || StrEqual(cn, "player")) continue;
		int wid, ammoPool;
		float value;
		int kind = ClassifyInterest(cn, wid, ammoPool, value);
		if (kind < 0 || kind == IP_SPAWN || kind == IP_CAMP) continue;
		PickupEnt pe;
		pe.ent = e;
		pe.pos = ToVec(e->v.origin);
		pe.kind = kind;
		pe.wid = wid;
		pe.ammoPool = ammoPool;
		pe.value = value;
		g_state.pickups.Push(pe);
	}
}

// --------------------------------------------------------------- sense
bool PickupTaken(const PickupEnt &p)
{
	edict_t *e = p.ent;
	if (!e || e->free) return true;
	if (e->v.effects & EF_NODRAW) return true;
	if (e->v.solid == SOLID_NOT) return true;
	return false;
}

void DetectPickupGains(BotRecord &rec, const BotSense &senseLike)
{
	if (senseLike.now < rec.nextPickupCheck) return;
	rec.nextPickupCheck = senseLike.now + 0.2f;
	Vec<char> &wasTaken = rec.pickupWasTaken;
	if (wasTaken.Size() != g_state.pickups.Size()) {
		wasTaken.Clear();
		for (int i = 0; i < g_state.pickups.Size(); i++)
			wasTaken.Push(PickupTaken(g_state.pickups[i]) ? 1 : 0);
	}
	for (int i = 0; i < g_state.pickups.Size(); i++) {
		const PickupEnt &p = g_state.pickups[i];
		bool taken = PickupTaken(p);
		// Credit exactly once per pickup cycle, at the moment the
		// pickup disappears under us.  (Crediting by proximity every
		// 0.2s inflated ammo estimates forever for pickups the bot
		// merely stood near, so dry guns looked loaded.)
		if (taken && !wasTaken[i] && p.ammoPool >= 0 &&
			Distance2D(senseLike.pos, p.pos) < 80.0f &&
			fabsf(senseLike.pos.z - p.pos.z) < 96.0f) {
			rec.gainedAmmo[p.ammoPool] += DefaultAmmoGrant(p.ammoPool);
		}
		wasTaken[i] = taken ? 1 : 0;
	}
}

bool GargantuaAlive(); // defined with the gargantua helpers below
bool SpawnGargantuaEvent();

void BuildSense(BotRecord &rec, BotSense &sense)
{
	edict_t *ent = rec.ent;
	entvars_t *pev = &ent->v;
	sense.now = gpGlobals->time;
	sense.frameDt = gpGlobals->frametime;
	if (sense.frameDt < 0.001f) sense.frameDt = 0.001f;
	if (sense.frameDt > 0.1f) sense.frameDt = 0.1f;
	sense.pos = ToVec(pev->origin);
	sense.velocity = ToVec(pev->velocity);
	sense.eyePos = EyePosOf(ent);
	sense.health = pev->health;
	sense.armor = pev->armorvalue;
	sense.alive = ClientAlive(pev);
	sense.weaponsMask = WeaponsMaskToWidMask(pev->weapons);
	sense.currentWeapon = WidFromViewModel(Sz(pev->viewmodel));
	sense.onGround = (pev->flags & FL_ONGROUND) != 0;
	sense.ducked = (pev->flags & FL_DUCKING) != 0;
	sense.inWater = pev->waterlevel > 0;
	sense.viewPitch = pev->v_angle[0];
	sense.viewYaw = pev->v_angle[1];
	sense.lastDamager = (sense.now - rec.lastDamageAt < 2.5f) ? rec.lastDamager : -1;
	sense.lastDamageTime = rec.lastDamageAt;

	// Damage attribution: health just dropped -> look for a firing
	// enemy with LOS to us; that is who a human would blame.
	// (Done before enemy fill so LOS traces are fresh.)

	// Enemies (with staggered LOS checks per bot).
	sense.enemyCount = 0;
	float myEyeArr[3];
	ToArr(sense.eyePos, myEyeArr);
	// Gargantua event: while one is up, players are NOT targets at
	// all.  Everyone ignores each other and goes for the gargantua,
	// reported in slot 0 (the brain treats index 0 as FOV-exempt).
	bool gargUp = GargantuaAlive();
	if (gargUp) {
		sense.gargActive = true;
		sense.gargPos = ToVec(g_state.gargEnt->v.origin);
		EnemySense &ge = sense.enemies[0];
		ge = EnemySense();
		ge.index = 0;
		ge.pos = sense.gargPos;
		ge.eyePos = sense.gargPos + Vec3(0, 0, 100);
		ge.velocity = ToVec(g_state.gargEnt->v.velocity);
		ge.alive = true;
		ge.health = g_state.gargEnt->v.health;
		ge.weapon = WID_NONE;
		ge.firing = false;
		ge.dist = Distance(sense.eyePos, ge.eyePos);
		ge.visible = false;
		if (ge.dist <= 4200.0f) {
			if (sense.now >= rec.losNext[0]) {
				float theirEye[3];
				ToArr(ge.eyePos, theirEye);
				TraceResult tr;
				memset(&tr, 0, sizeof(tr));
				g_engfuncs.pfnTraceLine(myEyeArr, theirEye, TRUE, ent, &tr);
				rec.losCache[0] = tr.flFraction >= 0.99f;
				rec.losNext[0] = sense.now + 0.1f;
			}
			ge.visible = rec.losCache[0];
		}
		sense.enemyCount = 1;
	}
	for (int i = 1; !gargUp && i <= g_state.maxClients && i < 64 && sense.enemyCount < 16; i++) {
		if (i == rec.index) continue;
		edict_t *e = ClientEnt(i);
		if (!GlobalIsClient(e, i)) continue;
		EnemySense &es = sense.enemies[sense.enemyCount];
		es = EnemySense();
		es.index = i;
		es.pos = ToVec(e->v.origin);
		es.eyePos = EyePosOf(e);
		es.velocity = ToVec(e->v.velocity);
		es.alive = ClientAlive(&e->v);
		es.health = e->v.health;
		es.weapon = WidFromViewModel(Sz(e->v.viewmodel));
		es.firing = es.alive && ((e->v.button & IN_ATTACK) != 0);
		es.dist = Distance(sense.eyePos, es.eyePos);
		// Staggered LOS: each enemy re-traced ~8x/s per bot.
		if (!es.alive || es.dist > 4200.0f) {
			es.visible = false;
		} else {
			if (sense.now >= rec.losNext[i]) {
				float theirEye[3];
				ToArr(es.eyePos, theirEye);
				TraceResult tr;
				memset(&tr, 0, sizeof(tr));
				g_engfuncs.pfnTraceLine(myEyeArr, theirEye, TRUE, ent, &tr);
				rec.losCache[i] = tr.flFraction >= 0.99f;
				rec.losNext[i] = sense.now + 0.1f + (float)(i % 5) * 0.017f;
			}
			es.visible = rec.losCache[i];
		}
		sense.enemyCount++;
	}

	if (sense.health < rec.lastHealth - 2.0f && sense.alive) {
		float bestDist = 1e18f;
		int bestIdx = -1;
		for (int i = 0; i < sense.enemyCount; i++) {
			const EnemySense &es = sense.enemies[i];
			if (!es.alive || !es.firing) continue;
			if (!es.visible && es.dist > 700.0f) continue;
			if (es.dist < bestDist) { bestDist = es.dist; bestIdx = es.index; }
		}
		if (bestIdx >= 0) {
			rec.lastDamager = bestIdx;
			rec.lastDamageAt = sense.now;
			sense.lastDamager = bestIdx;
			sense.lastDamageTime = sense.now;
		}
	}
	if (sense.health >= 99.0f && rec.lastHealth < 99.0f) {
		// Respawned: stale attribution would confuse the brain.
		rec.lastDamager = -1;
		rec.lastDamageAt = -1000.0f;
		sense.lastDamager = -1;
	}
	rec.lastHealth = sense.health;

	// Door/gate probe: hull trace along the view; a door panel in
	// the face means "closed door ahead" for the brain's door
	// handling (stop on our side, face it, +use until it opens).
	sense.doorAhead = false;
	if (sense.alive && g_engfuncs.pfnTraceHull) {
		Vec3 fwd = AngleVectors(sense.viewPitch, sense.viewYaw);
		Vec3 from = sense.pos + Vec3(0, 0, 36);
		Vec3 to = from + fwd * 84.0f;
		float fa[3], fb[3];
		ToArr(from, fa);
		ToArr(to, fb);
		TraceResult tr;
		memset(&tr, 0, sizeof(tr));
		g_engfuncs.pfnTraceHull(fa, fb, TRUE, 1, ent, &tr);
		edict_t *hit = tr.pHit;
		if (tr.flFraction < 1.0f && hit && !hit->free) {
			const char *cn = Sz(hit->v.classname);
			if (StrContainsCI(cn, "door") || StrContainsCI(cn, "gate")) {
				sense.doorAhead = true;
				sense.doorPos = ToVec(tr.vecEndPos);
			}
		}
	}

	// Noises (fresh firing reports near us).
	sense.noiseCount = 0;
	for (int i = 0; i < g_state.noises.Size() && sense.noiseCount < 8; i++) {
		const NoiseEvent &n = g_state.noises[i];
		if (sense.now - n.time > 1.0f || n.source == rec.index) continue;
		if (Distance(sense.pos, n.pos) > 2800.0f) continue;
		NoiseSense &ns = sense.noises[sense.noiseCount++];
		ns.pos = n.pos;
		ns.time = n.time;
		ns.loudness = n.loudness;
		ns.sourceIndex = n.source;
	}

	// Pickups: real entities first, then static camp interest points.
	PickupSense candidates[48];
	int candCount = 0;
	for (int i = 0; i < g_state.pickups.Size() && candCount < 48; i++) {
		const PickupEnt &p = g_state.pickups[i];
		if (PickupTaken(p)) continue;
		float d = Distance(sense.pos, p.pos);
		if (d > 3200.0f) continue;
		PickupSense &ps = candidates[candCount++];
		ps.pos = p.pos;
		ps.kind = p.kind;
		ps.wid = p.wid;
		ps.ammoPool = p.ammoPool;
		ps.value = p.value;
		ps.dist = d;
		ps.node = g_state.graph.NearestNode(p.pos, 320.0f);
		ps.taken = false;
	}
	const Vec<InterestPoint> &interest = g_state.graph.Interest();
	for (int i = 0; i < interest.Size() && candCount < 48; i++) {
		if (interest[i].kind != IP_CAMP) continue;
		PickupSense &ps = candidates[candCount++];
		ps.pos = interest[i].pos;
		ps.kind = IP_CAMP;
		ps.wid = WID_NONE;
		ps.ammoPool = -1;
		ps.value = interest[i].value;
		ps.dist = Distance(sense.pos, ps.pos);
		ps.node = interest[i].node;
		ps.taken = false;
	}
	// Insertion-select the nearest 24.
	sense.pickupCount = 0;
	for (int sel = 0; sel < candCount && sense.pickupCount < 24; sel++) {
		int best = -1;
		float bestDist = 1e18f;
		for (int i = 0; i < candCount; i++) {
			if (candidates[i].dist >= bestDist) continue;
			bestDist = candidates[i].dist;
			best = i;
		}
		if (best < 0) break;
		sense.pickups[sense.pickupCount++] = candidates[best];
		candidates[best].dist = 1e18f;
	}

	// Ammo learned from walking over pickups since last frame.
	memcpy(sense.ammoGained, rec.gainedAmmo, sizeof(sense.ammoGained));
	memset(rec.gainedAmmo, 0, sizeof(rec.gainedAmmo));
}

void ApplyCmd(BotRecord &rec, const BotCmd &cmd)
{
	if (!rec.ent || rec.ent->free) return;
	// Never drive a corpse: PM movement + angle writes fight the
	// game's death animation and corpse physics (the bugged death
	// animation).  The game owns the body until respawn.
	if (rec.ent->v.health <= 0.0f || rec.ent->v.deadflag != DEAD_NO) return;
	float now = gpGlobals->time;
	if (cmd.weaponCmd[0]) {
		// pfnClientCommand is the engine stuffcmd path: the string
		// MUST end in '\n' (or ';') or the engine rejects it with
		// "Tried to stuff bad command ...".  The brain re-requests
		// the switch every frame while it is pending, so throttle
		// reissues to keep a failed switch from flooding console.
		int wid = WidFromConsoleCmd(cmd.weaponCmd);
		if (wid != rec.lastWeaponCmdWid || now - rec.lastWeaponCmdAt >= 0.25f) {
			g_engfuncs.pfnClientCommand(rec.ent, "%s\n", cmd.weaponCmd);
			rec.lastWeaponCmdWid = wid;
			rec.lastWeaponCmdAt = now;
		}
	}
	float fwd = Clamp(cmd.forwardMove, -1.0f, 1.0f) * 400.0f;
	float side = Clamp(cmd.sideMove, -1.0f, 1.0f) * 400.0f;
	float msec = (now - rec.lastThinkAt) * 1000.0f;
	if (rec.lastThinkAt == 0 || msec < 5.0f) msec = 10.0f;
	if (msec > 100.0f) msec = 100.0f;
	rec.lastThinkAt = now;
	// Write the desired view angles into the edict (PODBot style)
	// and pass pev->v_angle itself.  PM_PlayerMove copies the
	// usercmd angles back into v_angle (aiming/firing), but the
	// visible model yaw (pev->angles) is only synced by the game
	// for net clients - fake clients otherwise keep their spawn
	// facing forever while internally "aiming" and firing forward.
	float angles[3];
	ToArr(cmd.viewAngles, angles);
	for (int i = 0; i < 3; i++) {
		rec.ent->v.v_angle[i] = angles[i];
		rec.ent->v.angles[i] = angles[i];
	}
	rec.ent->v.angles[0] /= -3.0f; // HL player-model pitch convention
	g_engfuncs.pfnRunPlayerMove(rec.ent, rec.ent->v.v_angle, fwd, side, 0.0f,
		cmd.buttons, cmd.impulse, (unsigned char)(int)msec);
}

// ------------------------------------------------------------- manager
void ScanFiringForNoise()
{
	float now = gpGlobals->time;
	// Prune stale noise occasionally.
	if (g_state.noises.Size() > 48) {
		Vec<NoiseEvent> fresh;
		for (int i = 0; i < g_state.noises.Size(); i++)
			if (now - g_state.noises[i].time < 1.5f)
				fresh.Push(g_state.noises[i]);
		g_state.noises.Free();
		for (int i = 0; i < fresh.Size(); i++)
			g_state.noises.Push(fresh[i]);
	}
	for (int i = 1; i <= g_state.maxClients && i < 64; i++) {
		edict_t *e = ClientEnt(i);
		if (!GlobalIsClient(e, i)) {
			g_state.prevFiring[i] = false;
			continue;
		}
		bool firing = ClientAlive(&e->v) && ((e->v.button & IN_ATTACK) != 0);
		if (firing && !g_state.prevFiring[i]) {
			int wid = WidFromViewModel(Sz(e->v.viewmodel));
			float loud = 0.8f;
			switch (wid) {
			case WID_CROWBAR: loud = 0.25f; break;
			case WID_SHOTGUN: case WID_RPG: case WID_GAUSS: loud = 1.0f; break;
			case WID_MP5: loud = 0.9f; break;
			case WID_EGON: loud = 0.5f; break;
			case WID_GLOCK: loud = 0.7f; break;
			default: break;
			}
			NoiseEvent ne;
			ne.pos = ToVec(e->v.origin);
			ne.time = now;
			ne.loudness = loud;
			ne.source = i;
			g_state.noises.Push(ne);
		}
		g_state.prevFiring[i] = firing;
	}
}

void ManagerTick(float now)
{
	ReadCvars();
	const Config &cfg = g_state.cfg;

	// Prune stale records / failed joins.
	for (int i = 1; i < 64; i++) {
		BotRecord *rec = g_bots[i];
		if (!rec) continue;
		if (!rec->ent || rec->ent->free) {
			CleanupRecord(i);
			continue;
		}
		if (!rec->putInServer && now - rec->joinedAt > 20.0f) {
			Log("bot \"%s\" never entered the game; removing.", rec->name);
			KickRecord(rec);
			CleanupRecord(i);
			continue;
		}
		// Push intelligence changes into live brains.
		float want = rec->skillOverride >= 0.0f ? rec->skillOverride : EffectiveSkill();
		if (rec->brain && fabsf(want - rec->appliedSkill) > 0.01f) {
			rec->brain->SetServerSkill(want);
			rec->appliedSkill = want;
			LogDebug("bot \"%s\" skill -> %.0f", rec->name, want);
		}
	}

	int bots = CountClients(true);
	if (!cfg.enable) {
		if (bots > 0) {
			Log("hlab_enable 0: kicking %d bot(s).", bots);
			for (int i = 1; i < 64; i++)
				if (g_bots[i]) KickRecord(g_bots[i]);
		}
		return;
	}
	if (!g_state.mapActive) return;

	// One-shot restart restore: once the remembered crowd is back,
	// forget it so manual kicks stick afterwards.
	if (g_state.rememberedBotCount > 0 && bots >= g_state.rememberedBotCount)
		g_state.rememberedBotCount = 0;

	int humans = CountClients(false);
	int wantBots;
	if (cfg.quota >= 0)
		wantBots = cfg.quota - humans;
	else if (cfg.autofill)
		wantBots = cfg.maxBots;
	else
		// Manual mode: maintain the current count, restoring the
		// pre-restart crowd first (see OnServerDeactivate).
		wantBots = bots > g_state.rememberedBotCount ? bots : g_state.rememberedBotCount;
	wantBots = ClampInt(wantBots, 0, cfg.maxBots);
	if (wantBots < cfg.minBots) wantBots = cfg.minBots;
	g_state.maxClients = CurrentMaxClients();
	int slotCap = g_state.maxClients - cfg.reserve - humans;
	if (wantBots > slotCap) wantBots = slotCap < 0 ? 0 : slotCap;

	if (bots < wantBots) {
		// Nav gate, with a restart failsafe: if the nav build failed
		// (or is somehow still not ready 15s into the map), let bots
		// join anyway - they direct-steer without a graph - instead
		// of leaving the restarted server permanently botless.
		bool navGate = g_state.navReady || !cfg.navAutobuild ||
			now - g_state.mapActivatedAt > 15.0f;
		if (now >= g_state.nextJoinAt && navGate) {
			if (AddBot(-1.0f))
				g_state.nextJoinAt = now + cfg.joinDelay;
			else
				g_state.nextJoinAt = now + 2.0f;
		}
	} else if (bots > wantBots) {
		// Kick the most recently joined bot.
		BotRecord *victim = NULL;
		for (int i = 1; i < 64; i++) {
			BotRecord *rec = g_bots[i];
			if (rec && (!victim || rec->joinedAt > victim->joinedAt)) victim = rec;
		}
		if (victim) {
			Log("quota: kicking bot \"%s\" (%d bots > %d wanted).", victim->name, bots, wantBots);
			KickRecord(victim);
		}
	}
}

// ------------------------------------------------------ server commands
BotRecord *FindRecordForCommand()
{
	char arg[64];
	arg[0] = 0;
	if (g_engfuncs.pfnCmd_Argc() > 1)
		StrCopy(arg, (int)sizeof(arg), g_engfuncs.pfnCmd_Argv(1));
	return FindRecordByArg(arg);
}

void CmdAddBot()
{
	ReadCvars();
	int count = 1;
	float skill = -1.0f;
	if (g_engfuncs.pfnCmd_Argc() > 1) {
		count = atoi(g_engfuncs.pfnCmd_Argv(1));
		if (count < 1) count = 1;
		if (count > 16) count = 16;
	}
	if (g_engfuncs.pfnCmd_Argc() > 2)
		skill = (float)atof(g_engfuncs.pfnCmd_Argv(2));
	int added = 0;
	for (int i = 0; i < count; i++)
		if (AddBot(skill)) added++;
	Log("hlab_add: added %d bot(s) (skill %s).", added,
		skill >= 0.0f ? "override" : "from server settings");
}

void CmdKickBot()
{
	BotRecord *rec = FindRecordForCommand();
	if (!rec) {
		Log("hlab_kickbot: usage: hlab_kickbot <name|slot>");
		return;
	}
	Log("kicking bot \"%s\".", rec->name);
	KickRecord(rec);
}

void CmdKillBots()
{
	int n = 0;
	for (int i = 1; i < 64; i++)
		if (g_bots[i]) { KickRecord(g_bots[i]); n++; }
	Log("hlab_killbots: kicked %d bot(s).", n);
}

bool ArgIsGargantua(const char *arg)
{
	return StrEqualCI(arg, "gargantua") || StrEqualCI(arg, "garg") ||
	       StrEqualCI(arg, "boss");
}

bool FormatGargPos(char *buf, int bufSize)
{
	if (!GargantuaAlive() || !g_state.gargEnt) return false;
	edict_t *g = g_state.gargEnt;
	Format(buf, bufSize,
		"\"gargantua\" slot %d [monster, %s] origin (%.1f, %.1f, %.1f) angles (%.1f, %.1f, %.1f) health %.0f",
		EntIndex(g), g->v.health > 0.0f ? "alive" : "dead",
		g->v.origin[0], g->v.origin[1], g->v.origin[2],
		g->v.v_angle[0], g->v.v_angle[1], g->v.v_angle[2],
		g->v.health);
	return true;
}

void CmdGetPos()
{
	char arg[64];
	arg[0] = 0;
	if (g_engfuncs.pfnCmd_Argc() > 1)
		StrCopy(arg, (int)sizeof(arg), g_engfuncs.pfnCmd_Argv(1));
	if (!arg[0]) {
		Log("get_pos: usage: get_pos <playername|slot|gargantua>  (quote names with spaces)");
		return;
	}
	if (ArgIsGargantua(arg)) {
		char buf[384];
		if (FormatGargPos(buf, (int)sizeof(buf)))
			Log("get_pos: %s", buf);
		else
			Log("get_pos: no gargantua is up.");
		return;
	}
	int index = 0;
	edict_t *e = FindPlayerByArg(arg, &index);
	if (!e) {
		if (index < 0)
			Log("get_pos: \"%s\" matches %d players - use the exact name or slot number.", arg, -index);
		else
			Log("get_pos: player \"%s\" not found.", arg);
		return;
	}
	char buf[384];
	FormatPlayerPos(e, index, buf, (int)sizeof(buf));
	Log("get_pos: %s", buf);
}

void CmdStatus()
{
	ReadCvars();
	const Config &cfg = g_state.cfg;
	Log("---- HLAB status ----");
	Log("enabled=%d difficulty=%d (%s) skill=%.0f quota=%d min=%d max=%d autofill=%d join_delay=%.1f reserve=%d chat=%d",
		cfg.enable ? 1 : 0, cfg.difficulty, SkillLevelName(cfg.difficulty),
		EffectiveSkill(), cfg.quota, cfg.minBots, cfg.maxBots, cfg.autofill ? 1 : 0,
		cfg.joinDelay, cfg.reserve, cfg.chat ? 1 : 0);
	Log("map=%s nav=%s bots=%d humans=%d",
		g_state.mapName, g_state.navReady ? "ready" : "NOT READY",
		CountClients(true), CountClients(false));
	Log("gargantua=%s (auto=%d) garg.mdl=%d crowbar_throw=%d build=%s",
		GargantuaAlive() ? "UP" : "off", cfg.gargantua ? 1 : 0,
		g_engfuncs.pfnModelIndex ? g_engfuncs.pfnModelIndex("models/garg.mdl") : -1,
		cfg.crowbarThrow ? 1 : 0, HLAB_BUILD_STAMP);
	for (int i = 1; i < 64; i++) {
		BotRecord *rec = g_bots[i];
		if (!rec) continue;
		Log("  bot slot %d \"%s\" skill=%.0f%s goal=%d target=%d hp=%.0f pos=(%.0f,%.0f,%.0f)%s",
			i, rec->name, rec->brain ? rec->brain->EffectiveSkill() : 0.0f,
			rec->skillOverride >= 0.0f ? " [override]" : "",
			rec->brain ? rec->brain->Goal() : -1,
			rec->brain ? rec->brain->TargetIndex() : -1,
			rec->ent ? rec->ent->v.health : 0.0f,
			rec->ent ? rec->ent->v.origin[0] : 0.0f,
			rec->ent ? rec->ent->v.origin[1] : 0.0f,
			rec->ent ? rec->ent->v.origin[2] : 0.0f,
			rec->putInServer ? "" : " [connecting]");
	}
	Log("---------------------");
}

void CmdNavInfo()
{
	if (g_state.graph.Empty()) {
		Log("hlab_nav_info: no navgraph loaded for map \"%s\".", g_state.mapName);
		return;
	}
	Log("navgraph %s: %d nodes, %d edges, %d interest points (cache: %s, bsp %u bytes).",
		g_state.mapName, g_state.graph.NodeCount(), g_state.graph.TotalEdgeCount(),
		(int)g_state.graph.Interest().Size(),
		g_state.graph.BspSize() ? "written" : "unsaved", g_state.graph.BspSize());
}

void CmdNavRebuild()
{
	Log("hlab_nav_rebuild: rebuilding navgraph for %s...", g_state.mapName[0] ? g_state.mapName : Sz(gpGlobals->mapname));
	BuildCurrentMapNav(true);
}

void CmdSetSkill()
{
	if (g_engfuncs.pfnCmd_Argc() < 2) {
		Log("usage: hlab_setskill <0-100>   (0 = follow hlab_difficulty)");
		return;
	}
	float v = (float)atof(g_engfuncs.pfnCmd_Argv(1));
	g_engfuncs.pfnCVarSetFloat("hlab_skill", v);
	Log("hlab_skill set to %.0f (effective skill %.0f).", v, v > 0.01f ? v : SkillForLevel((float)CvarFloat("hlab_difficulty", 2.0f)).skill);
}

void CmdBotSkill()
{
	if (g_engfuncs.pfnCmd_Argc() < 3) {
		Log("usage: hlab_botskill <name|slot> <0-100>");
		return;
	}
	BotRecord *rec = FindRecordForCommand();
	if (!rec) {
		Log("hlab_botskill: bot not found.");
		return;
	}
	float v = (float)atof(g_engfuncs.pfnCmd_Argv(2));
	rec->skillOverride = Clamp(v, 0.0f, 100.0f);
	if (rec->brain) rec->brain->SetServerSkill(rec->skillOverride);
	rec->appliedSkill = rec->skillOverride;
	Log("bot \"%s\" skill override -> %.0f.", rec->name, rec->skillOverride);
}


// ------------------------------------------------- gargantua + crowbar damage
// A live gargantua (spawned by hlab_garg / hlab_gargantua 1) flips
// the whole server into boss mode: BuildSense withholds every other
// player and puts the gargantua in enemy slot 0, so bots ignore each
// other and converge on it.  Thrown crowbars hurt for real: players
// via direct health + the game's own ClientKill (kill credited to
// the thrower), the gargantua via a point env_explosion (the only
// plugin-reachable route into the monster's TakeDamage/Killed).

// OnEntitySpawnPrecache lives in the outer hlab namespace below
// (the glue files call it; internal linkage would break the link).

bool GargantuaAlive()
{
	edict_t *g = g_state.gargEnt;
	return g && !g->free && g->v.health > 0.0f;
}

bool PointInExpandedBox(const Vec3 &p, edict_t *e, float pad)
{
	if (!e || e->free) return false;
	// Prefer the engine-maintained world AABB (the gargantua's
	// collision box is +-80 x 214, much bigger than its hull).
	Vec3 amn = ToVec(e->v.absmin);
	Vec3 amx = ToVec(e->v.absmax);
	if (amx.x > amn.x && amx.y > amn.y && amx.z > amn.z) {
		return p.x >= amn.x - pad && p.x <= amx.x + pad &&
		       p.y >= amn.y - pad && p.y <= amx.y + pad &&
		       p.z >= amn.z - pad && p.z <= amx.z + pad;
	}
	Vec3 org = ToVec(e->v.origin);
	Vec3 mn = ToVec(e->v.mins);
	Vec3 mx = ToVec(e->v.maxs);
	if (mn.x == 0.0f && mn.y == 0.0f && mn.z == 0.0f &&
	    mx.x == 0.0f && mx.y == 0.0f && mx.z == 0.0f) {
		int idx = EntIndex(e);
		if (idx < 1 || idx >= 64) return false; // no hull known
		mn = Vec3(-16, -16, -36);
		mx = Vec3(16, 16, 36);
	}
	return p.x >= org.x + mn.x - pad && p.x <= org.x + mx.x + pad &&
	       p.y >= org.y + mn.y - pad && p.y <= org.y + mx.y + pad &&
	       p.z >= org.z + mn.z - pad && p.z <= org.z + mx.z + pad;
}

void DamagePlayerByCrowbar(edict_t *target, edict_t *owner, int dmg)
{
	if (!target || target->free || !owner || owner->free || target == owner) return;
	if (!ClientAlive(&target->v)) return;
	target->v.dmg_inflictor = owner;
	target->v.health -= (float)dmg;
	target->v.dmg_take = (float)dmg;
	if (target->v.health <= 0.0f) {
		// Lethal: credit the thrower, then let the game run its
		// normal death path (death anim, notice, respawn).
		owner->v.frags += 1.0f;
		if (pfnOrigClientKill) pfnOrigClientKill(target);
	}
}

// env_explosion with a small radius, owner-attributed.  Used for
// crowbar hits on the gargantua (monster TakeDamage/Killed).
void ExplodeAtForDamage(const Vec3 &pos, edict_t *owner, int magnitude)
{
	if (!g_engfuncs.pfnCreateNamedEntity || !g_engfuncs.pfnAllocString ||
	    !pfnOrigSpawn || !pfnOrigKeyValue || !pfnOrigUse) return;
	edict_t *boom = g_engfuncs.pfnCreateNamedEntity(
		g_engfuncs.pfnAllocString("env_explosion"));
	if (!boom || boom->free) return;
	float o[3];
	ToArr(pos, o);
	if (g_engfuncs.pfnSetOrigin) g_engfuncs.pfnSetOrigin(boom, o);
	else memcpy(boom->v.origin, o, sizeof(o));
	char buf[16];
	sprintf(buf, "%d", magnitude);
	KeyValueData kvd;
	memset(&kvd, 0, sizeof(kvd));
	kvd.szClassName = "env_explosion";
	kvd.szKeyName = "iMagnitude";
	kvd.szValue = buf;
	pfnOrigKeyValue(boom, &kvd);
	pfnOrigSpawn(boom);
	boom->v.owner = owner;
	pfnOrigUse(boom, owner); // detonates and removes itself
}

edict_t *SpawnGargantuaAt(const Vec3 &pos, float yaw)
{
	// Ground truth: is models/garg.mdl actually in the precache
	// table?  CGargantua::Spawn precaches it internally - calling
	// Spawn for a not-yet-precached model at runtime is a fatal
	// Host_Error, while an already-precached one returns fine.
	// (Our own precache flag is only a hint; this check is fact.)
	int gargModel = g_engfuncs.pfnModelIndex
		? g_engfuncs.pfnModelIndex("models/garg.mdl") : 0;
	if (gargModel <= 0) {
		g_state.gargQueued = true;
		Log("hlab_garg: models/garg.mdl NOT precached (our flag=%d). "
		    "Refusing to spawn now (would crash); queued - will spawn "
		    "automatically at the next map load once precached.",
		    g_state.bossAssetsPrecached ? 1 : 0);
		return NULL;
	}
	if (!g_engfuncs.pfnCreateNamedEntity || !g_engfuncs.pfnAllocString || !pfnOrigSpawn) {
		Log("hlab_garg: missing engine/game entry points "
		    "(CreateNamedEntity=%d AllocString=%d Spawn=%d).",
		    g_engfuncs.pfnCreateNamedEntity ? 1 : 0,
		    g_engfuncs.pfnAllocString ? 1 : 0,
		    pfnOrigSpawn ? 1 : 0);
		return NULL;
	}
	edict_t *g = g_engfuncs.pfnCreateNamedEntity(
		g_engfuncs.pfnAllocString("monster_gargantua"));
	if (!g || g->free) {
		Log("hlab_garg: pfnCreateNamedEntity(monster_gargantua) failed.");
		return NULL;
	}
	Log("hlab_garg: created gargantua edict %d (garg.mdl index %d), spawning...",
	    EntIndex(g), gargModel);
	float o[3];
	ToArr(pos, o);
	if (g_engfuncs.pfnSetOrigin) g_engfuncs.pfnSetOrigin(g, o);
	else memcpy(g->v.origin, o, sizeof(o));
	g->v.angles[0] = 0.0f;
	g->v.angles[1] = yaw;
	g->v.angles[2] = 0.0f;
	// Some engines spawn inside CreateNamedEntity itself; only
	// dispatch Spawn if that has not happened (a second Spawn
	// would leak the eye-glow sprite edict on every spawn).
	if (g->v.modelindex > 0 && g->v.health > 0.0f) {
		Log("hlab_garg: engine auto-spawned it (modelindex %d); skipping extra Spawn.", g->v.modelindex);
	} else {
		pfnOrigSpawn(g); // DispatchSpawn -> CGargantua::Spawn()
	}
	g->v.health = 900.0f;
	g->v.max_health = 900.0f;
	Log("hlab_garg: spawned '%s' modelindex=%d at (%.1f, %.1f, %.1f)",
	    Sz(g->v.classname), g->v.modelindex,
	    g->v.origin[0], g->v.origin[1], g->v.origin[2]);
	// Snap to the requested spot in case Spawn repositioned it.
	if (g_engfuncs.pfnSetOrigin) g_engfuncs.pfnSetOrigin(g, o);
	else memcpy(g->v.origin, o, sizeof(o));
	return g;
}

// ---- gargantua placement ---------------------------------------
// Candidate anchors (heli/apache/nuke entities, env_explosion spots,
// mortar func_tanks, player spawns, living players) are collected,
// each is ground-validated, scored, and the best floor wins: a real
// surface within a sane drop, headroom for the 214-unit tall
// collision box, and - when the navgraph is ready - near a walkable
// nav node (whose exact floor position is then used).  This stops
// the boss spawning embedded in a brush (invisible/stuck) or
// floating over the wrong level.

bool PointBlockedAt(const Vec3 &p)
{
	if (!g_engfuncs.pfnPointContents) return false;
	float a[3];
	ToArr(p, a);
	int c = g_engfuncs.pfnPointContents(a);
	return c == CONTENTS_SOLID || c == CONTENTS_SKY;
}

// Validate + snap an anchor onto a floor.  False when no trustworthy
// floor exists near the anchor (no hit, surface too far below, or
// no headroom for a 214-tall monster).
bool TryGroundPos(const Vec3 &pos, Vec3 &outGround)
{
	if (!g_engfuncs.pfnTraceLine) {
		outGround = pos;
		return !PointBlockedAt(pos + Vec3(0, 0, 110));
	}
	Vec3 top = pos;
	top.z += 400.0f;
	// Escape solid brush upward if the start point is buried.
	if (g_engfuncs.pfnPointContents) {
		float p[3];
		ToArr(top, p);
		int guard = 0;
		while (g_engfuncs.pfnPointContents(p) == CONTENTS_SOLID && guard++ < 40) {
			top.z += 16.0f;
			ToArr(top, p);
		}
	}
	Vec3 bot = pos;
	bot.z -= 1024.0f;
	float a[3], b[3];
	ToArr(top, a);
	ToArr(bot, b);
	TraceResult tr;
	memset(&tr, 0, sizeof(tr));
	g_engfuncs.pfnTraceLine(a, b, TRUE, NULL, &tr);
	if (tr.fStartSolid || tr.flFraction >= 1.0f) return false;
	Vec3 hit = ToVec(tr.vecEndPos);
	if (pos.z - hit.z > 1024.0f) return false; // floor far below anchor: wrong level
	hit.z += 2.0f;
	// Headroom for the gargantua box (214 tall) + not embedded.
	if (PointBlockedAt(hit + Vec3(0, 0, 108))) return false;
	if (PointBlockedAt(hit + Vec3(0, 0, 213))) return false;
	outGround = hit;
	return true;
}

struct GargCandidate {
	Vec3 pos;
	float yaw;
	int rank; // 0 heli < 1 explosion < 2 tank < 3 spawn centroid < 4 spawn < 5 player
	char desc[72];
	GargCandidate() : yaw(0.0f), rank(9) { desc[0] = 0; }
};

bool FindGargantuaAnchor(Vec3 &outPos, float &outYaw, char *desc, int descLen)
{
	if (desc && descLen > 0) desc[0] = 0;
	outPos = Vec3(0, 0, 0);
	outYaw = 0.0f;
	int total = g_engfuncs.pfnNumberOfEntities ? g_engfuncs.pfnNumberOfEntities()
	                                           : g_state.edictCount;
	if (total <= 0 || !g_engfuncs.pfnPEntityOfEntIndex) return false;
	GargCandidate cands[160];
	int candCount = 0;
	Vec3 spawnSum(0, 0, 0);
	int spawnCount = 0;
	for (int i = 1; i <= total; i++) {
		edict_t *e = g_engfuncs.pfnPEntityOfEntIndex(i);
		if (!e || e->free) continue;
		const char *cn = Sz(e->v.classname);
		const char *tn = Sz(e->v.targetname);
		bool isSpawn = StrContainsCI(cn, "info_player_start") ||
		               StrContainsCI(cn, "info_player_deathmatch") ||
		               StrContainsCI(cn, "info_player_teamplay");
		if (isSpawn) {
			Vec3 p = ToVec(e->v.origin);
			spawnSum.x += p.x; spawnSum.y += p.y; spawnSum.z += p.z;
			spawnCount++;
		}
		if (candCount >= 160) continue;
		GargCandidate &c = cands[candCount];
		if (StrContainsCI(cn, "apache") || StrContainsCI(cn, "heli") ||
		    StrContainsCI(tn, "heli") || StrContainsCI(cn, "nuke") ||
		    StrContainsCI(tn, "nuke")) {
			c.pos = ToVec(e->v.origin);
			c.yaw = e->v.angles[1];
			c.rank = 0;
			if (desc) snprintf(c.desc, sizeof(c.desc), "%s '%s'", cn, tn);
			else snprintf(c.desc, sizeof(c.desc), "%s", cn);
			candCount++;
		} else if (StrContainsCI(cn, "env_explosion")) {
			c.pos = ToVec(e->v.origin);
			c.rank = 1;
			snprintf(c.desc, sizeof(c.desc), "env_explosion '%s'", tn);
			candCount++;
		} else if (StrContainsCI(cn, "func_tank")) {
			c.pos = ToVec(e->v.origin);
			c.rank = 2;
			snprintf(c.desc, sizeof(c.desc), "func_tank '%s'", tn);
			candCount++;
		} else if (isSpawn) {
			c.pos = ToVec(e->v.origin);
			c.rank = 4;
			snprintf(c.desc, sizeof(c.desc), "player spawn");
			candCount++;
		}
	}
	Vec3 centroid = spawnCount > 0 ? spawnSum * (1.0f / (float)spawnCount)
	                               : Vec3(0, 0, 0);
	if (spawnCount > 0 && candCount < 160) {
		GargCandidate &c = cands[candCount++];
		c.pos = centroid;
		c.rank = 3;
		snprintf(c.desc, sizeof(c.desc), "player-spawn centroid");
	}
	for (int i = 1; i <= g_state.maxClients && i < 64 && candCount < 160; i++) {
		edict_t *e = ClientEnt(i);
		if (!GlobalIsClient(e, i) || !ClientAlive(&e->v)) continue;
		GargCandidate &c = cands[candCount++];
		c.pos = ToVec(e->v.origin);
		c.rank = 5;
		char nm[64];
		ClientName(e, nm, (int)sizeof(nm));
		snprintf(c.desc, sizeof(c.desc), "living player '%s'", nm[0] ? nm : "?");
	}
	if (candCount == 0) return false;

	bool navReady = g_state.navReady && !g_state.graph.Empty();
	bool haveBest = false;
	float bestScore = 1e18f;
	Vec3 bestPos(0, 0, 0);
	float bestYaw = 0.0f;
	char bestDesc[128];
	bestDesc[0] = 0;
	for (int k = 0; k < candCount; k++) {
		GargCandidate &c = cands[k];
		if (c.rank != 0) {
			Vec3 d = centroid - c.pos;
			if (LengthSquared(d) > 1.0f)
				c.yaw = atan2f(d.y, d.x) * 57.29578f;
		}
		Vec3 snapped;
		if (!TryGroundPos(c.pos, snapped)) continue;
		float drop = c.pos.z - snapped.z;
		if (drop < 0.0f) drop = 0.0f;
		float score;
		Vec3 finalPos = snapped;
		if (navReady) {
			int node = g_state.graph.NearestNode(snapped, 768.0f);
			if (node >= 0) {
				float nd = Distance(snapped, g_state.graph.Node(node).pos);
				score = nd + (float)c.rank * 150.0f + drop * 0.05f;
				if (nd <= 256.0f)
					finalPos = g_state.graph.Node(node).pos; // exact walkable floor
			} else {
				score = 100000.0f + (float)c.rank * 150.0f + drop * 0.05f;
			}
		} else {
			score = (float)c.rank * 150.0f + drop * 0.25f +
			        Distance(snapped, centroid) * 0.02f;
		}
		if (!haveBest || score < bestScore) {
			haveBest = true;
			bestScore = score;
			bestPos = finalPos;
			bestYaw = c.yaw;
			snprintf(bestDesc, sizeof(bestDesc), "%s at (%.1f, %.1f, %.1f)",
			         c.desc, c.pos.x, c.pos.y, c.pos.z);
		}
	}
	if (!haveBest) return false;
	outPos = bestPos;
	outYaw = bestYaw;
	if (desc) snprintf(desc, descLen, "%s (score %.0f)", bestDesc, bestScore);
	return true;
}

bool SpawnGargantuaEvent()
{
	if (GargantuaAlive()) return true;
	Vec3 pos;
	float yaw = 0.0f;
	char desc[160];
	desc[0] = 0;
	if (!FindGargantuaAnchor(pos, yaw, desc, (int)sizeof(desc))) {
		Log("hlab_garg: no validated spawn floor found on this map "
		    "(every anchor failed ground/headroom checks).");
		return false;
	}
	Log("hlab_garg: anchor %s -> spawn at (%.1f, %.1f, %.1f)",
	    desc, pos.x, pos.y, pos.z);
	edict_t *g = SpawnGargantuaAt(pos, yaw);
	if (!g) {
		Log("hlab_garg: monster_gargantua spawn failed (see earlier lines).");
		return false;
	}
	g_state.gargEnt = g;
	g_state.gargQueued = false;
	g_state.nextGargCheckAt = 0.0f;
	g_state.gargSpawnPos = pos;
	g_state.gargBornAt = gpGlobals ? gpGlobals->time : 0.0f;
	g_state.gargSettled = false;
	Log("A GARGANTUA has appeared at the helicopter pad! Everyone get it!");
	return true;
}

float WrapAngle180(float a)
{
	while (a > 180.0f) a -= 360.0f;
	while (a < -180.0f) a += 360.0f;
	return a;
}

void UpdateGargantua(float now)
{
	edict_t *g = g_state.gargEnt;
	if (g && (g->free || g->v.health <= 0.0f)) {
		if (!g->free) {
			Log("The gargantua is down!");
			g_state.gargCorpse = g;
			g_state.gargCorpseRemoveAt = now + 25.0f;
			g_state.gargDiedAt = now;
		}
		g_state.gargEnt = NULL;
		g = NULL;
	}
	// Reap the corpse edict once its death animation is done so
	// repeated auto-respawns cannot exhaust the edict pool
	// (ED_Alloc: no free edicts).
	if (g_state.gargCorpse && now >= g_state.gargCorpseRemoveAt) {
		if (!g_state.gargCorpse->free && g_engfuncs.pfnRemoveEntity)
			g_engfuncs.pfnRemoveEntity(g_state.gargCorpse);
		g_state.gargCorpse = NULL;
	}
	// Settle check shortly after spawn: if he ended up embedded in
	// brush or fell a long way through the placement point, put him
	// on the validated floor under his current position.
	if (g && !g_state.gargSettled && now >= g_state.gargBornAt + 0.75f) {
		g_state.gargSettled = true;
		Vec3 cur = ToVec(g->v.origin);
		float fell = g_state.gargSpawnPos.z - cur.z;
		bool trapped = PointBlockedAt(cur + Vec3(0, 0, 108));
		if (trapped || fell > 160.0f) {
			Vec3 fix;
			if (TryGroundPos(cur, fix)) {
				float o[3];
				ToArr(fix, o);
				if (g_engfuncs.pfnSetOrigin) g_engfuncs.pfnSetOrigin(g, o);
				else memcpy(g->v.origin, o, sizeof(o));
				Log("hlab_garg: re-grounded gargantua from (%.1f, %.1f, %.1f) to (%.1f, %.1f, %.1f)%s",
				    cur.x, cur.y, cur.z, fix.x, fix.y, fix.z,
				    trapped ? " (was embedded in brush)" : " (had fallen through)");
			} else {
				Log("hlab_garg: WARNING settle check: gargantua at (%.1f, %.1f, %.1f), fell %.0f, trapped=%d, no floor found",
				    cur.x, cur.y, cur.z, fell, trapped ? 1 : 0);
			}
		}
	}
	if (!g) {
		// Queued spawn from an earlier request that found the
		// assets unprecached: retry now that a map load ran.
		if (g_state.gargQueued && g_state.mapActive &&
		    now >= g_state.gargSpawnAt) {
			g_state.gargQueued = false;
			SpawnGargantuaEvent();
		}
		// Auto mode (default on): keep one up - spawn shortly
		// after every map start, respawn after it dies.  Cooldown
		// and a per-map cap keep edict usage bounded.
		if (g_state.cfg.gargantua && g_state.mapActive && g_state.cfg.enable &&
		    now >= g_state.nextGargCheckAt && now > g_state.mapActivatedAt + 3.0f &&
		    now > g_state.gargDiedAt + 20.0f && g_state.gargRespawns < 10) {
			g_state.nextGargCheckAt = now + 5.0f;
			if (SpawnGargantuaEvent() && GargantuaAlive())
				g_state.gargRespawns++;
		}
		return;
	}
	// Point its enemy at the nearest living player so the built-in
	// monster AI chases and attacks on its own.  Refresh a few
	// times a second; turn it toward the target at a bounded rate
	// (its own yaw-speed logic takes over once in combat).
	if (now < g_state.nextGargCheckAt) return;
	g_state.nextGargCheckAt = now + 0.3f;
	Vec3 gargPos = ToVec(g->v.origin);
	edict_t *best = NULL;
	float bestDist2 = 1e18f;
	for (int i = 1; i <= g_state.maxClients && i < 64; i++) {
		edict_t *e = ClientEnt(i);
		if (!GlobalIsClient(e, i) || !ClientAlive(&e->v)) continue;
		Vec3 p = ToVec(e->v.origin);
		float dx = p.x - gargPos.x, dy = p.y - gargPos.y, dz = p.z - gargPos.z;
		float d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < bestDist2) { bestDist2 = d2; best = e; }
	}
	if (!best) return;
	g->v.enemy = best;
	Vec3 tp = ToVec(best->v.origin);
	float wantYaw = atan2f(tp.y - gargPos.y, tp.x - gargPos.x) * 57.29578f;
	float diff = WrapAngle180(wantYaw - g->v.angles[1]);
	float step = diff;
	const float maxTurn = 90.0f; // per 0.3s refresh -> brisk but not twitchy
	if (step > maxTurn) step = maxTurn;
	if (step < -maxTurn) step = -maxTurn;
	g->v.angles[1] += step;
}

void UpdateThrownProps(float now)
{
	float dt = gpGlobals ? gpGlobals->frametime : 0.01f;
	if (dt < 0.001f) dt = 0.001f;
	if (dt > 0.05f) dt = 0.05f;
	for (int i = g_state.thrownProps.Size() - 1; i >= 0; i--) {
		ThrownProp &tp = g_state.thrownProps[i];
		edict_t *prop = tp.ent;
		if (!prop || prop->free) {
			g_state.thrownProps.RemoveSwap(i);
			continue;
		}
		if (now >= tp.expiresAt) {
			if (g_engfuncs.pfnRemoveEntity) g_engfuncs.pfnRemoveEntity(prop);
			g_state.thrownProps.RemoveSwap(i);
			continue;
		}
		if (!tp.damaging) continue; // cosmetic props ride engine physics
		Vec3 org = ToVec(prop->v.origin);
		Vec3 vel = ToVec(prop->v.velocity);
		vel.z -= 800.0f * 0.02f * dt; // essentially straight, hair of droop
		Vec3 nw = org + vel * dt;
		bool consumed = false;
		// Contact first (clients, then the gargantua).
		for (int s = 1; s <= g_state.maxClients && s < 64 && !consumed; s++) {
			edict_t *tgt = ClientEnt(s);
			if (!GlobalIsClient(tgt, s) || tgt == tp.owner) continue;
			if (!ClientAlive(&tgt->v)) continue;
			if (PointInExpandedBox(nw, tgt, 8.0f)) {
				DamagePlayerByCrowbar(tgt, tp.owner, 25);
				consumed = true;
			}
		}
		if (!consumed && GargantuaAlive() &&
		    PointInExpandedBox(nw, g_state.gargEnt, 10.0f)) {
			ExplodeAtForDamage(nw, tp.owner, 35);
			consumed = true;
		}
		if (!consumed && g_engfuncs.pfnTraceLine) {
			// Wall / world stop.
			float a[3], b[3];
			ToArr(org, a);
			ToArr(nw, b);
			TraceResult tr;
			memset(&tr, 0, sizeof(tr));
			g_engfuncs.pfnTraceLine(a, b, TRUE, prop, &tr);
			if (tr.flFraction < 1.0f) {
				nw = ToVec(tr.vecEndPos);
				consumed = true;
			}
		}
		float o[3];
		ToArr(nw, o);
		memcpy(prop->v.origin, o, sizeof(o));
		float vv[3];
		ToArr(vel, vv);
		memcpy(prop->v.velocity, vv, sizeof(vv));
		prop->v.angles[0] += 420.0f * dt; // end-over-end tumble
		prop->v.angles[1] += 90.0f * dt;
		if (consumed) {
			if (g_engfuncs.pfnRemoveEntity) g_engfuncs.pfnRemoveEntity(prop);
			g_state.thrownProps.RemoveSwap(i);
		}
	}
}

void CmdGarg()
{
	ReadCvars();
	Log("hlab_garg requested (precached=%d, garg.mdl index=%d).",
	    g_state.bossAssetsPrecached ? 1 : 0,
	    g_engfuncs.pfnModelIndex ? g_engfuncs.pfnModelIndex("models/garg.mdl") : -1);
	if (GargantuaAlive()) {
		Log("hlab_garg: a gargantua is already up (health %.0f).",
		    g_state.gargEnt->v.health);
		return;
	}
	SpawnGargantuaEvent();
}

void CmdReload()
{
	// Re-exec the addon config and reload name/chat assets.
	char cmd[256];
	AddonJoin(cmd, (int)sizeof(cmd), "hlab.cfg");
	char execCmd[320];
	Format(execCmd, (int)sizeof(execCmd), "exec %s\n", cmd);
	g_engfuncs.pfnServerCommand(execCmd);
	LoadNames();
	LoadChatBanks();
	ReadCvars();
	Log("HLAB reloaded (config exec queued, names/chat refreshed). Effective skill %.0f.", EffectiveSkill());
}

void RegisterServerCommands()
{
	if (g_state.cmdsRegistered || !g_engfuncs.pfnAddServerCommand) return;
	g_engfuncs.pfnAddServerCommand("hlab_add", CmdAddBot);
	g_engfuncs.pfnAddServerCommand("hlab_addbot", CmdAddBot);
	g_engfuncs.pfnAddServerCommand("hlab_kickbot", CmdKickBot);
	g_engfuncs.pfnAddServerCommand("hlab_killbots", CmdKillBots);
	g_engfuncs.pfnAddServerCommand("hlab_status", CmdStatus);
	g_engfuncs.pfnAddServerCommand("hlab_nav_info", CmdNavInfo);
	g_engfuncs.pfnAddServerCommand("hlab_nav_rebuild", CmdNavRebuild);
	g_engfuncs.pfnAddServerCommand("hlab_setskill", CmdSetSkill);
	g_engfuncs.pfnAddServerCommand("hlab_botskill", CmdBotSkill);
	g_engfuncs.pfnAddServerCommand("hlab_reload", CmdReload);
	g_engfuncs.pfnAddServerCommand("hlab_garg", CmdGarg);
	g_engfuncs.pfnAddServerCommand("get_pos", CmdGetPos);
	g_engfuncs.pfnAddServerCommand("hlab_getpos", CmdGetPos);
	g_state.cmdsRegistered = true;
}

void RegisterCvars()
{
	if (g_state.cvarsRegistered || !g_engfuncs.pfnCVarRegister) return;
	for (int i = 0; i < kCvarCount; i++) {
		StrCopy(g_cvarStrings[i], (int)sizeof(g_cvarStrings[i]), kCvarDefs[i].def);
		memset(&g_cvarStorage[i], 0, sizeof(cvar_t));
		g_cvarStorage[i].name = kCvarDefs[i].name;
		g_cvarStorage[i].string = g_cvarStrings[i];
		g_cvarStorage[i].flags = 0;
		g_cvarStorage[i].value = (float)atof(kCvarDefs[i].def);
		g_engfuncs.pfnCVarRegister(&g_cvarStorage[i]);
	}
	g_state.cvarsRegistered = true;
}

void EnsureInit()
{
	if (!g_engfuncs.pfnAlertMessage && !g_engfuncs.pfnCVarRegister) return;
	RegisterCvars();
	RegisterServerCommands();
	if (!g_state.assetsLoaded) {
		ResolveGameDir();
		ResolveAddonDir();
		LoadNames();
		LoadChatBanks();
		unsigned int seed = 0xB07B07u;
		if (gpGlobals) seed ^= (unsigned int)(gpGlobals->time * 1000.0f) ^ (unsigned int)gpGlobals->mapname;
		seed ^= (unsigned int)(gpGlobals ? gpGlobals->maxClients : 1) * 2654435761u;
		g_state.rng.Seed(seed ? seed : 1);
		g_state.assetsLoaded = true;
	}
	ReadCvars();
	if (!g_state.autocfgDone && gpGlobals && g_state.cfg.autocfg) {
		char path[512];
		AddonJoin(path, (int)sizeof(path), "hlab.cfg");
		if (FileExistsPath(path)) {
			char execCmd[560];
			Format(execCmd, (int)sizeof(execCmd), "exec %s\n", path);
			g_engfuncs.pfnServerCommand(execCmd);
			g_state.autocfgDone = true;
		} else {
			g_state.autocfgDone = true; // nothing to exec; don't retry every frame
		}
	}
}

void ClearAllRecords()
{
	for (int i = 0; i < 64; i++)
		CleanupRecord(i);
	g_state.pickups.Free();
	g_state.noises.Free();
	g_state.thrownProps.Clear();
	memset(g_state.prevFiring, 0, sizeof(g_state.prevFiring));
	memset(g_state.prevAttack2, 0, sizeof(g_state.prevAttack2));
	memset(g_state.nextPlayerThrowAt, 0, sizeof(g_state.nextPlayerThrowAt));
}

} // namespace

// Runs inside the game DLL's pfnSpawn during map load - the only
// window where the engine permits precaching.  CGargantua::Spawn
// precaches its model/sounds/sprites; calling Spawn at runtime
// (From hlab_garg) without this crashes the server with
// "Precache can only be done in spawn functions".  One-shot.
static bool s_precacheHookLogged = false;

void OnEntitySpawnPrecache(edict_t *ent, const char *where)
{
	if (!s_precacheHookLogged) {
		s_precacheHookLogged = true;
		Log("gargantua precache hook fired via %s (ent '%s').",
		    where ? where : "?",
		    ent && !ent->free ? Sz(ent->v.classname) : "(none)");
	}
	if (g_state.bossAssetsPrecached) return;
	if (!g_engfuncs.pfnPrecacheModel || !g_engfuncs.pfnPrecacheSound) return;
	g_state.bossAssetsPrecached = true;
	static const char *const kModels[] = {
		"models/garg.mdl",
		"sprites/gargeye1.spr",
		"sprites/xbeam3.spr",
		"models/metalplategibs.mdl",
		"models/w_crowbar.mdl", // thrown-crowbar prop
	};
	for (size_t i = 0; i < sizeof(kModels) / sizeof(kModels[0]); i++)
		g_engfuncs.pfnPrecacheModel(kModels[i]);
	static const char *const kSounds[] = {
		"weapons/mine_charge.wav",
		"zombie/claw_strike1.wav", "zombie/claw_strike2.wav",
		"zombie/claw_strike3.wav",
		"garg/gar_flameoff1.wav", "garg/gar_flameon1.wav",
		"garg/gar_flamerun1.wav",
		"zombie/claw_miss1.wav", "zombie/claw_miss2.wav",
		"debris/metal4.wav", "debris/metal6.wav",
		"weapons/ric4.wav", "weapons/ric5.wav",
		"garg/gar_step1.wav", "garg/gar_step2.wav",
		"garg/gar_idle1.wav", "garg/gar_idle2.wav", "garg/gar_idle3.wav",
		"garg/gar_idle4.wav", "garg/gar_idle5.wav",
		"garg/gar_attack1.wav", "garg/gar_attack2.wav",
		"garg/gar_attack3.wav",
		"garg/gar_alert1.wav", "garg/gar_alert2.wav",
		"garg/gar_alert3.wav",
		"garg/gar_pain1.wav", "garg/gar_pain2.wav", "garg/gar_pain3.wav",
		"garg/gar_stomp1.wav",
		"garg/gar_breathe1.wav", "garg/gar_breathe2.wav",
		"garg/gar_breathe3.wav",
	};
	for (size_t i = 0; i < sizeof(kSounds) / sizeof(kSounds[0]); i++)
		g_engfuncs.pfnPrecacheSound(kSounds[i]);
	Log("gargantua assets precached for this map (via %s).",
	    where ? where : "?");
}

// Original game-DLL entry point, set by the linked glue (see header).
void (*pfnOrigClientUserInfoChanged)(edict_t *ent, char *infobuffer) = NULL;
qboolean (*pfnOrigClientConnect)(edict_t *ent, const char *name,
	const char *address, char rejectReason[128]) = NULL;
void (*pfnOrigClientPutInServer)(edict_t *ent) = NULL;
void (*pfnOrigClientKill)(edict_t *ent) = NULL;
int (*pfnOrigSpawn)(edict_t *ent) = NULL;
void (*pfnOrigKeyValue)(edict_t *ent, KeyValueData *pkvd) = NULL;
void (*pfnOrigUse)(edict_t *entUsed, edict_t *entOther) = NULL;

// ------------------------------------------------------------- logging
void Log(const char *fmt, ...)
{
	if (!g_engfuncs.pfnAlertMessage) return;
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	buf[sizeof(buf) - 1] = 0;
	g_engfuncs.pfnAlertMessage(at_logged, "[HLAB] %s\n", buf);
}

void LogDebug(const char *fmt, ...)
{
	if (!g_state.cfg.debug) return;
	if (!g_engfuncs.pfnAlertMessage) return;
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	buf[sizeof(buf) - 1] = 0;
	g_engfuncs.pfnAlertMessage(at_logged, "[HLAB] %s\n", buf);
}

// ------------------------------------------------------- hook entrypoints
void OnPluginAttach()
{
	EnsureInit();
	Log("HL Advanced Bots loaded (build " HLAB_BUILD_STAMP "). Type 'hlab_status' in the server console.");
}

void OnPluginDetach()
{
	for (int i = 1; i < 64; i++)
		if (g_bots[i]) KickRecord(g_bots[i]);
	ClearAllRecords();
}

void OnGameInit()
{
	EnsureInit();
	// NOTE: do NOT precache here.  On Valve HLDS 10211 GameInit is
	// not a loading state - precaching garg.mdl here crashes the
	// server at startup ("Precache can only be done in spawn
	// functions").  Gargantua assets are precached in the
	// map-load spawn hook and just before ServerActivate instead.
	if (gpGlobals)
		g_state.maxClients = gpGlobals->maxClients > 0 ? gpGlobals->maxClients : 32;
}

void OnServerActivate(int edictCount, int maxClients)
{
	EnsureInit();
	// The engine is still in the loading state during
	// ServerActivate, so precaching is legal here too - the
	// fallback window if the pfnSpawn hook never fired.
	OnEntitySpawnPrecache(NULL, "ServerActivate fallback");
	if (g_state.gargQueued && gpGlobals)
		g_state.gargSpawnAt = gpGlobals->time + 1.5f;
	ClearAllRecords();
	g_state.edictCount = edictCount;
	g_state.maxClients = maxClients > 0 ? maxClients : (gpGlobals ? gpGlobals->maxClients : 32);
	g_state.mapActive = true;
	g_state.firstBloodDone = false;
	g_state.gargEnt = NULL;
	g_state.nextGargCheckAt = 0.0f;
	g_state.gargRespawns = 0;
	g_state.gargCorpse = NULL;
	g_state.gargSettled = true;
	g_state.thrownProps.Clear();
	g_state.lastChatAt = -100.0f;
	ReadCvars();
	g_state.mapActivatedAt = gpGlobals->time;
	g_state.nextJoinAt = gpGlobals->time + g_state.cfg.joinDelay * 1.5f;
	BuildCurrentMapNav(false);
}

void OnServerDeactivate()
{
	// Remember how many bots were here so the next map/restart can
	// bring the same crowd back (manual mode included).
	g_state.rememberedBotCount = CountClients(true);
	g_state.gargEnt = NULL;
	g_state.bossAssetsPrecached = false; // re-precache next map load
	s_precacheHookLogged = false;
	g_state.thrownProps.Clear();
	ClearAllRecords();
	g_state.mapActive = false;
	g_state.navReady = false;
}

void OnClientPutInServer(edict_t *ent)
{
	int index = EntIndex(ent);
	if (index < 1 || index >= 64) return;
	BotRecord *rec = g_bots[index];
	if (!rec || rec->ent != ent || rec->putInServer) return;
	rec->putInServer = true;
	rec->joinedAt = gpGlobals->time;
	ApplyBotModel(*rec);
	CopyNameFromClient(*rec);
	MaybeSay(*rec, CountClients(true) <= 1 ? CH_GREET : CH_SPAWN, 0.55f);
	Log("bot \"%s\" entered slot %d", rec->name, index);
}

void OnClientDisconnect(edict_t *ent)
{
	int index = EntIndex(ent);
	if (index < 1 || index >= 64) return;
	if (g_bots[index] && g_bots[index]->ent == ent)
		CleanupRecord(index);
}
// (CopyNameFromClient is defined with the other client helpers above.)

void OnClientKill(edict_t *ent)
{
	int index = EntIndex(ent);
	if (index < 1 || index >= 64) return;
	BotRecord *rec = g_bots[index];
	if (rec && rec->ent == ent)
		MaybeSay(*rec, CH_DEATH, 0.3f);
}

bool OnClientCommand(edict_t *ent)
{
	if (!g_engfuncs.pfnCmd_Argv || !g_engfuncs.pfnClientPrintf) return false;
	const char *cmd = g_engfuncs.pfnCmd_Argv(0);
	if (!cmd) return false;
	if (StrEqualCI(cmd, "hlab_garg")) {
		// Any player can call the gargantua from their own console.
		bool ok = SpawnGargantuaEvent();
		g_engfuncs.pfnClientPrintf(ent, print_console,
			ok ? "HLAB: gargantua spawned! Everyone get it!\n"
			   : "HLAB: gargantua spawn failed (see server console).\n");
		return true;
	}
	if (StrEqualCI(cmd, "get_pos") || StrEqualCI(cmd, "hlab_getpos")) {
		// get_pos [playername|slot] - no argument reports your own
		// position; names with spaces need quotes: get_pos "John Doe".
		char arg[64];
		arg[0] = 0;
		if (g_engfuncs.pfnCmd_Argc && g_engfuncs.pfnCmd_Argc() > 1)
			StrCopy(arg, (int)sizeof(arg), g_engfuncs.pfnCmd_Argv(1));
		if (arg[0] && ArgIsGargantua(arg)) {
			char pbuf[384];
			char full[512];
			if (FormatGargPos(pbuf, (int)sizeof(pbuf)))
				Format(full, (int)sizeof(full), "HLAB get_pos: %s\n", pbuf);
			else
				Format(full, (int)sizeof(full), "HLAB get_pos: no gargantua is up.\n");
			g_engfuncs.pfnClientPrintf(ent, print_console, full);
			return true;
		}
		edict_t *target = ent;
		int idx = EntIndex(ent);
		if (arg[0]) {
			int tIdx = 0;
			edict_t *t = FindPlayerByArg(arg, &tIdx);
			if (!t) {
				char ebuf[256];
				if (tIdx < 0)
					Format(ebuf, (int)sizeof(ebuf),
						"HLAB get_pos: \"%s\" matches %d players - use exact name or slot.\n", arg, -tIdx);
				else
					Format(ebuf, (int)sizeof(ebuf),
						"HLAB get_pos: player \"%s\" not found.\n", arg);
				g_engfuncs.pfnClientPrintf(ent, print_console, ebuf);
				return true;
			}
			target = t;
			idx = tIdx;
		}
		char pbuf[384];
		FormatPlayerPos(target, idx, pbuf, (int)sizeof(pbuf));
		if (target != ent && GlobalIsClient(ent, EntIndex(ent)) &&
		    GlobalIsClient(target, idx)) {
			char full[512];
			Format(full, (int)sizeof(full), "HLAB get_pos: %s (%.0f units from you)\n",
				pbuf, Distance(ToVec(ent->v.origin), ToVec(target->v.origin)));
			g_engfuncs.pfnClientPrintf(ent, print_console, full);
		} else {
			char full[512];
			Format(full, (int)sizeof(full), "HLAB get_pos: %s\n", pbuf);
			g_engfuncs.pfnClientPrintf(ent, print_console, full);
		}
		return true;
	}
	if (!StrEqualCI(cmd, "hlab_status") && !StrEqualCI(cmd, "hlab_help"))
		return false;
	char buf[512];
	Format(buf, (int)sizeof(buf),
		"HLAB: %d bot(s) running, skill %.0f (%s). Players: get_pos <playername|slot> shows a position.\n",
		CountClients(true), EffectiveSkill(), SkillLevelName(g_state.cfg.difficulty));
	g_engfuncs.pfnClientPrintf(ent, print_console, buf);
	return true;
}

// One bot think + move.  Driven from OnStartFrame (PODBot style):
// the engine calls PlayerPreThink in the middle of physics, after
// this frame's movement was already decided, and some engine builds
// skip PreThink for fake clients entirely.  StartFrame always runs.
// Cosmetic crowbar toss: an idle crowbar bot occasionally
// right-clicks (IN_ATTACK2) and flings a spinning crowbar prop.
// The prop is a plain engine entity with the world crowbar model
// (looked up, never precached - if the map lacks the model we
// simply skip the prop), so no game spawn/precache hazards.  The
// bot keeps its own crowbar; this is pure slapstick.
bool UpdateCrowbarThrow(BotRecord &rec, const BotSense &sense, BotCmd &cmd)
{
	if (!g_state.cfg.crowbarThrow) return false;
	float now = sense.now;
	if (now < rec.crowbarThrowUntil) {
		cmd.buttons |= 0x0800; // IN_ATTACK2 (right click)
		return false;
	}
	if (sense.currentWeapon != WID_CROWBAR || cmd.engaging) return false;
	if (now < rec.nextCrowbarThrowAt) return false;
	for (int i = 0; i < sense.enemyCount; i++)
		if (sense.enemies[i].visible && sense.enemies[i].alive) return false;
	if (!g_state.rng.Chance(sense.frameDt * 0.025f)) return false; // ~every 40s idle
	rec.crowbarThrowUntil = now + 0.18f;
	rec.nextCrowbarThrowAt = now + g_state.rng.Range(18.0f, 45.0f);
	cmd.buttons |= 0x0800; // IN_ATTACK2 (right click)
	return true; // spawn the prop this frame
}

// Straight along the aim (no lobbed arc).  Damaging props are
// integrated by UpdateThrownProps (MOVETYPE_NONE so the engine does
// not fight us) and hurt on contact, credited to the thrower.
void TossCrowbarProp(edict_t *ent, bool damaging)
{
	if (!ent || ent->free || !g_engfuncs.pfnCreateEntity || !g_engfuncs.pfnModelIndex) return;
	int modelIndex = g_engfuncs.pfnModelIndex("models/w_crowbar.mdl");
	if (modelIndex <= 0) return; // not precached on this map; stay safe
	edict_t *prop = g_engfuncs.pfnCreateEntity();
	if (!prop || prop->free) return;
	Vec3 eye = EyePosOf(ent);
	Vec3 fwd = AngleVectors(ent->v.v_angle[0], ent->v.v_angle[1]);
	Vec3 org = eye + fwd * 28.0f;
	org.z -= 4.0f;
	if (g_engfuncs.pfnAllocString)
		prop->v.classname = g_engfuncs.pfnAllocString("hlab_thrown_crowbar");
	prop->v.modelindex = modelIndex;
	prop->v.movetype = MOVETYPE_NONE;
	prop->v.solid = SOLID_NOT;
	prop->v.owner = ent;
	float o[3];
	ToArr(org, o);
	if (g_engfuncs.pfnSetOrigin) g_engfuncs.pfnSetOrigin(prop, o);
	else memcpy(prop->v.origin, o, sizeof(o));
	Vec3 vel = fwd * (damaging ? 950.0f : 620.0f);
	float v[3];
	ToArr(vel, v);
	memcpy(prop->v.velocity, v, sizeof(v));
	prop->v.avelocity[0] = 0.0f;
	prop->v.avelocity[1] = 0.0f;
	prop->v.avelocity[2] = 0.0f;
	prop->v.angles[0] = 0.0f;
	prop->v.angles[1] = ent->v.v_angle[1];
	prop->v.angles[2] = 0.0f;
	ThrownProp tp;
	tp.ent = prop;
	tp.owner = ent;
	tp.damaging = damaging;
	tp.expiresAt = gpGlobals->time + (damaging ? 6.0f : 25.0f);
	g_state.thrownProps.Push(tp);
	while (g_state.thrownProps.Size() > 12) {
		edict_t *old = g_state.thrownProps[0].ent;
		if (old && !old->free && g_engfuncs.pfnRemoveEntity)
			g_engfuncs.pfnRemoveEntity(old);
		g_state.thrownProps.RemoveAt(0);
	}
	LogDebug("tossed a crowbar (slot %d, damaging=%d)", EntIndex(ent), damaging ? 1 : 0);
}

void BotThinkFrame(BotRecord &rec)
{
	if (!rec.brain || !rec.ent || rec.ent->free) return;
	if (!g_engfuncs.pfnRunPlayerMove) return;
	edict_t *ent = rec.ent;

	BotSense sense;
	BuildSense(rec, sense);
	DetectPickupGains(rec, sense);
	// Re-read gained ammo into this sense (DetectPickupGains filled rec).
	memcpy(sense.ammoGained, rec.gainedAmmo, sizeof(sense.ammoGained));
	memset(rec.gainedAmmo, 0, sizeof(rec.gainedAmmo));

	EngineBotWorld world(ent, &g_state.graph, &g_tracer);
	BotCmd cmd;
	rec.brain->Think(sense, world, cmd);
	if (sense.alive) {
		if (UpdateCrowbarThrow(rec, sense, cmd))
			TossCrowbarProp(rec.ent, true);
		ApplyCmd(rec, cmd);
	} else {
		// Dead: still feed a NEUTRAL usercmd every frame.  For fake
		// clients the game's PlayerPreThink - which plays the death
		// animation and triggers respawn - only runs inside
		// RunPlayerMove processing; skipping it freezes corpses
		// mid-animation and they never respawn.  Carry the corpse's
		// current angles untouched, no moves/buttons: the game
		// animates/owns the body, we just keep its think clock
		// ticking (like a real dead client's idle usercmds).
		float msec = Clamp(sense.frameDt * 1000.0f, 1.0f, 100.0f);
		float cur[3];
		for (int i = 0; i < 3; i++) cur[i] = rec.ent->v.v_angle[i];
		rec.lastThinkAt = sense.now;
		g_engfuncs.pfnRunPlayerMove(rec.ent, cur, 0.0f, 0.0f, 0.0f, 0, 0,
			(unsigned char)(int)msec);
	}

	// Chat reactions.
	Bot *brain = rec.brain;
	if (brain->JustSpawned()) {
		brain->ClearJustSpawned();
		MaybeSay(rec, CH_SPAWN, 0.3f);
	}
	if (brain->LastKillTime() > rec.lastKillSeen) {
		rec.lastKillSeen = brain->LastKillTime();
		float chance = brain->Params().chatChance * 0.8f;
		if (!g_state.firstBloodDone) {
			g_state.firstBloodDone = true;
			MaybeSay(rec, CH_FIRST, 0.9f);
		} else {
			MaybeSay(rec, CH_KILL, chance);
		}
	}
	// Death transition chat.
	if (rec.wasAlive && !sense.alive)
		MaybeSay(rec, CH_DEATH, 0.5f);
	rec.wasAlive = sense.alive;
}

void OnPlayerPreThink(edict_t *ent)
{
	int index = EntIndex(ent);
	if (index < 1 || index >= 64) return;
	BotRecord *rec = g_bots[index];
	if (rec && rec->ent == ent) {
		if (!rec->putInServer) rec->putInServer = true; // PreThink implies spawned
		MarkBotFlags(ent); // game spawn/respawn clears FL_FAKECLIENT; restore
		return;
	}
	// Human player: right-clicking with the crowbar out tosses a
	// crowbar too (same gag as the bots, on press edge, 1.5s cooldown).
	bool atk2 = (ent->v.button & 0x0800) != 0; // IN_ATTACK2
	bool pressed = atk2 && !g_state.prevAttack2[index];
	g_state.prevAttack2[index] = atk2;
	if (!pressed || !g_state.cfg.crowbarThrow) return;
	if (!ClientAlive(&ent->v)) return;
	if (WidFromViewModel(Sz(ent->v.viewmodel)) != WID_CROWBAR) return;
	float now = gpGlobals ? gpGlobals->time : 0.0f;
	if (now < g_state.nextPlayerThrowAt[index]) return;
	g_state.nextPlayerThrowAt[index] = now + 1.5f;
	TossCrowbarProp(ent, true);
}

void OnStartFrame()
{
	EnsureInit();
	if (!gpGlobals || !gpGlobals->time) return;
	float now = gpGlobals->time;
	ScanFiringForNoise();
	if (now >= g_state.nextManagerAt) {
		g_state.nextManagerAt = now + 0.5f;
		ManagerTick(now);
	}

	// Drive every bot that is in the game: think + RunPlayerMove,
	// once per frame (PODBot style).  Fake clients get no usercmds
	// from the engine, so without this they stand at the world
	// origin forever even after a successful PutInServer.
	if (g_state.mapActive && g_engfuncs.pfnRunPlayerMove) {
		UpdateThrownProps(now);
		UpdateGargantua(now);
		for (int i = 1; i < 64; i++) {
			BotRecord *rec = g_bots[i];
			if (!rec || !rec->putInServer || !rec->ent || rec->ent->free) continue;
			MarkBotFlags(rec->ent);
			BotThinkFrame(*rec);
		}
	}
}

} // namespace hlab
