// skill.cpp - interpolation across the five difficulty anchors.
#include "skill.h"
#include "weapons.h"

namespace hlab {

namespace {

// Anchors at skill scores 8 / 28 / 50 / 75 / 95.
struct Anchor {
	float score;
	SkillParams p;
};

const Anchor kAnchors[SKILL_LEVEL_COUNT] = {
	{ 8.0f, {
		// first day with a mouse: slow reactions, wild aim, barely strafes, gets stuck, rarely retreats in time.
		8.0f, 0.95f, 5.2f, 1.2f, 130.0f, 75.0f, 380.0f,
		0.8f, 2.2f, 0.5f, 1.4f,
		0.05f, 1.4f, 2.6f, 0.0f, 0.05f,
		0.15f, 0.25f, 0.05f, 0.08f, 0.28f,
		0.45f, 3.0f, 8.0f, -0.2f, 0.25f, 0.6f,
		0.45f, 0.05f, 40.0f, 5.0f, 0.3f,
	} },
	{ 28.0f, {
		// casual player: notices things late, sprays in bursts, simple movement.
		28.0f, 0.62f, 3.4f, 1.8f, 200.0f, 95.0f, 650.0f,
		0.7f, 1.6f, 0.4f, 1.1f,
		0.2f, 1.0f, 2.0f, 0.08f, 0.15f,
		0.35f, 0.45f, 0.15f, 0.15f, 0.18f,
		0.55f, 3.2f, 8.0f, -0.1f, 0.15f, 0.8f,
		0.35f, 0.12f, 32.0f, 8.0f, 0.5f,
	} },
	{ 50.0f, {
		// a decent pub player: solid aim, uses strafing, heals, picks up better weapons.
		50.0f, 0.4f, 2.1f, 2.6f, 300.0f, 120.0f, 950.0f,
		0.6f, 1.3f, 0.3f, 0.9f,
		0.45f, 0.7f, 1.5f, 0.18f, 0.3f,
		0.55f, 0.65f, 0.3f, 0.3f, 0.1f,
		0.5f, 4.5f, 12.0f, 0.0f, 0.0f, 1.0f,
		0.25f, 0.2f, 25.0f, 12.0f, 0.7f,
	} },
	{ 75.0f, {
		// strong competitive player: fast reactions, disciplined bursts, grenades around corners.
		75.0f, 0.24f, 1.25f, 3.6f, 420.0f, 150.0f, 1250.0f,
		0.5f, 1.1f, 0.25f, 0.75f,
		0.7f, 0.5f, 1.2f, 0.32f, 0.5f,
		0.75f, 0.85f, 0.5f, 0.55f, 0.05f,
		0.45f, 3.2f, 16.0f, 0.1f, -0.1f, 1.1f,
		0.18f, 0.35f, 18.0f, 16.0f, 0.88f,
	} },
	{ 95.0f, {
		// tournament-level play, still humanised with reaction floors and turn-rate caps to stay beatable.
		95.0f, 0.15f, 0.7f, 4.8f, 540.0f, 175.0f, 1500.0f,
		0.45f, 0.95f, 0.2f, 0.65f,
		0.9f, 0.4f, 1.0f, 0.45f, 0.65f,
		0.92f, 0.97f, 0.68f, 0.75f, 0.02f,
		0.42f, 2.4f, 12.0f, 0.18f, -0.18f, 1.15f,
		0.12f, 0.5f, 12.0f, 20.0f, 0.97f,
	} },
};

float LerpField(float a, float b, float t) { return a + (b - a) * t; }

SkillParams LerpParams(const SkillParams &a, const SkillParams &b, float t)
{
	SkillParams r;
	r.skill = LerpField(a.skill, b.skill, t);
	r.reactionTime = LerpField(a.reactionTime, b.reactionTime, t);
	r.aimErrorDeg = LerpField(a.aimErrorDeg, b.aimErrorDeg, t);
	r.aimRecovery = LerpField(a.aimRecovery, b.aimRecovery, t);
	r.turnRate = LerpField(a.turnRate, b.turnRate, t);
	r.fovDeg = LerpField(a.fovDeg, b.fovDeg, t);
	r.hearingRadius = LerpField(a.hearingRadius, b.hearingRadius, t);
	r.burstMin = LerpField(a.burstMin, b.burstMin, t);
	r.burstMax = LerpField(a.burstMax, b.burstMax, t);
	r.burstPauseMin = LerpField(a.burstPauseMin, b.burstPauseMin, t);
	r.burstPauseMax = LerpField(a.burstPauseMax, b.burstPauseMax, t);
	r.strafeFrequency = LerpField(a.strafeFrequency, b.strafeFrequency, t);
	r.strafeSwitchMin = LerpField(a.strafeSwitchMin, b.strafeSwitchMin, t);
	r.strafeSwitchMax = LerpField(a.strafeSwitchMax, b.strafeSwitchMax, t);
	r.jumpInCombat = LerpField(a.jumpInCombat, b.jumpInCombat, t);
	r.crouchCombat = LerpField(a.crouchCombat, b.crouchCombat, t);
	r.jumpSkill = LerpField(a.jumpSkill, b.jumpSkill, t);
	r.obstacleSkill = LerpField(a.obstacleSkill, b.obstacleSkill, t);
	r.grenadeSkill = LerpField(a.grenadeSkill, b.grenadeSkill, t);
	r.chargeSkill = LerpField(a.chargeSkill, b.chargeSkill, t);
	r.mistakeChance = LerpField(a.mistakeChance, b.mistakeChance, t);
	r.trackingLag = LerpField(a.trackingLag, b.trackingLag, t);
	r.campsDurationMin = LerpField(a.campsDurationMin, b.campsDurationMin, t);
	r.campsDurationMax = LerpField(a.campsDurationMax, b.campsDurationMax, t);
	r.aggressionBonus = LerpField(a.aggressionBonus, b.aggressionBonus, t);
	r.cautionBonus = LerpField(a.cautionBonus, b.cautionBonus, t);
	r.chatChance = LerpField(a.chatChance, b.chatChance, t);
	r.weaponSwitchDelay = LerpField(a.weaponSwitchDelay, b.weaponSwitchDelay, t);
	r.leadSkill = LerpField(a.leadSkill, b.leadSkill, t);
	r.retreatHealth = LerpField(a.retreatHealth, b.retreatHealth, t);
	r.hearingMemory = LerpField(a.hearingMemory, b.hearingMemory, t);
	r.repathSkill = LerpField(a.repathSkill, b.repathSkill, t);
	return r;
}

} // namespace

const char *SkillLevelName(int level)
{
	switch (level) {
	case SKILL_RECRUIT: return "Recruit";
	case SKILL_EASY: return "Easy";
	case SKILL_NORMAL: return "Normal";
	case SKILL_HARD: return "Hard";
	case SKILL_ELITE: return "Elite";
	default: return "";
	}
}

SkillParams SkillForScore(float score0100)
{
	float s = Clamp(score0100, kAnchors[0].score, kAnchors[SKILL_LEVEL_COUNT - 1].score);
	for (int i = 0; i + 1 < SKILL_LEVEL_COUNT; i++) {
		const Anchor &a = kAnchors[i];
		const Anchor &b = kAnchors[i + 1];
		if (s <= b.score) {
			float t = (b.score > a.score) ? (s - a.score) / (b.score - a.score) : 0.0f;
			return LerpParams(a.p, b.p, Clamp(t, 0.0f, 1.0f));
		}
	}
	return kAnchors[SKILL_LEVEL_COUNT - 1].p;
}

SkillParams SkillForLevel(float levelFloat)
{
	// Map difficulty cvar 0..4 onto anchor scores, then interpolate
	// continuous values so hlab_skill can sit between presets.
	const float levelScores[SKILL_LEVEL_COUNT] = { 8.0f, 28.0f, 50.0f, 75.0f, 95.0f };
	float lv = Clamp(levelFloat, 0.0f, (float)(SKILL_LEVEL_COUNT - 1));
	int lo = (int)lv;
	if (lo >= SKILL_LEVEL_COUNT - 1) return SkillForScore(levelScores[SKILL_LEVEL_COUNT - 1]);
	float frac = lv - (float)lo;
	float score = Lerp(levelScores[lo], levelScores[lo + 1], frac);
	return SkillForScore(score);
}

Personality GeneratePersonality(Rng &rng, float serverSkill)
{
	Personality p;
	// Triangular-ish distributions keep most bots near "typical" while
	// still producing the odd berserker or camper.
	p.aggression = Clamp(0.5f + rng.Gaussian() * 0.22f, 0.02f, 0.98f);
	p.caution = Clamp(0.5f + rng.Gaussian() * 0.26f, 0.02f, 0.98f);
	p.camping = Clamp(0.35f + rng.Gaussian() * 0.30f, 0.0f, 0.95f);
	p.curiosity = Clamp(0.5f + rng.Gaussian() * 0.28f, 0.02f, 0.98f);
	p.skillOffset = Clamp(rng.Gaussian() * 6.0f, -12.0f, 12.0f);
	p.aimStyle = Clamp(rng.Gaussian() * 0.7f, -1.0f, 1.0f);
	// Favourite weapon weighted toward the good stuff, scaled a little
	// by server skill (elites gravitate to gauss/rpg more).
	static const int kFavs[8] = { WID_MP5, WID_SHOTGUN, WID_GAUSS, WID_MAGNUM,
		WID_CROSSBOW, WID_RPG, WID_EGON, WID_GLOCK };
	int pool = 5; // indices 0..4 always
	if (serverSkill > 55.0f) pool = 7;
	if (serverSkill > 80.0f) pool = 8;
	p.favouriteWeapon = kFavs[rng.RangeInt(0, pool - 1)];
	return p;
}

} // namespace hlab
