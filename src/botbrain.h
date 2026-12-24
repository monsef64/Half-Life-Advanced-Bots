// botbrain.h - the bot brain: perception memory, goal selection,
// combat tactics and humanised movement.  Engine-free by design: the
// metamod adapter (engine_bot.cpp) fills a BotSense snapshot each frame
// and applies the returned BotCmd via RunPlayerMove + client commands.
// IBotWorld abstracts pathfinding/LOS so tests can drive the brain
// against a synthetic world.
#ifndef HLAB_BOTBRAIN_H
#define HLAB_BOTBRAIN_H

#include "hlab_util.h"
#include "navgraph.h"
#include "skill.h"
#include "weapons.h"

namespace hlab {

enum BotGoal {
	GOAL_NONE = 0,
	GOAL_HUNT,     // chase a remembered enemy position
	GOAL_PICKUP,   // go for a weapon/ammo/armour pickup
	GOAL_HEAL,     // go for health
	GOAL_CAMP,     // hold a spot
	GOAL_EXPLORE,  // roam the map
	GOAL_COMBAT    // engaged with a visible enemy (movement = combat dance)
};

struct EnemySense {
	int index;       // client index (1..maxClients), -1 = none
	Vec3 pos;        // origin (feet)
	Vec3 eyePos;
	Vec3 velocity;
	bool visible;    // LOS this tick (adapter-computed, staggered)
	bool firing;
	int weapon;      // Wid
	float dist;      // eye-to-eye distance this tick
	float health;    // adapter-reported health (brain treats as estimate)
	bool alive;
	EnemySense() : index(-1), visible(false), firing(false), weapon(WID_NONE), dist(0), health(100), alive(false) {}
};

struct NoiseSense {
	Vec3 pos;
	float time;
	float loudness; // 0..1
	int sourceIndex;
	NoiseSense() : time(0), loudness(0), sourceIndex(-1) {}
};

struct PickupSense {
	Vec3 pos;
	int kind;      // InterestKind
	int wid;
	int ammoPool;
	float value;
	float dist;    // filled by adapter
	int node;
	bool taken;
	PickupSense() : kind(IP_WEAPON), wid(0), ammoPool(-1), value(0), dist(0), node(-1), taken(false) {}
};

struct BotSense {
	float now;
	float frameDt;
	Vec3 pos;
	Vec3 velocity;
	Vec3 eyePos;
	float health;
	float armor;
	int weaponsMask;    // bit (1<<Wid) per owned weapon
	int currentWeapon;  // Wid from viewmodel, WID_NONE if unknown
	bool alive;
	bool onGround;
	bool ducked;
	bool inWater;
	float viewPitch, viewYaw;
	EnemySense enemies[16];
	int enemyCount;
	NoiseSense noises[8];
	int noiseCount;
	PickupSense pickups[24];
	int pickupCount;
	float ammoGained[AP_COUNT]; // ammo picked up this tick (adapter-detected)
	float lastDamageTime;       // time of last damage taken, -1000 if never
	int lastDamager;            // client index, -1 if unknown
	bool gargActive;            // a gargantua is up (adapter-filled)
	Vec3 gargPos;               // its last known position
	bool doorAhead;             // closed door/gate in our face (adapter-filled)
	Vec3 doorPos;               // its hit point
	BotSense() : now(0), frameDt(0.01f), health(100), armor(0), weaponsMask(0),
		currentWeapon(WID_NONE), alive(false), onGround(false), ducked(false),
		inWater(false), viewPitch(0), viewYaw(0), enemyCount(0), noiseCount(0),
		lastDamageTime(-1000.0f), lastDamager(-1), gargActive(false), gargPos(),
		doorAhead(false), doorPos()
	{
		memset(ammoGained, 0, sizeof(ammoGained));
	}
};

struct BotCmd {
	Vec3 viewAngles;        // x=pitch, y=yaw, z=roll (GoldSrc convention)
	float forwardMove;      // -1..1 (adapter scales to cmd units)
	float sideMove;         // -1..1, + = right
	unsigned short buttons; // IN_* bits
	unsigned char impulse;
	char weaponCmd[24];     // console command to execute, "" = none
	char sayText[96];       // chat line to say, "" = none
	int targetIndex;        // currently engaged enemy client index or -1
	bool engaging;
	BotCmd() : forwardMove(0), sideMove(0), buttons(0), impulse(0), targetIndex(-1), engaging(false)
	{
		weaponCmd[0] = 0;
		sayText[0] = 0;
	}
};

struct IBotWorld {
	virtual ~IBotWorld() {}
	// Path (smoothed) from->to as PathPoints.  false when unreachable.
	virtual bool FindPath(const Vec3 &from, const Vec3 &to, Vec<PathPoint> &out, float now) = 0;
	virtual int NearestNode(const Vec3 &pos, float maxDist) const = 0;
	virtual int RandomFarNode(Rng &rng, const Vec3 &from, float minDist) const = 0;
	virtual Vec3 NodePos(int node) const = 0;
	// Report that the edge between two positions is impassable right now
	// (stuck detection).  Implementations map points to node ids.
	virtual void BlockEdgeNear(const Vec3 &a, const Vec3 &b, float until) = 0;
	virtual bool LosClear(const Vec3 &a, const Vec3 &b) const = 0;
};

class Bot {
public:
	Bot();
	~Bot();

	void Init(int clientIndex, const char *name, float serverSkill, Rng &rngForPersonality);
	// Server difficulty changed: recompute effective parameters live.
	void SetServerSkill(float serverSkill);

	// Advance the brain one frame.  Returns commands for the adapter.
	void Think(const BotSense &sense, IBotWorld &world, BotCmd &out);

