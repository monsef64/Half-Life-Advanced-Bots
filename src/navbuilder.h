// navbuilder.h - automatic, engine-truth navigation graph generation.
//
// Instead of hand-authored waypoints, HLAB samples the live map: a
// regular grid is probed with player-hull traces (the same traces the
// engine uses for real players), every walkable floor level becomes a
// node, and edges are only created after walk / jump / fall segments
// are validated with additional hull traces.  Ladders are taken from
// the map's func_ladder entities.  The result is a graph that matches
// the brushwork exactly - no invisible walls in the pathfinder, no
// unreachable waypoints in walls.
//
// The builder talks to the engine through INavTracer; the unit tests
// provide a synthetic heightfield tracer instead.
#ifndef HLAB_NAVBUILDER_H
#define HLAB_NAVBUILDER_H

#include "navgraph.h"

namespace hlab {

struct INavTracer {
	virtual ~INavTracer() {}
	// Trace a player hull straight down at (x, y) from zTop to zBottom.
	// On a hit returns true and fills the floor height (origin-standing
	// convention), the surface normal's Z component, and the contents
	// id at floor level (engine CONTENTS_*; negative values, see
	// const.h: CONTENTS_EMPTY=-1, CONTENTS_WATER=-3, ...).
	virtual bool ProbeFloor(float x, float y, float zTop, float zBottom,
		float &outFloorZ, float &outNormalZ, int &outContents) const = 0;
	// Would a standing / crouching player fit with origin at pos?
	virtual bool HullFitsStanding(const Vec3 &pos) const = 0;
	virtual bool HullFitsCrouching(const Vec3 &pos) const = 0;
	// Floor-level walk from a to b (steps up to ~18u tolerated).
	virtual bool SegmentWalkable(const Vec3 &a, const Vec3 &b) const = 0;
	// Jump (or crouch-jump) from a to b with a clear ballistic arc.
	virtual bool SegmentJumpable(const Vec3 &a, const Vec3 &b) const = 0;
	// Falling from a down to b: flight path free of walls.
	virtual bool SegmentFallClear(const Vec3 &a, const Vec3 &b) const = 0;
	virtual bool PointInWater(const Vec3 &pos) const = 0;
	// Is the straight segment a<->b blocked only by a door/gate
	// the bot can open (touch or +use)?  Default false (fakes).
	virtual bool SegmentDoorway(const Vec3 &a, const Vec3 &b,
	                            Vec3 &outDoorPos) const
	{
		(void)a; (void)b; (void)outDoorPos;
		return false;
	}
};

// One scanned map entity.  Point entities carry their origin; brush
// entities (func_ladder, doors...) carry absolute mins/maxs.
struct WorldEntInfo {
	char classname[40];
	Vec3 origin;
	Vec3 mins;
	Vec3 maxs;
	WorldEntInfo() { classname[0] = 0; }
};

struct NavBuildParams {
	float gridStep;       // sampling resolution (units)
	float maxStepUp;      // walkable step height
	float maxJumpUp;      // ledge height reachable by a jump
	float maxJumpGap;     // horizontal gap reachable by a jump
	float maxFall;        // largest drop we will path down
	float minNormalZ;     // flattest acceptable floor normal z
	int maxLevelsPerColumn;
	int maxNodes;
	NavBuildParams()
		: gridStep(48.0f), maxStepUp(18.5f), maxJumpUp(60.0f), maxJumpGap(150.0f),
		  maxFall(320.0f), minNormalZ(0.55f), maxLevelsPerColumn(5), maxNodes(60000) {}
};

struct NavBuildStats {
	int probes;
	int candidates;
	int nodesKept;
	int pruned;
	int edgesWalk;
	int edgesJump;
	int edgesFall;
	int edgesLadder;
	int interestPoints;
	NavBuildStats() { memset(this, 0, sizeof(*this)); }
};

// Build a complete nav graph for one map.  bounds come from the
// worldspawn entity (expanded by the caller).  Returns true when at
// least one spawn-anchored component was kept.
bool BuildNavGraph(INavTracer &tracer, const WorldEntInfo *ents, int entCount,
	const Vec3 &boundsMins, const Vec3 &boundsMaxs,
	NavGraph &graph, const NavBuildParams &params, NavBuildStats &stats);

// Classify an entity classname into an interest point.  Returns the
// InterestKind or -1 when the entity is not interesting to bots.
// Fills wid/ammoPool for weapon/ammo entities.
int ClassifyInterest(const char *classname, int &outWid, int &outAmmoPool, float &outValue);

} // namespace hlab

#endif // HLAB_NAVBUILDER_H
