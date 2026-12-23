// skill.h - the intelligence model.
//
// A server owner controls bot intelligence with two cvars
// (hlab_difficulty / hlab_skill).  Both resolve to a single 0..100
// "skill" value, which is interpolated across five anchor presets
// (Recruit, Easy, Normal, Hard, Elite) into a SkillParams bundle:
// reaction time, aim error, field of view, hearing, burst discipline,
// movement skill, tactical aggression and so on.  Each bot then gets a
// small permanent personality offset so a server full of bots never
// feels cloned, and that offset is re-randomised only when the bot is
// (re)created - changing the server difficulty applies live.
#ifndef HLAB_SKILL_H
#define HLAB_SKILL_H

#include "hlab_util.h"

namespace hlab {

struct SkillParams {
	float skill;            // resolved 0..100
	float reactionTime;     // s from seeing a target to opening fire
	float aimErrorDeg;      // 1-sigma aim error at ~600u, degrees
	float aimRecovery;      // how fast aim error settles while tracking (1/s)
	float turnRate;         // max view turning speed, deg/s
	float fovDeg;           // horizontal field of view for target detection
	float hearingRadius;    // units at which gunfire is noticed
	float burstMin, burstMax;             // seconds of sustained fire per burst
	float burstPauseMin, burstPauseMax;   // seconds between bursts
	float strafeFrequency;  // 0..1 how often the bot strafes in combat
	float strafeSwitchMin, strafeSwitchMax; // s between strafe direction changes
	float jumpInCombat;     // probability per strafe switch to jump
	float crouchCombat;     // probability of crouching while firing at range
	float jumpSkill;        // 0..1 ability to make jump / crouch-jump edges
	float obstacleSkill;    // 0..1 unstuck competence
	float grenadeSkill;     // 0..1 likelihood to use grenades around corners
	float chargeSkill;      // 0..1 gauss charge timing competence
	float mistakeChance;    // per-engagement probability of a human blunder
	float trackingLag;      // s of aim lag behind a moving target
	float campsDurationMin, campsDurationMax; // s a cautious bot will camp
	float aggressionBonus;  // added to personality aggression (-0.3..0.3)
	float cautionBonus;     // added to personality caution
	float chatChance;       // probability multiplier for chat lines
	float weaponSwitchDelay; // s between deciding and having new weapon ready
	float leadSkill;        // 0..1 projectile leading competence
	float retreatHealth;    // health at/below which the bot breaks off to heal
	float hearingMemory;    // s a heard-but-unseen enemy stays in memory
	float repathSkill;      // 0..1 how sensibly the bot replans paths
};

enum SkillLevel {
	SKILL_RECRUIT = 0,
	SKILL_EASY,
	SKILL_NORMAL,
	SKILL_HARD,
	SKILL_ELITE,
	SKILL_LEVEL_COUNT
};

// Difficulty name for a level (0..4).  "" when out of range.
const char *SkillLevelName(int level);

// Resolve a 0..100 skill score into concrete parameters by interpolating
// the anchor presets.  Out-of-range input is clamped.
SkillParams SkillForScore(float score0100);

// Convenience: resolve from a preset level 0..4 (non-integer allowed).
SkillParams SkillForLevel(float levelFloat);

// Per-bot personality, generated once per bot lifetime.
struct Personality {
	float aggression;   // 0..1 willingness to push / engage at a disadvantage
	float caution;      // 0..1 tendency to retreat, camp, keep distance
	float camping;      // 0..1 fondness for holding a spot
	float curiosity;    // 0..1 tendency to roam toward distant action
	float skillOffset;  // -12..+12 permanent offset on the server skill
	float aimStyle;     // -1 (aims centre-mass low) .. +1 (aims head high)
	int favouriteWeapon; // Wid the bot feels at home with
};

// Generate a personality.  factionSeed makes a bot's personality stable
// for a given seed (tests rely on this determinism).
Personality GeneratePersonality(Rng &rng, float serverSkill);

} // namespace hlab

#endif // HLAB_SKILL_H
