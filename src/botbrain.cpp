// botbrain.cpp - perception memory, utility goals, combat and movement.
//
// Design notes (also see docs/ARCHITECTURE.md):
//  * Decisions (goals, weapon choice, repaths) run at ~3-8 Hz; steering
//    and aim run every frame with turn-rate caps and Gaussian aim error,
//    which is what makes the bots feel like players rather than aimbots.
//  * The brain remembers enemies: a sighting starts a reaction timer
//    (skill-scaled), losing sight leaves a decaying last-known position
//    that the bot hunts, and gunfire noise (from the adapter) creates
//    "heard" contacts inside the skill's hearing radius.
//  * Combat is weapon-aware: burst discipline for automatics, tap-fire
//    cadence for semi-autos, charge-and-release for the gauss, scope
//    discipline for the crossbow, self-damage avoidance for the RPG,
//    and grenade throws at last-known positions around corners.
#include "botbrain.h"

namespace hlab {

namespace {

float Skill01(const SkillParams &p) { return Clamp(p.skill / 100.0f, 0.0f, 1.0f); }

float ProjectileSpeed(int wid)
{
	switch (wid) {
	case WID_CROSSBOW: return 2600.0f;
	case WID_RPG: return 1300.0f;
	case WID_HORNETGUN: return 1900.0f;
	case WID_HANDGRENADE: return 700.0f;
	default: return 0.0f; // hitscan / beam
	}
}

void AnglesToPoint(const Vec3 &from, const Vec3 &to, float &outPitch, float &outYaw)
{
	outYaw = YawTo(from, to);
	outPitch = PitchTo(from, to);
}

} // namespace

Bot::Bot()
	: m_index(-1), m_serverSkill(50), m_targetIndex(-1), m_targetSlot(-1), m_engaging(false),
	  m_nextTargetSwitch(0), m_lastDamageTime(-1000), m_lastDamager(-1), m_prevHealth(100),
	  m_wasAlive(false), m_justSpawned(false), m_goal(GOAL_NONE), m_pathIndex(0),
	  m_nextDecision(0), m_nextRepath(0), m_campUntil(0), m_goalPickupKind(-1), m_goalPickupWid(WID_NONE),
	  m_stuckTimer(0), m_unstuckPhase(0), m_unstuckUntil(0),
	  m_unstuckCooldown(0), m_yawScanPhase(0), m_viewPitch(0), m_viewYaw(0),
	  m_aimErrPitch(0), m_aimErrYaw(0), m_aimErrTargetPitch(0), m_aimErrTargetYaw(0),
	  m_aimErrRefresh(0), m_mistakeUntil(0), m_bursting(false), m_burstEndsAt(0),
	  m_burstPauseEndsAt(0), m_nextShotTime(0), m_chargeStartedAt(0), m_charging(false),
	  m_firePulseUntil(0), m_prevAttack(false), m_strafeDir(1), m_strafeEndsAt(0),
	  m_lastStrafeSwitch(0), m_lastJumpTime(-10), m_lastCrouchRoll(0), m_crouchInCombat(false),
	  m_zoomUntil(0), m_throwing(false), m_throwReleaseAt(0), m_throwReturnWeapon(WID_NONE),
	  m_weaponReadyAt(0), m_desiredWeapon(-1), m_nextWeaponThink(0),
	  m_prevWeaponsMask(0), m_lastKillVictim(-1), m_lastKillTime(-1000), m_killedBy(-1),
	  m_lastFireTime(-1000), m_lastFiredTarget(-1), m_now(0), m_viewInit(false),
	  m_pendingWeaponSwitch(-1), m_jumpCheckIndex(-1), m_jumpApproved(false), m_campYaw(0)
{
	m_name[0] = 0;
	m_goalPos = Vec3(0, 0, 0);
	m_lastPathPos = Vec3(0, 0, 0);
	m_stuckRefPos = Vec3(0, 0, 0);
	memset(m_ammoEst, 0, sizeof(m_ammoEst));
	memset(&m_personality, 0, sizeof(m_personality));
	memset(&m_params, 0, sizeof(m_params));
}

Bot::~Bot() {}

void Bot::Init(int clientIndex, const char *name, float serverSkill, Rng &rngForPersonality)
{
	m_index = clientIndex;
	StrCopy(m_name, (int)sizeof(m_name), name ? name : "bot");
	m_personality = GeneratePersonality(rngForPersonality, serverSkill);
	m_rng.Seed(((unsigned int)rngForPersonality.Next()) ^ (unsigned int)(clientIndex * 2654435761u) ^
		(unsigned int)(m_now * 1000.0f) ^ 0x51AB33u);
	SetServerSkill(serverSkill);
}

void Bot::SetServerSkill(float serverSkill)
{
	m_serverSkill = Clamp(serverSkill, 0.0f, 100.0f);
	float effective = Clamp(m_serverSkill + m_personality.skillOffset, 0.0f, 100.0f);
	m_params = SkillForScore(effective);
}

void Bot::ResetForSpawn(const BotSense &sense)
{
	for (int i = 0; i < 16; i++)
		m_memory[i] = EnemyMemory();
	m_memoryCount = 0;
	m_targetIndex = -1;
	m_targetSlot = -1;
	m_engaging = false;
	m_goal = GOAL_NONE;
	m_goalPickupKind = -1;
	m_goalPickupWid = WID_NONE;
	m_path.Clear();
	m_pathIndex = 0;
	m_campUntil = 0;
	m_bursting = false;
	m_charging = false;
	m_throwing = false;
	m_prevAttack = false;
	m_desiredWeapon = -1;
	m_pendingWeaponSwitch = -1;
	m_weaponReadyAt = sense.now;
	memset(m_ammoEst, 0, sizeof(m_ammoEst));
	m_prevWeaponsMask = 0;
	m_viewPitch = sense.viewPitch;
	m_viewYaw = sense.viewYaw;
	m_viewInit = true;
	m_aimErrPitch = m_aimErrYaw = 0;
	m_aimErrTargetPitch = m_aimErrTargetYaw = 0;
	m_nextDecision = sense.now;
	m_unstuckPhase = 0;
	m_doorWaitUntil = 0.0f;
	m_doorNextPulseAt = 0.0f;
	m_stuckTimer = 0;
	m_prevHealth = sense.health;
	m_justSpawned = true;
}

int Bot::MemorySlotFor(int clientIndex)
{
	for (int i = 0; i < 16; i++)
		if (m_memory[i].index == clientIndex)
			return i;
	// Free slot: empty, or the stalest non-visible memory.
	int slot = -1;
	float stalest = 1e18f;
	for (int i = 0; i < 16; i++) {
		if (m_memory[i].index < 0) { slot = i; break; }
		if (!m_memory[i].visibleNow && m_now - m_memory[i].lastSeenTime > stalest) {
			stalest = m_now - m_memory[i].lastSeenTime;
			slot = i;
		}
	}
	if (slot < 0) slot = 0;
	m_memory[slot] = EnemyMemory();
	m_memory[slot].index = clientIndex;
	return slot;
}

void Bot::UpdateAmmoBelief(const BotSense &sense)
{
	for (int i = 0; i < AP_COUNT; i++) {
		if (sense.ammoGained[i] > 0) {
			m_ammoEst[i] += sense.ammoGained[i];
			if (m_ammoEst[i] > 250.0f) m_ammoEst[i] = 250.0f;
		}
	}
	int gainedMask = sense.weaponsMask & ~m_prevWeaponsMask;
	for (int w = WID_CROWBAR; w < WID_COUNT; w++) {
		if (!(gainedMask & (1 << w))) continue;
		int pool = GetWeaponInfo(w)->ammoPool;
		if (pool >= 0 && m_ammoEst[pool] < 1.0f)
			m_ammoEst[pool] = DefaultAmmoGrant(pool) * 0.7f;
	}
	m_prevWeaponsMask = sense.weaponsMask;
}

void Bot::UpdateMemory(const BotSense &sense)
{
	for (int i = 0; i < sense.enemyCount; i++) {
		const EnemySense &e = sense.enemies[i];
		if (e.index < 0) continue;
		int slot = MemorySlotFor(e.index);
		EnemyMemory &mem = m_memory[slot];

		// Kill credit: enemy transitioned alive -> dead while we fired.
		if (mem.health > 0.0f && (e.health <= 0.0f || !e.alive) &&
			m_lastFiredTarget == e.index && m_now - m_lastFireTime < 3.0f) {
			m_lastKillVictim = e.index;
			m_lastKillTime = m_now;
		}

		if (e.visible && e.alive) {
			bool newEpisode = !mem.visibleNow || (m_now - mem.lastSeenTime > 0.6f);
			mem.lastPos = e.pos;
			mem.lastEyePos = e.eyePos;
			mem.lastVel = e.velocity;
			mem.lastSeenTime = m_now;
			mem.health = e.health;
			mem.weapon = e.weapon;
			if (newEpisode) {
				mem.firstSeenTime = m_now;
				float distFactor = 1.0f + Clamp(e.dist / 6000.0f, 0.0f, 0.35f);
				float react = m_params.reactionTime * (0.85f + 0.3f * m_rng.Float()) * distFactor;
				mem.reactedAt = m_now + react;
				mem.reacted = false;
				mem.mistakeRolled = false;
				mem.grenadeRolled = false;
			}
			mem.visibleNow = true;
			if (m_now >= mem.reactedAt) mem.reacted = true;
		} else {
			mem.visibleNow = false;
			if (!e.alive) mem.health = 0;
		}
	}
	// Expire memories of players who left / long-gone contacts.
	for (int i = 0; i < 16; i++) {
		EnemyMemory &mem = m_memory[i];
		if (mem.index >= 0 && !mem.visibleNow && m_now - mem.lastSeenTime > 45.0f)
			mem = EnemyMemory();
	}
}

void Bot::UpdateHearing(const BotSense &sense)
{
	for (int i = 0; i < sense.noiseCount; i++) {
		const NoiseSense &n = sense.noises[i];
		if (n.sourceIndex == m_index || n.sourceIndex < 0) continue;
		if (m_now - n.time > 0.45f) continue;
		float radius = m_params.hearingRadius * (0.45f + 0.55f * Clamp(n.loudness, 0.0f, 1.0f));
		if (Distance(sense.pos, n.pos) > radius) continue;
		int slot = MemorySlotFor(n.sourceIndex);
		EnemyMemory &mem = m_memory[slot];
		if (mem.visibleNow) continue;
		if (m_now - mem.lastSeenTime < 0.35f && mem.health > 0) continue; // already fresh
		mem.lastPos = n.pos;
		mem.lastEyePos = Vec3(n.pos.x, n.pos.y, n.pos.z + 64.0f);
		mem.lastVel = Vec3(0, 0, 0);
		mem.lastSeenTime = m_now;
		// Heard-but-unseen stays "warm" a little longer than a glimpse.
	}
}

void Bot::FaceToward(float targetPitch, float targetYaw, float dt, bool slowTurn)
{
	float rate = m_params.turnRate * (slowTurn ? 0.5f : 1.0f);
	float maxDelta = rate * dt;
	if (maxDelta < 0.01f) maxDelta = 0.01f;
	m_viewYaw = TurnToward(m_viewYaw, targetYaw, maxDelta);
	m_viewPitch = TurnToward(m_viewPitch, Clamp(targetPitch, -88.0f, 88.0f), maxDelta * 0.8f);
}

void Bot::AimAtPoint(const Vec3 &point, const BotSense &sense, float dt)
{
	// Refresh the random aim-error target periodically; the *current*
	// error relaxes toward it while tracking (aimRecovery), which
	// produces the classic human settle-onto-target curve.
	if (m_now >= m_aimErrRefresh) {
		float distFactor = Clamp(Distance(sense.eyePos, point) / 600.0f, 0.55f, 2.4f);
		float sigma = m_params.aimErrorDeg * distFactor;
		m_aimErrTargetYaw = m_rng.GaussianClamped(2.5f) * sigma * 0.8f;
		m_aimErrTargetPitch = m_rng.GaussianClamped(2.5f) * sigma * 0.55f;
		m_aimErrRefresh = m_now + m_rng.Range(0.16f, 0.4f);
	}
	float k = 1.0f - (float)exp(-(double)(m_params.aimRecovery * dt));
	m_aimErrYaw += (m_aimErrTargetYaw - m_aimErrYaw) * k;
	m_aimErrPitch += (m_aimErrTargetPitch - m_aimErrPitch) * k;

	float pitch, yaw;
	AnglesToPoint(sense.eyePos, point, pitch, yaw);
	float mistakeMult = (m_now < m_mistakeUntil) ? 3.0f : 1.0f;
	FaceToward(pitch + m_aimErrPitch * mistakeMult, WrapAngle(yaw + m_aimErrYaw * mistakeMult), dt, false);
}

void Bot::SetPathGoal(const BotSense &sense, IBotWorld &world, const Vec3 &goalPos, int goalType)
{
	m_goal = goalType;
	m_goalPos = goalPos;
	m_path.Clear();
	m_pathIndex = 0;
	float dist = Distance(sense.pos, goalPos);
	bool ok = false;
	if (dist > 70.0f)
		ok = world.FindPath(sense.pos, goalPos, m_path, m_now);
	if (ok) {
		m_pathIndex = m_path.Size() > 0 ? 1 : 0; // path[0] is "here"
	} else {
		m_path.Clear();
	}
	m_nextRepath = m_now + m_rng.Range(2.5f, 5.0f);
}

// Gargantuas shrug off bullets in the game DLL (99% resist; only
// blast/energy/crush/mortar damage them).  While one is up, bots
// prefer weapons that actually hurt it and hunt for them.
static bool WeaponHurtsGarg(int wid)
{
	return wid == WID_RPG || wid == WID_GAUSS || wid == WID_EGON;
}

void Bot::DecideGoal(const BotSense &sense, IBotWorld &world, bool force)
{
	(void)force;
	if (m_engaging) {
		m_goal = GOAL_COMBAT;
		m_nextDecision = m_now + 0.3f;
		return;
	}
	float aggression = Clamp(m_personality.aggression + m_params.aggressionBonus, 0.0f, 1.0f);
	float caution = Clamp(m_personality.caution + m_params.cautionBonus, 0.0f, 1.0f);

	// -- healing -------------------------------------------------------
	float retreatAt = m_params.retreatHealth + caution * 22.0f - 8.0f;
	if (sense.health <= retreatAt && sense.health < 100.0f) {
		int best = -1;
		float bestScore = -1e9f;
		for (int i = 0; i < sense.pickupCount; i++) {
			const PickupSense &p = sense.pickups[i];
			if (p.kind != IP_HEALTH || p.taken) continue;
			float score = p.value - p.dist * 0.05f;
			if (score > bestScore) { bestScore = score; best = i; }
		}
		if (best >= 0) {
			SetPathGoal(sense, world, sense.pickups[best].pos, GOAL_HEAL);
			m_nextDecision = m_now + 0.6f;
			return;
		}
	}

	// -- better weapon ---------------------------------------------------
	// -- gargantua hunt -------------------------------------------------
	// While a gargantua is up, everyone goes for it: path to its last
	// known position even without line of sight (engagement takes
	// over once visible).  The adapter also withholds other players
	// from sense entirely, so bots ignore each other until it dies.
	if (sense.gargActive && m_targetIndex != 0) {
		SetPathGoal(sense, world, sense.gargPos, GOAL_HUNT);
		m_nextDecision = m_now + 0.8f;
		return;
	}

	float ownedBest = 0;
	bool hasUsableGun = false; // owned non-crowbar weapon with ammo
	for (int w = WID_CROWBAR; w < WID_COUNT; w++) {
		if (!(sense.weaponsMask & (1 << w))) continue;
		const WeaponInfo *wi = GetWeaponInfo(w);
		if (wi->ammoPool >= 0 && m_ammoEst[wi->ammoPool] <= 0) continue;
		if (w != WID_CROWBAR &&
		    (!sense.gargActive || WeaponHurtsGarg(w)))
			hasUsableGun = true;
		if (wi->scoreBase > ownedBest) ownedBest = wi->scoreBase;
	}
	{
		int best = -1;
		float bestScore = -1e9f;
		for (int i = 0; i < sense.pickupCount; i++) {
			const PickupSense &p = sense.pickups[i];
			if ((p.kind != IP_WEAPON && p.kind != IP_GRENADE) || p.taken) continue;
			const WeaponInfo *wi = GetWeaponInfo(p.wid);
			// No usable gun (unarmed, or every gun dry): any weapon
			// pickup beats exploring - go and find one, often.
			float needScore = hasUsableGun ? ownedBest + 8.0f : -1000.0f;
			if (!wi || wi->scoreBase <= needScore) continue;
			float score = wi->scoreBase * 1.3f - p.dist * 0.035f;
			if (p.wid == m_personality.favouriteWeapon) score += 45.0f;
			if (score > bestScore) { bestScore = score; best = i; }
		}
		if (best >= 0 && (bestScore > 8.0f || !hasUsableGun)) {
			m_goalPickupKind = sense.pickups[best].kind;
			m_goalPickupWid = sense.pickups[best].wid;
			SetPathGoal(sense, world, sense.pickups[best].pos, GOAL_PICKUP);
			m_nextDecision = m_now + 0.7f;
			return;
		}
	}

	// -- ammo for an empty/low gun ------------------------------------
	// Gun in hand low: top it up.  No usable gun at all: chase ammo
	// for any owned-but-dry gun (often quicker than finding a whole
	// new weapon when the map has none spare).
	{
		bool wantPool[AP_COUNT];
		memset(wantPool, 0, sizeof(wantPool));
		bool anyWant = false;
		if (!hasUsableGun) {
			for (int w = WID_GLOCK; w < WID_COUNT; w++) {
				if (!(sense.weaponsMask & (1 << w))) continue;
				if (sense.gargActive && !WeaponHurtsGarg(w)) continue;
				int pool = GetWeaponInfo(w)->ammoPool;
				if (pool >= 0 && m_ammoEst[pool] < 4.0f) { wantPool[pool] = true; anyWant = true; }
			}
		} else if (sense.currentWeapon != WID_NONE) {
			int pool = GetWeaponInfo(sense.currentWeapon)->ammoPool;
			if (pool >= 0 && m_ammoEst[pool] < 4.0f) { wantPool[pool] = true; anyWant = true; }
		}
		if (anyWant) {
			int best = -1;
			float bestScore = -1e9f;
			for (int i = 0; i < sense.pickupCount; i++) {
				const PickupSense &p = sense.pickups[i];
				if (p.kind != IP_AMMO || p.taken || p.ammoPool < 0 || !wantPool[p.ammoPool]) continue;
				float score = p.value - p.dist * 0.04f;
				if (score > bestScore) { bestScore = score; best = i; }
			}
			if (best >= 0 && bestScore > 0) {
				SetPathGoal(sense, world, sense.pickups[best].pos, GOAL_PICKUP);
				m_nextDecision = m_now + 0.7f;
				return;
			}
		}
	}

	// -- camping (cautious personalities with a healthy bot) ------------
	bool enemyRecent = false;
	for (int i = 0; i < 16; i++)
		if (m_memory[i].index >= 0 && m_memory[i].health > 0 && m_now - m_memory[i].lastSeenTime < 5.0f)
			enemyRecent = true;
	if (!enemyRecent && sense.health > 55.0f &&
		m_rng.Float() < m_personality.camping * (0.10f + 0.20f * caution)) {
		int best = -1;
		float bestScore = -1e9f;
		for (int i = 0; i < sense.pickupCount; i++) {
			const PickupSense &p = sense.pickups[i];
			if (p.kind != IP_CAMP || p.taken) continue;
			float score = p.value - p.dist * 0.03f;
			if (score > bestScore) { bestScore = score; best = i; }
		}
		if (best >= 0 && bestScore > 0) {
			SetPathGoal(sense, world, sense.pickups[best].pos, GOAL_CAMP);
			m_nextDecision = m_now + 1.2f;
			return;
		}
	}

	// -- hunt a remembered contact ---------------------------------------
	{
		int bestSlot = -1;
		float bestAge = 1e9f;
		for (int i = 0; i < 16; i++) {
			const EnemyMemory &mem = m_memory[i];
			if (mem.index < 0 || mem.health <= 0) continue;
			float age = m_now - mem.lastSeenTime;
			if (age > m_params.hearingMemory * (0.6f + aggression)) continue;
			if (age < bestAge) { bestAge = age; bestSlot = i; }
		}
		if (bestSlot >= 0) {
			Vec3 targetPos = m_memory[bestSlot].lastPos + m_memory[bestSlot].lastVel * Clamp(bestAge, 0.0f, 1.5f);
			SetPathGoal(sense, world, targetPos, GOAL_HUNT);
			m_nextDecision = m_now + 0.5f;
			return;
		}
	}

	// -- explore -----------------------------------------------------------
	{
		float minDist = 700.0f + m_personality.curiosity * 1400.0f;
		int node = world.RandomFarNode(m_rng, sense.pos, minDist);
		if (node >= 0) {
			SetPathGoal(sense, world, world.NodePos(node), GOAL_EXPLORE);
		} else {
			m_goal = GOAL_EXPLORE;
			m_goalPos = sense.pos;
		}
		m_nextDecision = m_now + m_rng.Range(1.0f, 2.2f);
	}
}

int Bot::BestWeaponForRange(float dist, const BotSense &sense) const
{
	int best = WID_CROWBAR;
	float bestScore = -1e9f;
	for (int w = WID_CROWBAR; w < WID_COUNT; w++) {
		if (!(sense.weaponsMask & (1 << w))) continue;
		const WeaponInfo *wi = GetWeaponInfo(w);
		if (w == WID_HANDGRENADE || w == WID_SATCHEL || w == WID_TRIPMINE) continue;
		// Bullets just ricochet off a gargantua: only blast/energy
		// weapons (plus crowbar as last resort) while one is up.
		if (sense.gargActive && w != WID_CROWBAR && !WeaponHurtsGarg(w)) continue;
		if (wi->ammoPool >= 0 && m_ammoEst[wi->ammoPool] <= 0.0f) continue;
		float score = wi->scoreBase;
		if (dist > 0.0f) {
			if (dist < wi->idealMinRange) {
				float f = wi->idealMinRange > 1.0f ? dist / wi->idealMinRange : 1.0f;
				score *= Clamp(f, 0.10f, 1.0f);
				if (dist < wi->selfDangerRadius) score *= 0.02f; // rpg/gauss suicide range
			} else if (dist > wi->idealMaxRange) {
				float over = (dist - wi->idealMaxRange) / (wi->idealMaxRange * 0.9f + 300.0f);
				score *= Clamp(1.0f - over, 0.10f, 1.0f);
			}
		}
		if (w == m_personality.favouriteWeapon) score *= 1.18f;
		if (w == WID_GAUSS && dist > 250.0f && dist < 1500.0f &&
			m_ammoEst[AP_URANIUM] > 8.0f)
			score *= 1.12f;
		if (wi->ammoPool >= 0 && m_ammoEst[wi->ammoPool] < 3.0f) score *= 0.45f;
		if (score > bestScore) { bestScore = score; best = w; }
	}
	return best;
}

void Bot::ChooseWeapon(const BotSense &sense, float engagementDist, bool hasTarget)
{
	// Dry gun in hand: react NOW, don't wait out the regular 0.35s
	// weapon think.  Switch to the best owned weapon that still has
	// believed ammo; BestWeaponForRange returns the crowbar when
	// every gun is dry, so the bot never sits clicking an empty gun.
	if (!m_throwing && sense.currentWeapon != WID_NONE &&
		sense.currentWeapon != WID_CROWBAR) {
		int pool = GetWeaponInfo(sense.currentWeapon)->ammoPool;
		if (pool >= 0 && m_ammoEst[pool] <= 0.05f) {
			int want = BestWeaponForRange(hasTarget ? engagementDist : -1.0f, sense);
			if (want != sense.currentWeapon &&
				(m_desiredWeapon != want || m_pendingWeaponSwitch != want)) {
				m_desiredWeapon = want;
				m_pendingWeaponSwitch = want;
				m_weaponReadyAt = m_now + m_params.weaponSwitchDelay * 0.7f;
				m_charging = false;
				m_bursting = false;
			}
		}
	}
	// Desired gun went dry while switching: forget it, re-pick below.
	if (m_desiredWeapon >= 0 && m_desiredWeapon != sense.currentWeapon) {
		int dpool = GetWeaponInfo(m_desiredWeapon)->ammoPool;
		if (dpool >= 0 && m_ammoEst[dpool] <= 0.05f) {
			m_desiredWeapon = -1;
			m_pendingWeaponSwitch = -1;
		}
	}
	if (m_now < m_nextWeaponThink) return;
	m_nextWeaponThink = m_now + 0.35f;
	if (m_throwing) return;
	int want = BestWeaponForRange(hasTarget ? engagementDist : -1.0f, sense);
	if (want == sense.currentWeapon) {
		m_desiredWeapon = want;
		m_pendingWeaponSwitch = -1;
		return;
	}
	// Switch previously requested but the viewmodel never changed
	// (weapon not actually carried, mod variant quirk): reissue once
	// the ready deadline has well passed instead of deadlocking.
	if (want == m_desiredWeapon && m_pendingWeaponSwitch < 0 &&
		m_now > m_weaponReadyAt + 1.0f) {
		m_pendingWeaponSwitch = want;
		m_weaponReadyAt = m_now + m_params.weaponSwitchDelay * m_rng.Range(0.7f, 1.3f);
		return;
	}
	if (want != m_desiredWeapon) {
		m_desiredWeapon = want;
		m_pendingWeaponSwitch = want;
		m_weaponReadyAt = m_now + m_params.weaponSwitchDelay * m_rng.Range(0.7f, 1.3f);
		m_charging = false;
		m_bursting = false;
	}
}

void Bot::RegisterShotFired(int wid)
{
	int pool = GetWeaponInfo(wid)->ammoPool;
	if (pool >= 0) {
		m_ammoEst[pool] -= 1.0f;
		if (m_ammoEst[pool] < 0) m_ammoEst[pool] = 0;
	}
	m_lastFireTime = m_now;
	m_lastFiredTarget = m_targetIndex;
}

bool Bot::FollowPath(const BotSense &sense, IBotWorld &world, BotCmd &out)
{
	(void)world;
	if (m_path.Empty()) return false;

	// Advance past reached points (ladder points need 3D proximity).
	while (m_pathIndex < m_path.Size()) {
		const PathPoint &pp = m_path[m_pathIndex];
		bool ladder = (pp.edgeFlags & EF_LADDER) != 0;
		float d = ladder ? Distance(sense.pos, pp.pos) : Distance2D(sense.pos, pp.pos);
		float arriveR = ladder ? 55.0f : 42.0f;
		if (d > arriveR) break;
		m_pathIndex++;
	}
	if (m_pathIndex >= m_path.Size()) {
		m_path.Clear();
		m_pathIndex = 0;
		return true; // arrived
	}

	const PathPoint &target = m_path[m_pathIndex];
	// Look ahead one point on plain segments for smoother steering.
	Vec3 aimPos = target.pos;
	bool special = (target.edgeFlags & (EF_JUMP | EF_FALL | EF_LADDER)) != 0;
	if (!special && m_pathIndex + 1 < m_path.Size() &&
		!(m_path[m_pathIndex + 1].edgeFlags & (EF_JUMP | EF_FALL | EF_LADDER)) &&
		Distance2D(sense.pos, target.pos) < 120.0f)
		aimPos = m_path[m_pathIndex + 1].pos;

	float desiredYaw = YawTo(sense.pos, aimPos);
	float desiredPitch = 0.0f;
	float distTo = Distance2D(sense.pos, aimPos);
	if (distTo > 30.0f)
		desiredPitch = Clamp(PitchTo(sense.pos, aimPos), -30.0f, 40.0f);
	if (special && (target.edgeFlags & EF_LADDER)) {
		desiredPitch = (aimPos.z > sense.pos.z + 20.0f) ? -52.0f : 52.0f;
	}
	FaceToward(desiredPitch, desiredYaw, sense.frameDt, true);

	float yawDiff = AngleDiff(desiredYaw, m_viewYaw);
	float diffRad = yawDiff * kDegToRad;
	out.forwardMove = Clamp((float)cos((double)diffRad), -1.0f, 1.0f);
	// GoldSrc sidemove is positive-to-the-right; a target on our right
	// has negative yawDiff (yaw grows counter-clockwise), hence the sign.
	out.sideMove = Clamp(-(float)sin((double)diffRad), -1.0f, 1.0f);
	if (target.edgeFlags & EF_LADDER) {
		out.forwardMove = 1.0f;
		out.sideMove = 0.0f;
	}
	// Slow down arriving at a camp spot so bots settle in instead of orbiting.
	if (m_goal == GOAL_CAMP && m_pathIndex >= m_path.Size() - 1) {
		out.forwardMove *= 0.45f;
		out.sideMove *= 0.45f;
	}

	// Jump the special edges (rolled once per segment by jumpSkill).
	if ((target.edgeFlags & EF_JUMP) && sense.onGround) {
		if (m_jumpCheckIndex != m_pathIndex) {
			m_jumpCheckIndex = m_pathIndex;
			m_jumpApproved = m_rng.Float() < (0.30f + 0.70f * m_params.jumpSkill);
		}
		if (m_jumpApproved && distTo < 95.0f && m_now - m_lastJumpTime > 0.4f) {
			out.buttons |= 0x0002; // IN_JUMP
			m_lastJumpTime = m_now;
		}
	}
	if ((target.edgeFlags & EF_CROUCH) && distTo < 140.0f)
		out.buttons |= 0x0004; // IN_DUCK
	if (sense.inWater && sense.onGround == false && m_now - m_lastJumpTime > 0.7f) {
		out.buttons |= 0x0002; // swim up
		m_lastJumpTime = m_now;
	}
	return false;
}

void Bot::CombatMove(const BotSense &sense, const EnemySense &target, BotCmd &out)
{
	float dist = target.dist > 0 ? target.dist : Distance(sense.pos, target.pos);
	int wid = sense.currentWeapon != WID_NONE ? sense.currentWeapon : m_desiredWeapon;
	const WeaponInfo *wi = GetWeaponInfo(wid);
	float aggression = Clamp(m_personality.aggression + m_params.aggressionBonus, 0.0f, 1.0f);

	if (m_now >= m_strafeEndsAt) {
		m_lastStrafeSwitch = m_now;
		if (m_strafeEndsAt > 0 && m_rng.Float() < 0.82f)
			m_strafeDir = -m_strafeDir;
		else if (m_rng.Chance(0.5f))
			m_strafeDir = (m_rng.Float() < 0.5f) ? -1 : 1;
		m_strafeEndsAt = m_now + m_rng.Range(m_params.strafeSwitchMin, m_params.strafeSwitchMax);
		if (m_rng.Float() < m_params.jumpInCombat && sense.onGround &&
			m_now - m_lastJumpTime > 0.8f) {
			out.buttons |= 0x0002; // IN_JUMP
			m_lastJumpTime = m_now;
		}
		if (m_rng.Float() < m_params.crouchCombat) {
			m_crouchInCombat = true;
			m_lastCrouchRoll = m_now;
		} else {
			m_crouchInCombat = false;
		}
	}

	if (wid == WID_CROWBAR) {
		out.forwardMove = 0.95f; // rush with the crowbar out
		out.sideMove = 0.35f * (float)m_strafeDir;
	} else {
		float idealMin = wi ? wi->idealMinRange : 250.0f;
		float idealMax = wi ? wi->idealMaxRange : 900.0f;
		if (dist < idealMin * 0.85f)
			out.forwardMove = -(0.75f - 0.45f * aggression); // backpedal, less if angry
		else if (idealMax > 0 && dist > idealMax * 1.05f)
			out.forwardMove = 0.85f; // close the distance
		else
			out.forwardMove = 0.12f;
		out.sideMove = (float)m_strafeDir * (0.35f + 0.60f * m_params.strafeFrequency);
	}
	if (m_crouchInCombat && dist > 380.0f && m_now - m_lastCrouchRoll < 2.2f)
		out.buttons |= 0x0004; // IN_DUCK
	if (sense.inWater && m_now - m_lastJumpTime > 0.7f) {
		out.buttons |= 0x0002;
		m_lastJumpTime = m_now;
	}
}

void Bot::CombatFire(const BotSense &sense, const EnemySense &memPosPos,
	const EnemySense *liveTarget, BotCmd &out)
{
	const int wid = sense.currentWeapon != WID_NONE ? sense.currentWeapon : m_desiredWeapon;
	const WeaponInfo *wi = GetWeaponInfo(wid);
	const bool hasLive = liveTarget != NULL;

	// -- grenade throw in progress ------------------------------------
	if (m_throwing) {
		float pitch = -38.0f, yaw = YawTo(sense.eyePos, memPosPos.pos);
		FaceToward(pitch, yaw, sense.frameDt, false);
		if (wid == WID_HANDGRENADE) {
			if (m_now < m_throwReleaseAt) {
				out.buttons |= 0x0001; // IN_ATTACK (cooking)
			} else {
				m_throwing = false;
				RegisterShotFired(WID_HANDGRENADE);
				m_desiredWeapon = -1;
				m_nextWeaponThink = 0;
				if (m_throwReturnWeapon >= 0 && m_throwReturnWeapon != WID_HANDGRENADE) {
					m_pendingWeaponSwitch = m_throwReturnWeapon;
					m_weaponReadyAt = m_now + m_params.weaponSwitchDelay * 0.7f;
				}
			}
		}
		return;
	}

	if (!hasLive) {
		// Maybe lob a grenade at the last-known position.
		if (m_targetSlot >= 0) {
			EnemyMemory &mem = m_memory[m_targetSlot];
			float age = m_now - mem.lastSeenTime;
			float dist = Distance(sense.pos, mem.lastPos);
			bool haveNade = (sense.weaponsMask & (1 << WID_HANDGRENADE)) &&
				m_ammoEst[AP_GRENADES] > 0;
			if (!mem.grenadeRolled && haveNade && age < 2.5f &&
				dist > 330.0f && dist < 1500.0f &&
				sense.currentWeapon != WID_RPG) {
				mem.grenadeRolled = true;
				if (m_rng.Float() < m_params.grenadeSkill) {
					m_throwing = true;
					m_throwReturnWeapon = sense.currentWeapon;
					m_pendingWeaponSwitch = WID_HANDGRENADE;
					m_throwReleaseAt = m_now + m_rng.Range(0.9f, 1.7f);
					m_weaponReadyAt = m_now + m_params.weaponSwitchDelay;
					return;
				}
			}
		}
		return;
	}

	if (wid == WID_NONE || m_now < m_weaponReadyAt) return;
	if (m_desiredWeapon >= 0 && wid != m_desiredWeapon) return; // still switching

	const EnemySense &target = *liveTarget;
	float dist = target.dist > 0 ? target.dist : Distance(sense.eyePos, target.eyePos);

	// -- aim ------------------------------------------------------------
	float leadTime = 0.0f;
	float projSpeed = ProjectileSpeed(wid);
	if (projSpeed > 0.0f)
		leadTime = dist / projSpeed * m_params.leadSkill * wi->leadFactor;
	Vec3 aimPoint = target.eyePos;
	aimPoint.z += m_personality.aimStyle * 7.0f - 6.0f; // centre-mass low .. head high
	aimPoint += target.velocity * leadTime;
	// No leading at point-blank: prediction just adds noise there.
	if (dist < 160.0f) aimPoint = target.eyePos;
	AimAtPoint(aimPoint, sense, sense.frameDt);

	// Alignment of the *un-errored* desired direction with our view.
	float wantPitch, wantYaw;
	AnglesToPoint(sense.eyePos, aimPoint, wantPitch, wantYaw);
	float alignErr = (float)fabs((double)AngleDiff(wantYaw, m_viewYaw));
	float alignErrP = (float)fabs((double)(wantPitch - m_viewPitch));
	if (alignErrP > alignErr) alignErr = alignErrP;
	float skill01 = Skill01(m_params);
	float fireGate = Lerp(26.0f, 7.0f, skill01); // recruits spray, elites wait for the sight picture
	bool aligned = alignErr < fireGate;
	bool mistakeActive = m_now < m_mistakeUntil;
	if (mistakeActive) aligned = false;

	// -- zoom for long-range crossbow -----------------------------------
	if (wid == WID_CROSSBOW && dist > 650.0f && m_now < m_zoomUntil + 0.5f)
		out.buttons |= 0x0800; // IN_ATTACK2

	const float refireScale = Lerp(1.5f, 0.85f, skill01);

	switch (wi->fireClass) {
	case FC_MELEE:
		if (aligned && dist < 125.0f)
			out.buttons |= 0x0001;
		break;

	case FC_AUTO: {
		bool wantFire = aligned && m_now >= m_nextShotTime;
		if (wantFire && !m_bursting) {
			m_bursting = true;
			m_burstEndsAt = m_now + m_rng.Range(m_params.burstMin, m_params.burstMax);
		}
		if (m_bursting && (m_now >= m_burstEndsAt || !aligned)) {
			m_bursting = false;
			m_burstPauseEndsAt = m_now + m_rng.Range(m_params.burstPauseMin, m_params.burstPauseMax);
		}
		if (m_bursting && m_now >= m_nextShotTime) {
			out.buttons |= 0x0001;
			m_nextShotTime = m_now + wi->refireTime * refireScale;
			RegisterShotFired(wid);
			m_aimErrTargetYaw += m_rng.Gaussian() * 0.12f; // recoil bloom
		}
		break;
	}

	case FC_SEMI:
		if (aligned && m_now >= m_nextShotTime) {
			// RPG discipline: only long, clear shots.
			if (wid == WID_RPG && dist < 720.0f) break;
			out.buttons |= 0x0001;
			m_firePulseUntil = m_now + 0.06f;
			m_nextShotTime = m_now + wi->refireTime * refireScale;
			RegisterShotFired(wid);
			if (wid == WID_MAGNUM || wid == WID_SHOTGUN)
				m_aimErrPitch += 0.5f; // muzzle climb kick
			if (wid == WID_RPG) {
				m_desiredWeapon = -1; // re-evaluate after firing a rocket
				m_nextWeaponThink = 0;
			}
		}
		break;

	case FC_CHARGE: {
		// Gauss: charge time scales with competence; release slightly
		// early on purpose at low skill (weaker shots, human timing).
		// The release frame deliberately drops IN_ATTACK - a held
		// button would just keep charging and eventually overload.
		float chargeTime = Lerp(0.45f, 1.05f, m_params.chargeSkill);
		if (!m_charging) {
			if (aligned && dist > wi->selfDangerRadius + 60.0f && m_now >= m_nextShotTime) {
				m_charging = true;
				m_chargeStartedAt = m_now;
				out.buttons |= 0x0001;
			}
		} else {
			float heldFor = m_now - m_chargeStartedAt;
			bool overcharged = heldFor > chargeTime + 0.55f;
			if ((heldFor >= chargeTime && aligned) || overcharged || !aligned) {
				m_charging = false;
				m_nextShotTime = m_now + 0.3f; // cooldown covers the release frame
				RegisterShotFired(wid);
				m_aimErrTargetYaw += m_rng.Gaussian() * 0.3f;
			} else {
				out.buttons |= 0x0001; // keep charging
			}
		}
		break;
	}

	case FC_THROW:
		// Handled by the throwing state machine above.
		break;

	case FC_PLACE:
		// Satchel/tripmine untouched in direct firefights.
		break;
	}
	(void)memPosPos;
}

int Bot::UpdateStuck(const BotSense &sense, IBotWorld &world, bool wantMove)
{
	if (m_unstuckPhase > 0 && m_now < m_unstuckUntil)
		return m_unstuckPhase;
	// Phase expired: keep m_unstuckPhase as the cycle counter (0..3) so
	// the next recovery starts from the *next* manoeuvre, not phase 1.
	if (!wantMove || !sense.alive || !sense.onGround) {
		m_stuckRefPos = sense.pos;
		m_stuckTimer = 0;
		return 0;
	}
	float moved = Distance2D(sense.pos, m_stuckRefPos);
	if (moved > 30.0f) {
		m_stuckRefPos = sense.pos;
		m_stuckTimer = 0;
		return 0;
	}
	m_stuckTimer += sense.frameDt;
	float limit = Lerp(1.05f, 0.55f, m_params.obstacleSkill);
	if (m_stuckTimer < limit || m_now < m_unstuckCooldown)
		return 0;

	// Cycle: jump-left, jump-right, back off + remember the bad edge.
	m_unstuckPhase = (m_unstuckPhase % 3) + 1;
	if (m_unstuckPhase == 1 && m_rng.Float() < 0.3f)
		m_unstuckPhase = m_rng.Chance(0.5f) ? 2 : 3;
	m_unstuckUntil = m_now + Lerp(1.15f, 0.5f, m_params.obstacleSkill) *
		(m_unstuckPhase == 3 ? 1.4f : 1.0f);
	m_unstuckCooldown = m_now + 1.2f;
	m_stuckTimer = 0;
	m_stuckRefPos = sense.pos;
	if (m_unstuckPhase == 3) {
		Vec3 ahead = sense.pos + AngleVectors(m_viewPitch, m_viewYaw) * 70.0f;
		world.BlockEdgeNear(sense.pos, ahead, m_now + 8.0f);
		m_path.Clear();
		m_nextDecision = m_now + 0.15f;
	}
	return m_unstuckPhase;
}

void Bot::Think(const BotSense &sense, IBotWorld &world, BotCmd &out)
{
	out = BotCmd();
	m_now = sense.now;
	const float now = sense.now;
	const float dt = sense.frameDt > 0 ? sense.frameDt : 0.01f;

	if (!sense.alive) {
		if (m_wasAlive) {
			m_killedBy = sense.lastDamager;
			m_wasAlive = false;
			m_engaging = false;
			m_goal = GOAL_NONE;
		}
		return;
	}
	if (!m_wasAlive)
		ResetForSpawn(sense);
	m_wasAlive = true;
	if (!m_viewInit) {
		m_viewPitch = sense.viewPitch;
		m_viewYaw = sense.viewYaw;
		m_viewInit = true;
	}

	UpdateAmmoBelief(sense);

	// Damage bookkeeping (sense.lastDamager filled by the adapter).
	if (sense.health < m_prevHealth - 1.0f) {
		m_lastDamageTime = now;
		if (sense.lastDamager >= 0)
			m_lastDamager = sense.lastDamager;
	}
	m_prevHealth = sense.health;

	UpdateMemory(sense);
	UpdateHearing(sense);

	// -- target selection ---------------------------------------------
	const EnemySense *liveTarget = NULL;
	int liveSlot = -1;
	float bestScore = 1e18f;
	int bestEnemy = -1;
	float fwdPitch = m_viewPitch, fwdYaw = m_viewYaw;
	Vec3 fwd = AngleVectors(fwdPitch, fwdYaw);
	float halfFov = m_params.fovDeg * 0.5f;
	for (int i = 0; i < sense.enemyCount; i++) {
		const EnemySense &e = sense.enemies[i];
		if (!e.alive || e.index < 0) continue;
		int slot = MemorySlotFor(e.index);
		EnemyMemory &mem = m_memory[slot];
		// Reaction gate for fresh sightings.
		bool reactedNow = mem.visibleNow && (now >= mem.reactedAt || mem.reacted);
		(void)reactedNow;
		if (!e.visible) continue;
		Vec3 to = Normalize(e.eyePos - sense.eyePos);
		float angle = (float)acos((double)Clamp(Dot(fwd, to), -1.0f, 1.0f)) * kRadToDeg;
		// Gargantua (index 0) is always a valid target - bots
		// turn to it even from behind instead of ignoring it.
		bool inFov = angle <= halfFov || e.dist < 280.0f ||
			e.index == m_targetIndex || e.index == 0;
		if (!inFov) continue;
		float score = e.dist;
		if (e.firing) score -= 180.0f;
		if (e.index == m_lastDamager && now - m_lastDamageTime < 3.0f) score -= 320.0f;
		if (e.index == m_targetIndex) score -= 60.0f; // hysteresis
		if (score < bestScore) {
			bestScore = score;
			bestEnemy = e.index;
			liveSlot = slot;
		}
	}
	// Adopt / switch target (with a switch cooldown so bots don't snap
	// between two enemies like a radar lock).
	bool canSwitch = now >= m_nextTargetSwitch;
	if (bestEnemy >= 0 && (m_targetIndex < 0 || bestEnemy != m_targetIndex)) {
		if (canSwitch || m_targetIndex < 0) {
			m_targetIndex = bestEnemy;
			m_targetSlot = liveSlot;
			m_nextTargetSwitch = now + Lerp(0.9f, 0.3f, Skill01(m_params)) * m_rng.Range(0.8f, 1.3f);
			m_bursting = false;
			m_charging = false;
			// Aim kick + a chance of a human "mistake" on the switch.
			m_aimErrYaw += m_rng.GaussianClamped(2.0f) * m_params.aimErrorDeg * 0.9f;
			m_aimErrPitch += m_rng.GaussianClamped(2.0f) * m_params.aimErrorDeg * 0.6f;
			m_aimErrRefresh = 0;
			EnemyMemory &mem = m_memory[liveSlot];
			if (!mem.mistakeRolled) {
				mem.mistakeRolled = true;
				if (m_rng.Float() < m_params.mistakeChance)
					m_mistakeUntil = now + m_rng.Range(0.35f, 0.9f);
			}
			m_nextDecision = 0;
		}
	}
	// Resolve the live target pointer for this frame.
	for (int i = 0; i < sense.enemyCount; i++) {
		const EnemySense &e = sense.enemies[i];
		if (e.index == m_targetIndex && e.alive) {
			// Only engage visibly and after the reaction delay.
			if (e.visible) {
				int slot = MemorySlotFor(e.index);
				if (now >= m_memory[slot].reactedAt || m_memory[slot].reacted) {
					liveTarget = &e;
					liveSlot = slot;
				}
			}
			break;
		}
	}
	EnemySense memSnapshot;
	memSnapshot.index = m_targetIndex;
	if (m_targetSlot >= 0 && m_targetSlot < 16 && m_memory[m_targetSlot].index == m_targetIndex) {
		memSnapshot.pos = m_memory[m_targetSlot].lastPos;
		memSnapshot.eyePos = m_memory[m_targetSlot].lastEyePos;
		memSnapshot.velocity = m_memory[m_targetSlot].lastVel;
	} else if (liveTarget) {
		memSnapshot = *liveTarget;
	}
	m_engaging = liveTarget != NULL;

	// -- goals ----------------------------------------------------------
	if (m_engaging) {
		m_goal = GOAL_COMBAT;
		m_path.Clear();
	} else if (now >= m_nextDecision) {
		DecideGoal(sense, world, true);
	} else if (m_goal == GOAL_HUNT && m_targetSlot >= 0) {
		// Keep chasing the contact point as it moves.
		if (Distance2D(sense.pos, m_goalPos) > 240.0f && now >= m_nextRepath) {
			DecideGoal(sense, world, true);
		}
	}

	// -- weapon choice ----------------------------------------------------
	ChooseWeapon(sense, liveTarget ? liveTarget->dist : 0.0f, liveTarget != NULL);
	if (m_pendingWeaponSwitch >= 0) {
		int wid = m_pendingWeaponSwitch;
		if (wid != sense.currentWeapon) {
			StrCopy(out.weaponCmd, (int)sizeof(out.weaponCmd), GetWeaponInfo(wid)->consoleCmd);
		} else {
			m_weaponReadyAt = now + m_params.weaponSwitchDelay * 0.5f;
		}
		if (sense.currentWeapon == wid || now > m_weaponReadyAt + 0.6f)
			m_pendingWeaponSwitch = -1;
	}

	// -- movement + fire --------------------------------------------------
	bool wantMove = false;
	if (liveTarget) {
		CombatMove(sense, *liveTarget, out);
		CombatFire(sense, memSnapshot, liveTarget, out);
		wantMove = (out.forwardMove != 0.0f || out.sideMove != 0.0f);
	} else {
		// Throwing happens without a visible target.
		CombatFire(sense, memSnapshot, NULL, out);
		bool arrived = false;
		if (!m_path.Empty()) {
			bool wasPath = true;
			arrived = FollowPath(sense, world, out);
			wantMove = wasPath && (out.forwardMove != 0.0f || out.sideMove != 0.0f);
		} else if (m_goal == GOAL_CAMP && Distance2D(sense.pos, m_goalPos) < 60.0f) {
			arrived = true;
		} else if (!m_throwing && m_goal != GOAL_NONE && m_goal != GOAL_COMBAT) {
			// Direct steering fallback (no path baked / unreachable node).
			float d = Distance2D(sense.pos, m_goalPos);
			if (d > 55.0f) {
				float yaw = YawTo(sense.pos, m_goalPos);
				FaceToward(0.0f, yaw, dt, true);
				out.forwardMove = 0.9f;
				wantMove = true;
			} else {
				arrived = true;
			}
		}

		if (arrived) {
			if (m_goal == GOAL_CAMP) {
				if (m_campUntil == 0.0f) {
					m_campUntil = now + m_rng.Range(m_params.campsDurationMin, m_params.campsDurationMax) *
						(0.5f + m_personality.camping);
					m_campYaw = m_viewYaw;
				}
				if (now < m_campUntil) {
					// Settled in: crouch sometimes, sweep the view.
					m_yawScanPhase += dt;
					float scan = (float)sin((double)(m_yawScanPhase * 0.45f)) * 55.0f;
					FaceToward(2.0f, m_campYaw + scan, dt, true);
					if (m_personality.caution > 0.55f && Distance2D(sense.pos, m_goalPos) < 40.0f)
						out.buttons |= 0x0004; // IN_DUCK while camping cautiously
					out.forwardMove = 0.0f;
					out.sideMove = 0.0f;
					wantMove = false;
				} else {
					m_campUntil = 0.0f;
					m_nextDecision = now;
				}
			} else {
				m_campUntil = 0.0f;
				m_nextDecision = now;
			}
		}
	}

	// -- doors ------------------------------------------------------------
	// A closed door/gate ahead: stop on OUR side at close range,
	// face it, and pulse +use until it opens.  (The old stuck
	// recovery backed away while mashing use, which flips
	// rotating doors to swing the wrong way.)
	if (!liveTarget && wantMove && sense.doorAhead &&
	    Distance(sense.pos, sense.doorPos) < 200.0f) {
		if (m_doorWaitUntil <= 0.0f) {
			m_doorWaitUntil = now + 3.0f;
			m_doorNextPulseAt = 0.0f;
		}
		if (now < m_doorWaitUntil) {
			wantMove = false;
			out.forwardMove = 0.0f;
			out.sideMove = 0.0f;
			float doorPitch, doorYaw;
			AnglesToPoint(sense.eyePos, sense.doorPos + Vec3(0, 0, 10.0f),
			              doorPitch, doorYaw);
			FaceToward(doorPitch, doorYaw, dt, true);
			if (now >= m_doorNextPulseAt) {
				out.buttons |= 0x0020; // IN_USE pulse
				m_doorNextPulseAt = now + 0.45f;
			}
		} else {
			// Door never opened: treat the doorway as blocked,
			// drop the path and replan around it.
			m_doorWaitUntil = 0.0f;
			Vec3 ahead = sense.pos + AngleVectors(m_viewPitch, m_viewYaw) * 70.0f;
			world.BlockEdgeNear(sense.pos, ahead, m_now + 8.0f);
			m_path.Clear();
			m_nextDecision = m_now + 0.15f;
		}
	} else if (!sense.doorAhead) {
		m_doorWaitUntil = 0.0f;
	}

	// -- stuck recovery overrides -----------------------------------------
	int unstuck = UpdateStuck(sense, world, wantMove && !liveTarget);
	if (unstuck == 1) { // jump + strafe left
		out.forwardMove = 0.75f;
		out.sideMove = -0.85f;
		out.buttons |= 0x0002;
	} else if (unstuck == 2) { // jump + strafe right
		out.forwardMove = 0.75f;
		out.sideMove = 0.85f;
		out.buttons |= 0x0002;
	} else if (unstuck == 3) { // back off and replan (doors: see above)
		out.forwardMove = -0.8f;
		out.sideMove = 0.3f;
		out.buttons |= 0x0002; // IN_JUMP
	}

	// Semi-auto fire pulse width: keep IN_ATTACK held briefly, then let
	// go so the engine registers a fresh press next shot.
	if (m_firePulseUntil > 0.0f) {
		if (now < m_firePulseUntil)
			out.buttons |= 0x0001;
		else
			m_firePulseUntil = 0.0f;
	}
	m_prevAttack = (out.buttons & 0x0001) != 0;

	out.viewAngles = Vec3(m_viewPitch, m_viewYaw, 0.0f);
	out.targetIndex = m_targetIndex;
	out.engaging = m_engaging;
}

} // namespace hlab
