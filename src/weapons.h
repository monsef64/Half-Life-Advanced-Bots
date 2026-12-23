// weapons.h - Half-Life Deathmatch weapon knowledge shared by the bot
// brain and the engine adapter.
//
// Wid values are *internal*.  The adapter translates between them and
// three outside views:
//   * pev->weapons bitmask (HL_WEAPON_* bits in const.h),
//   * pev->viewmodel path ("models/v_mp5.mdl" ...),
//   * the client console command ("weapon_mp5" ...).
//
// Range / behaviour data describes how a competent human uses each gun
// in HLDM: preferred engagement distances, shot cadence, whether the
// weapon is fired in bursts, charged (gauss), scoped (crossbow) or is
// better kept for close quarters.
#ifndef HLAB_WEAPONS_H
#define HLAB_WEAPONS_H

#include "hlab_util.h"

namespace hlab {

enum Wid {
	WID_NONE = 0,
	WID_CROWBAR,
	WID_GLOCK,
	WID_MAGNUM,     // .357
	WID_MP5,
	WID_SHOTGUN,
	WID_CROSSBOW,
	WID_RPG,
	WID_GAUSS,
	WID_EGON,
	WID_HORNETGUN,
	WID_SATCHEL,
	WID_TRIPMINE,
	WID_HANDGRENADE,
	WID_COUNT
};

enum FireClass {
	FC_MELEE,      // hold to swing repeatedly
	FC_AUTO,       // hold for continuous fire (mp5, egon, hornet)
	FC_SEMI,       // tap per shot (glock semi, magnum, shotgun pump)
	FC_CHARGE,     // hold to charge then release (gauss)
	FC_THROW,      // lobbed projectile with cook time (grenades)
	FC_PLACE       // placed explosives (satchel / tripmine)
};

struct WeaponInfo {
	const char *consoleCmd;  // "weapon_mp5"
	const char *viewModelTag;// substring of pev->viewmodel, e.g. "v_mp5"
	const char *displayName; // "MP5"
	int ammoPool;            // index into the bot's ammo estimate table
	FireClass fireClass;
	float idealMinRange;     // preferred engagement band (GoldSrc units)
	float idealMaxRange;
	float refireTime;        // min seconds between shots
	float leadFactor;        // projectile lead applied by skilled bots
	float selfDangerRadius;  // don't fire closer than this (rpg, satchel)
	float scoreBase;         // intrinsic desirability when choosing a weapon
};

enum AmmoPool {
	AP_9MM = 0,   // glock + mp5
	AP_BUCKSHOT,
	AP_357,
	AP_BOLTS,
	AP_ROCKETS,
	AP_URANIUM,   // gauss + egon share uranium cells
	AP_HORNETS,
	AP_SATCHELS,
	AP_TRIPMINES,
	AP_GRENADES,
	AP_COUNT
};

// Indexed by Wid.  Ammo pools are *estimated* by the brain (a metamod
// plugin cannot read a player's exact ammo), refreshed when the bot
// walks over a known ammo pickup.
inline const WeaponInfo *GetWeaponInfo(int wid)
{
	static const WeaponInfo kTable[WID_COUNT] = {
		// NONE
		{ "", "", "none", -1, FC_MELEE, 0, 0, 0, 0, 0, -1000.0f },
		// CROWBAR
		{ "weapon_crowbar", "v_crowbar", "Crowbar", -1, FC_MELEE, 0, 90, 0.45f, 0.0f, 0, 10.0f },
		// GLOCK
		{ "weapon_glock", "v_glock", "Glock", AP_9MM, FC_SEMI, 120, 900, 0.22f, 0.25f, 0, 30.0f },
		// .357 MAGNUM
		{ "weapon_357", "v_357", ".357 Magnum", AP_357, FC_SEMI, 250, 1600, 0.55f, 0.35f, 0, 55.0f },
		// MP5
		{ "weapon_mp5", "v_mp5", "MP5", AP_9MM, FC_AUTO, 200, 1400, 0.075f, 0.3f, 0, 70.0f },
		// SHOTGUN
		{ "weapon_shotgun", "v_shotgun", "Shotgun", AP_BUCKSHOT, FC_SEMI, 0, 450, 0.85f, 0.1f, 0, 60.0f },
		// CROSSBOW
		{ "weapon_crossbow", "v_crossbow", "Crossbow", AP_BOLTS, FC_SEMI, 400, 2600, 1.1f, 0.65f, 160, 65.0f },
		// RPG
		{ "weapon_rpg", "v_rpg", "RPG", AP_ROCKETS, FC_SEMI, 700, 3000, 1.0f, 0.7f, 650, 75.0f },
		// GAUSS
		{ "weapon_gauss", "v_gauss", "Gauss Cannon", AP_URANIUM, FC_CHARGE, 150, 1800, 0.3f, 0.45f, 120, 80.0f },
		// EGON
		{ "weapon_egon", "v_egon", "Tau Cannon (Egon)", AP_URANIUM, FC_AUTO, 100, 800, 0.05f, 0.35f, 0, 72.0f },
		// HORNET GUN
		{ "weapon_hornetgun", "v_hornet", "Hornet Gun", AP_HORNETS, FC_AUTO, 150, 1000, 0.12f, 0.55f, 0, 45.0f },
		// SATCHEL
		{ "weapon_satchel", "v_satchel", "Satchel Charge", AP_SATCHELS, FC_PLACE, 80, 700, 0.4f, 0.3f, 320, 35.0f },
		// TRIPMINE
		{ "weapon_tripmine", "v_trip", "Tripmine", AP_TRIPMINES, FC_PLACE, 40, 400, 0.4f, 0.0f, 200, 25.0f },
		// HAND GRENADE
		{ "weapon_handgrenade", "v_grenade", "Hand Grenade", AP_GRENADES, FC_THROW, 300, 1400, 0.5f, 0.5f, 260, 50.0f },
	};
	if (wid < 0 || wid >= WID_COUNT) return &kTable[WID_NONE];
	return &kTable[wid];
}

// Map a viewmodel path ("models/v_mp5.mdl") to a Wid; WID_NONE if unknown.
inline int WidFromViewModel(const char *viewModel)
{
	if (!viewModel || !*viewModel) return WID_NONE;
	for (int w = WID_CROWBAR; w < WID_COUNT; w++) {
		const WeaponInfo *wi = GetWeaponInfo(w);
		if (wi->viewModelTag[0] && StrContainsCI(viewModel, wi->viewModelTag))
			return w;
	}
	return WID_NONE;
}

inline int WidFromConsoleCmd(const char *cmd)
{
	if (!cmd) return WID_NONE;
	for (int w = WID_CROWBAR; w < WID_COUNT; w++)
		if (StrEqualCI(cmd, GetWeaponInfo(w)->consoleCmd)) return w;
	return WID_NONE;
}

// Rough ammo granted by one standard HLDM pickup of each pool, used to
// refresh the brain's ammo estimates when it walks over an ammo box.
inline float DefaultAmmoGrant(int ammoPool)
{
	switch (ammoPool) {
	case AP_9MM: return 30.0f;
	case AP_BUCKSHOT: return 8.0f;
	case AP_357: return 6.0f;
	case AP_BOLTS: return 5.0f;
	case AP_ROCKETS: return 3.0f;
	case AP_URANIUM: return 20.0f;
	case AP_HORNETS: return 8.0f;
	case AP_SATCHELS: return 2.0f;
	case AP_TRIPMINES: return 2.0f;
	case AP_GRENADES: return 3.0f;
	default: return 0.0f;
	}
}

} // namespace hlab

#endif // HLAB_WEAPONS_H
