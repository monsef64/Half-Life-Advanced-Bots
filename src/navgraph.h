// navgraph.h - waypoint graph with A* search and on-disk caching.
//
// The graph is built at runtime by navbuilder.cpp using real engine
// hull traces against the loaded map ("very accurate" = every floor,
// step, jump gap, fall and ladder is validated by the same BSP traces
// the engine itself uses for players).  The finished graph is written
// to addons/hlab/nav/<map>.nav so later map loads are instant; the map
// signature (BSP size + content hash) guards against stale caches.
//
// This layer is engine-agnostic: line-of-sight / walkability tests are
// injected as callbacks, which is what makes it unit-testable off-server.
#ifndef HLAB_NAVGRAPH_H
#define HLAB_NAVGRAPH_H

#include "hlab_util.h"

namespace hlab {

// Edge traversal flags (a single edge may combine flags).
enum EdgeFlag {
	EF_NORMAL = 0,
	EF_JUMP = 1,     // needs a jump (gap or ledge up)
	EF_FALL = 2,     // drops down (fall damage accounted in cost)
	EF_LADDER = 4,   // vertical ladder segment
	EF_CROUCH = 8,   // low tunnel: segment must be travelled crouched
	EF_WATER = 16,   // wading
	EF_DOOR = 32     // passes through a door/button cell (may be shut)
};

// Node flags.
enum NodeFlag {
	NF_NONE = 0,
	NF_ONLADDER = 1,
	NF_WATER = 2,
	NF_CAMP = 4      // marked as a decent camping spot
};

// Interest-point kinds: static map features bots path toward.
enum InterestKind {
	IP_WEAPON = 0,
	IP_AMMO,
	IP_HEALTH,
	IP_ARMOR,
	IP_BATTERY,
	IP_SUIT,
	IP_SPAWN,
	IP_CAMP,
	IP_GRENADE,
	IP_COUNT
};

struct InterestPoint {
	Vec3 pos;
	int node;     // snapped nav node, -1 if none in range
	int kind;     // InterestKind
	int wid;      // for IP_WEAPON: Wid granted; otherwise WID_NONE
	int ammoPool; // for IP_AMMO
	float value;  // desirability 0..~200
	InterestPoint() : node(-1), kind(IP_WEAPON), wid(0), ammoPool(-1), value(0) {}
};

struct NavEdge {
	int to;
	float cost;
	int flags;
	NavEdge() : to(-1), cost(0), flags(0) {}
	NavEdge(int t, float c, int f) : to(t), cost(c), flags(f) {}
};

struct NavNode {
	Vec3 pos;
	int flags;
	Vec<NavEdge> edges;
	NavNode() : flags(0) {}
};

struct PathPoint {
	Vec3 pos;
	int node;
	int edgeFlags; // flags of the edge used to *reach* this point
	float edgeCost;
	PathPoint() : node(-1), edgeFlags(0), edgeCost(0) {}
};

struct PathOptions {
	float jumpPenalty;    // extra cost multiplier for EF_JUMP edges
	float fallPenalty;    // extra cost multiplier for EF_FALL edges
	float ladderPenalty;  // extra cost multiplier for EF_LADDER edges
	float waterPenalty;
	float crouchPenalty;
	float doorPenalty;
	PathOptions()
		: jumpPenalty(0.7f), fallPenalty(0.8f), ladderPenalty(0.4f),
		  waterPenalty(0.5f), crouchPenalty(0.4f), doorPenalty(0.3f) {}
};

// Callback: is the straight segment a->b walkable at floor level
// (steps <= ~18u allowed, headroom checked)?  Used for path smoothing.
typedef bool (*WalkSegmentFn)(void *ctx, const Vec3 &a, const Vec3 &b);

struct TempBlockedEdge {
	int a, b;
	float until; // absolute time (gpGlobals->time scale) when it clears
	TempBlockedEdge() : a(-1), b(-1), until(0) {}
	TempBlockedEdge(int ia, int ib, float u) : a(ia), b(ib), until(u) {}
};

class NavGraph {
public:
	NavGraph();
	~NavGraph();