	int ClientIndex() const { return m_index; }
	const char *Name() const { return m_name; }
	int Goal() const { return m_goal; }
	int TargetIndex() const { return m_targetIndex; }
	bool Engaging() const { return m_engaging; }
	float EffectiveSkill() const { return m_params.skill; }
	const Personality &GetPersonality() const { return m_personality; }
	const SkillParams &Params() const { return m_params; }
	bool IsAliveSeen() const { return m_wasAlive; }
	float LastDamageTime() const { return m_lastDamageTime; }
	int LastDamager() const { return m_lastDamager; }
	bool JustSpawned() const { return m_justSpawned; }
	void ClearJustSpawned() { m_justSpawned = false; }
	// Adapter-side chat hooks watch these.
	int LastKillVictim() const { return m_lastKillVictim; }
	float LastKillTime() const { return m_lastKillTime; }
	int KilledByIndex() const { return m_killedBy; }

private:
	struct EnemyMemory {
		int index;
		Vec3 lastPos;
		Vec3 lastEyePos;
		Vec3 lastVel;
		float lastSeenTime;   // last visible time
		float firstSeenTime;  // when current visibility episode began
		float health;
		int weapon;
		bool visibleNow;
		bool reacted;         // reaction delay elapsed for this sighting
		float reactedAt;
		bool mistakeRolled;
		bool grenadeRolled;
		EnemyMemory() : index(-1), lastSeenTime(-1000), firstSeenTime(-1000), health(100),
			weapon(WID_NONE), visibleNow(false), reacted(false), reactedAt(0),
			mistakeRolled(false), grenadeRolled(false) {}
	};

	void ResetForSpawn(const BotSense &sense);
	void UpdateMemory(const BotSense &sense);
	void UpdateHearing(const BotSense &sense);
	int MemorySlotFor(int clientIndex);
	void DecideGoal(const BotSense &sense, IBotWorld &world, bool force);
	void SetPathGoal(const BotSense &sense, IBotWorld &world, const Vec3 &goalPos, int goalType);
	bool FollowPath(const BotSense &sense, IBotWorld &world, BotCmd &out);
	void CombatMove(const BotSense &sense, const EnemySense &target, BotCmd &out);
	void CombatFire(const BotSense &sense, const EnemySense &targetMemoryPos,
		const EnemySense *liveTarget, BotCmd &out);
	void ChooseWeapon(const BotSense &sense, float engagementDist, bool hasTarget);
	int BestWeaponForRange(float dist, const BotSense &sense) const;
	void FaceToward(float targetPitch, float targetYaw, float dt, bool slowTurn);
	void AimAtPoint(const Vec3 &point, const BotSense &sense, float dt);
	int UpdateStuck(const BotSense &sense, IBotWorld &world, bool wantMove); // 0..3 phase
	void UpdateAmmoBelief(const BotSense &sense);
	void RegisterShotFired(int wid);

	// ---- identity / static personality
	int m_index;
	char m_name[32];
	Personality m_personality;
	SkillParams m_params;
	float m_serverSkill;
	Rng m_rng;

	// ---- perception
	EnemyMemory m_memory[16];
	int m_memoryCount;
	int m_targetIndex;      // client index of current target, -1 none
	int m_targetSlot;       // slot into m_memory, -1 none
	bool m_engaging;
	float m_nextTargetSwitch; // earliest time to switch targets
	float m_lastDamageTime;
	int m_lastDamager;
	float m_prevHealth;
	bool m_wasAlive;
	bool m_justSpawned;

	// ---- goals / pathing
	int m_goal;
	Vec3 m_goalPos;
	Vec<PathPoint> m_path;
	int m_pathIndex;
	float m_nextDecision;
	float m_nextRepath;
	float m_campUntil;
	int m_goalPickupKind;
	int m_goalPickupWid;
	Vec3 m_lastPathPos;
	Vec3 m_stuckRefPos;
	float m_stuckTimer;
	int m_unstuckPhase;     // 0 none, 1 jump-left, 2 jump-right, 3 back+turn
	float m_doorWaitUntil;    // door interaction deadline (0 = inactive)
	float m_doorNextPulseAt;  // next +use pulse while waiting at a door
	float m_unstuckUntil;
	float m_unstuckCooldown;
	float m_yawScanPhase;

	// ---- view / aim
	float m_viewPitch, m_viewYaw;
	float m_aimErrPitch, m_aimErrYaw;
	float m_aimErrTargetPitch, m_aimErrTargetYaw;
	float m_aimErrRefresh;
	float m_mistakeUntil;

	// ---- combat state
	bool m_bursting;
	float m_burstEndsAt;
	float m_burstPauseEndsAt;
	float m_nextShotTime;
	float m_chargeStartedAt;
	bool m_charging;
	float m_firePulseUntil;
	bool m_prevAttack;
	int m_strafeDir;
	float m_strafeEndsAt;
	float m_lastStrafeSwitch;
	float m_lastJumpTime;
	float m_lastCrouchRoll;
	bool m_crouchInCombat;
	float m_zoomUntil;
	bool m_throwing;
	float m_throwReleaseAt;
	int m_throwReturnWeapon;
	float m_weaponReadyAt;
	int m_desiredWeapon;
	float m_nextWeaponThink;

	// ---- ammo belief
	float m_ammoEst[AP_COUNT];
	int m_prevWeaponsMask;
	int m_lastKillVictim;
	float m_lastKillTime;
	int m_killedBy;
	float m_lastFireTime;
	int m_lastFiredTarget;
	float m_now;
	bool m_viewInit;
	int m_pendingWeaponSwitch; // Wid to (re)issue a switch command for, -1 none
	int m_jumpCheckIndex;      // path index the jump@@roll belongs to
	bool m_jumpApproved;
	float m_campYaw;
};

} // namespace hlab

#endif // HLAB_BOTBRAIN_H