	void Clear();
	bool Empty() const { return m_nodes.Empty(); }
	int NodeCount() const { return m_nodes.Size(); }
	int TotalEdgeCount() const;
	const NavNode &Node(int i) const { return m_nodes[i]; }
	NavNode &Node(int i) { return m_nodes[i]; }
	const Vec<InterestPoint> &Interest() const { return m_interest; }
	Vec<InterestPoint> &Interest() { return m_interest; }
	void SetBounds(const Vec3 &mins, const Vec3 &maxs) { m_boundsMins = mins; m_boundsMaxs = maxs; }
	const Vec3 &BoundsMins() const { return m_boundsMins; }
	const Vec3 &BoundsMaxs() const { return m_boundsMaxs; }
	void SetMapSignature(const char *mapName, unsigned int bspSize, unsigned int bspHash);
	const char *MapName() const { return m_mapName; }
	unsigned int BspSize() const { return m_bspSize; }
	unsigned int BspHash() const { return m_bspHash; }
	bool HasValidSignature() const { return m_bspSize != 0; }

	int AddNode(const Vec3 &pos, int flags);
	// Adds (or tightens) an edge.  Duplicate edges keep the cheaper cost.
	void AddEdge(int a, int b, float cost, int flags, bool bidirectional = true);
	int EdgeFlagsBetween(int a, int b) const; // -1 when no edge
	float EdgeCostBetween(int a, int b) const; // -1 when no edge

	// Spatial index for NearestNode.  Call after building.
	void BuildIndex(float cellSize = 160.0f);
	int NearestNode(const Vec3 &pos, float maxDist) const;
	int NearestNodeLinear(const Vec3 &pos, float maxDist) const;

	// A* search.  Returns false when no path exists (outPath cleared).
	// nowTime/stored blocks: edges the brain reported as blocked are
	// avoided until their expiry.
	bool FindPath(int startNode, int goalNode, Vec<PathPoint> &outPath,
		const PathOptions &options, float nowTime) const;
	bool FindPathBetween(const Vec3 &from, const Vec3 &to, Vec<PathPoint> &outPath,
		const PathOptions &options, float nowTime, float snapDist = 400.0f) const;

	// Greedy string-pulling over a point path.  Segments are never
	// smoothed across special edges (jump/fall/ladder) so the bot
	// still performs the manoeuvre at the right place.
	void SmoothPath(Vec<PathPoint> &path, WalkSegmentFn walkable, void *ctx) const;

	// Temporary edge blocks (stuck detection feeds these).
	void BlockEdge(int a, int b, float untilTime);
	void PruneBlocked(float nowTime);

	// Random reachable node at least minDist (euclidean) from a point.
	// Used for hunt/explore goals.  -1 when the graph is empty.
	int RandomFarNode(Rng &rng, const Vec3 &from, float minDist) const;

	// ---- persistence -------------------------------------------------
	bool Save(const char *path) const;
	// Loads only when the file's stored map signature matches the
	// supplied one; returns false otherwise (caller should rebuild).
	bool Load(const char *path, const char *mapName, unsigned int bspSize, unsigned int bspHash);

private:
	struct GridEntry {
		int cx, cy, cz;
		int node;
		int next;
		GridEntry() : cx(0), cy(0), cz(0), node(-1), next(-1) {}
	};
	void CellOf(const Vec3 &pos, int &cx, int &cy, int &cz) const;
	unsigned int CellHash(int cx, int cy, int cz) const;
	bool EdgeBlocked(int a, int b, float nowTime) const;
	float EdgeCostAdjusted(const NavEdge &e, const PathOptions &opt) const;

	Vec<NavNode> m_nodes;
	Vec<InterestPoint> m_interest;
	Vec<TempBlockedEdge> m_blocked;
	Vec3 m_boundsMins, m_boundsMaxs;
	char m_mapName[64];
	unsigned int m_bspSize;
	unsigned int m_bspHash;

	float m_cellSize;
	bool m_indexBuilt;
	mutable Vec<int> m_indexBuckets;
	mutable Vec<GridEntry> m_indexEntries;

	// A* scratch buffers (mutable: FindPath is logically const).
	mutable Vec<float> m_gScore;
	mutable Vec<int> m_cameFrom;
	mutable Vec<int> m_visitStamp;
	mutable int m_visitToken;
};

} // namespace hlab

#endif // HLAB_NAVGRAPH_H
