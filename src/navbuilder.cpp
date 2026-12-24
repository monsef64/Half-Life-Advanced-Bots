// navbuilder.cpp - grid sampling -> validated graph -> interest points.
#include "navbuilder.h"
#include "weapons.h"

namespace hlab {

namespace {

struct CandNode {
	Vec3 pos;
	int flags;
	int ix, iy;
	CandNode() : flags(0), ix(0), iy(0) {}
};

struct TempEdge {
	int a, b;
	float cost;
	int flags;
	TempEdge() : a(-1), b(-1), cost(0), flags(0) {}
	TempEdge(int ia, int ib, float c, int f) : a(ia), b(ib), cost(c), flags(f) {}
};

// Small chaining hash grid over candidate cells (ix, iy, izBucket).
struct CandGrid {
	struct Entry {
		int ix, iy, iz;
		int node;
		int next;
		Entry() : ix(0), iy(0), iz(0), node(-1), next(-1) {}
	};
	Vec<int> buckets;
	Vec<Entry> entries;
	int mask;
	CandGrid() : mask(0) {}
	void Init(int expected)
	{
		int size = 16;
		while (size < expected * 2 + 16) size *= 2;
		buckets.Resize(size);
		for (int i = 0; i < size; i++) buckets[i] = -1;
		mask = size - 1;
	}
	unsigned Hash(int ix, int iy, int iz) const
	{
		unsigned h = 2166136261u;
		h ^= (unsigned)(ix * 73856093);
		h ^= (unsigned)(iy * 19349663);
		h ^= (unsigned)(iz * 83492791);
		h *= 16777619u;
		return h & (unsigned)mask;
	}
	void Insert(int ix, int iy, int iz, int node)
	{
		Entry e;
		e.ix = ix; e.iy = iy; e.iz = iz; e.node = node;
		unsigned h = Hash(ix, iy, iz);
		e.next = buckets[(int)h];
		buckets[(int)h] = entries.Size();
		entries.Push(e);
	}
	// Calls fn(node) for every candidate in bucket cell (ix,iy,iz).
	template <typename FN>
	void ForEachInCell(int ix, int iy, int iz, FN &fn) const
	{
		unsigned h = Hash(ix, iy, iz);
		for (int ei = buckets[(int)h]; ei >= 0; ei = entries[ei].next) {
			const Entry &e = entries[ei];
			if (e.ix == ix && e.iy == iy && e.iz == iz)
				fn(e.node);
		}
	}
};

struct NeighbourSink {
	Vec<int> *out;
	void operator()(int node) { out->Push(node); }
};

int IzBucket(float z) { return (int)floorf(z / 96.0f); }

bool IsSpawnClass(const char *cn)
{
	return StrEqual(cn, "info_player_deathmatch") || StrEqual(cn, "info_player_start") ||
		StrEqual(cn, "info_player_coop") || StrEqual(cn, "info_player_teamspawn");
}

bool IsLadderClass(const char *cn) { return StrEqual(cn, "func_ladder"); }

struct EdgeSink {
	Vec<TempEdge> *edges;
	int walk, jump, fall, ladder;
	EdgeSink() : edges(NULL), walk(0), jump(0), fall(0), ladder(0) {}
	void Add(int a, int b, float cost, int flags, bool bidirectional = true)
	{
		if (bidirectional) {
			edges->Push(TempEdge(a, b, cost, flags));
			edges->Push(TempEdge(b, a, cost, flags));
		} else {
			edges->Push(TempEdge(a, b, cost, flags));
		}
		if (flags & EF_LADDER) ladder++;
		else if (flags & EF_FALL) fall++;
		else if (flags & EF_JUMP) jump++;
		else walk++;
	}
};

} // namespace

int ClassifyInterest(const char *classname, int &outWid, int &outAmmoPool, float &outValue)
{
	outWid = WID_NONE;
	outAmmoPool = -1;
	outValue = 0;
	if (!classname || !*classname) return -1;

	if (IsSpawnClass(classname)) {
		outValue = 5.0f;
		return IP_SPAWN;
	}
	if (StrEqual(classname, "item_healthkit") || StrEqual(classname, "item_healthbox")) {
		outValue = 100.0f;
		return IP_HEALTH;
	}
	if (StrEqual(classname, "item_battery")) {
		outValue = 55.0f;
		return IP_BATTERY;
	}
	if (StrEqual(classname, "item_suit") || StrEqual(classname, "item_armorvest")) {
		outValue = 70.0f;
		return IP_ARMOR;
	}
	if (StrEqual(classname, "item_longjump")) {
		outValue = 45.0f;
		return IP_ARMOR;
	}
	if (StrStartsWith(classname, "weapon_")) {
		int wid = WidFromConsoleCmd(classname);
		if (wid == WID_NONE) return -1;
		outWid = wid;
		outValue = GetWeaponInfo(wid)->scoreBase;
		if (wid == WID_HANDGRENADE) return IP_GRENADE;
		return IP_WEAPON;
	}
	if (StrStartsWith(classname, "ammo_")) {
		if (StrContainsCI(classname, "9mm")) outAmmoPool = AP_9MM;
		else if (StrContainsCI(classname, "buckshot")) outAmmoPool = AP_BUCKSHOT;
		else if (StrContainsCI(classname, "357")) outAmmoPool = AP_357;
		else if (StrContainsCI(classname, "crossbow")) outAmmoPool = AP_BOLTS;
		else if (StrContainsCI(classname, "rpg") || StrContainsCI(classname, "rocket")) outAmmoPool = AP_ROCKETS;
		else if (StrContainsCI(classname, "gauss") || StrContainsCI(classname, "egon") ||
			StrContainsCI(classname, "uranium")) outAmmoPool = AP_URANIUM;
		else if (StrContainsCI(classname, "hornet")) outAmmoPool = AP_HORNETS;
		else if (StrContainsCI(classname, "satchel")) outAmmoPool = AP_SATCHELS;
		else if (StrContainsCI(classname, "tripmine")) outAmmoPool = AP_TRIPMINES;
		else if (StrContainsCI(classname, "grenade")) outAmmoPool = AP_GRENADES;
		else return -1;
		outValue = 30.0f;
		return IP_AMMO;
	}
	return -1;
}

bool BuildNavGraph(INavTracer &tracer, const WorldEntInfo *ents, int entCount,
	const Vec3 &boundsMins, const Vec3 &boundsMaxs,
	NavGraph &graph, const NavBuildParams &params, NavBuildStats &stats)
{
	stats = NavBuildStats();
	graph.Clear();
	graph.SetBounds(boundsMins, boundsMaxs);

	Vec<CandNode> cands;
	Vec<TempEdge> edges;
	EdgeSink sink;
	sink.edges = &edges;

	const float step = params.gridStep > 8.0f ? params.gridStep : 48.0f;
	const float topZ = boundsMaxs.z + 256.0f;
	const float botZ = boundsMins.z - 256.0f;

	// ---- 1. sample every column, all floor levels per column --------
	int colX = (int)((boundsMaxs.x - boundsMins.x) / step) + 1;
	int colY = (int)((boundsMaxs.y - boundsMins.y) / step) + 1;
	for (int ix = 0; ix < colX; ix++) {
		float x = boundsMins.x + step * 0.5f + (float)ix * step;
		for (int iy = 0; iy < colY; iy++) {
			if ((int)cands.Size() >= params.maxNodes) break;
			float y = boundsMins.y + step * 0.5f + (float)iy * step;
			float zFrom = topZ;
			for (int level = 0; level < params.maxLevelsPerColumn; level++) {
				float floorZ = 0, normalZ = 0;
				int contents = -1;
				stats.probes++;
				if (!tracer.ProbeFloor(x, y, zFrom, botZ, floorZ, normalZ, contents))
					break;
				// CONTENTS_LAVA=-5, CONTENTS_SLIME=-4, CONTENTS_SKY=-6.
				if (contents == -5 || contents == -4 || contents == -6 || normalZ < params.minNormalZ)
					break;
				Vec3 pos(x, y, floorZ);
				bool standing = tracer.HullFitsStanding(pos);
				bool crouch = standing ? true : tracer.HullFitsCrouching(pos);
				if (standing || crouch) {
					bool dup = false;
					for (int i = cands.Size() - 1; i >= 0 && cands[i].ix == ix && cands[i].iy == iy; i--)
						if (fabsf(cands[i].pos.z - floorZ) < 20.0f) { dup = true; break; }
					if (!dup) {
						CandNode cn;
						cn.pos = pos;
						cn.ix = ix;
						cn.iy = iy;
						if (!standing) cn.flags |= NF_NONE; // crouch-only handled via edges
						if (contents == -3 || tracer.PointInWater(Vec3(x, y, floorZ + 10.0f)))
							cn.flags |= NF_WATER;
						cands.Push(cn);
					}
				}
				// Continue probing below this floor for lower levels.
				zFrom = floorZ - 24.0f;
				if (zFrom <= botZ) break;
			}
		}
	}
	stats.candidates = cands.Size();
	if (cands.Empty()) return false;

	// ---- 2. index candidates and connect neighbours -----------------
	CandGrid grid;
	grid.Init(cands.Size());
	for (int i = 0; i < cands.Size(); i++)
		grid.Insert(cands[i].ix, cands[i].iy, IzBucket(cands[i].pos.z), i);

	Vec<int> neighbours;
	for (int i = 0; i < cands.Size(); i++) {
		const CandNode &a = cands[i];
		neighbours.Clear();
		NeighbourSink collect;
		collect.out = &neighbours;
		int iz = IzBucket(a.pos.z);
		for (int dx = -1; dx <= 1; dx++)
		for (int dy = -1; dy <= 1; dy++)
		for (int dz = -1; dz <= 1; dz++)
			grid.ForEachInCell(a.ix + dx, a.iy + dy, iz + dz, collect);
		for (int ni = 0; ni < neighbours.Size(); ni++) {
			int j = neighbours[ni];
			if (j <= i) continue; // pair once (bidirectional adds)
			const CandNode &b = cands[j];
			float hd = Distance2D(a.pos, b.pos);
			if (hd > step * 2.35f) continue;
			// Order lo/hi by height for fall/jump classification.
			const CandNode *lo = &a, *hi = &b;
			int loIdx = i, hiIdx = j;
			if (b.pos.z < a.pos.z) { lo = &b; hi = &a; loIdx = j; hiIdx = i; }
			float rise = hi->pos.z - lo->pos.z; // >= 0
			float baseCost = hd + rise * 0.35f;
			int waterFlags = ((a.flags & NF_WATER) || (b.flags & NF_WATER)) ? EF_WATER : EF_NORMAL;

			if (rise <= params.maxStepUp) {
				if (tracer.SegmentWalkable(a.pos, b.pos)) {
					sink.Add(i, j, baseCost * 1.05f, waterFlags);
				} else if (hd <= params.maxJumpGap && tracer.SegmentJumpable(lo->pos, hi->pos)) {
					// Same-level gap (pit / broken bridge) or awkward step.
					sink.Add(i, j, baseCost * 1.6f + 30.0f, EF_JUMP | waterFlags);
				} else {
					// Blocked only by a door/gate: still an edge,
					// flagged EF_DOOR; the brain pulses +use open.
					Vec3 doorPos;
					if (tracer.SegmentDoorway(a.pos, b.pos, doorPos))
						sink.Add(i, j, baseCost * 1.35f + 20.0f, EF_DOOR | waterFlags);
				}
			} else if (rise <= params.maxJumpUp) {
				// Ledge up: a jump, falling back down is also an option.
				if (tracer.SegmentJumpable(lo->pos, hi->pos))
					sink.Add(i, j, baseCost * 1.6f + 40.0f, EF_JUMP | waterFlags);
			} else if (rise <= params.maxFall) {
				// One-way drop (too high to jump back).  Cost grows
				// super-linearly with height (fall damage in HLDM
				// starts biting around ~350u).
				if (tracer.SegmentFallClear(hi->pos, lo->pos)) {
					float fallCost = hd + 25.0f + (rise * rise) / 220.0f;
					sink.Add(hiIdx, loIdx, fallCost, EF_FALL | waterFlags, false);
				}
			}
		}
	}
	stats.edgesWalk = sink.walk;
	stats.edgesJump = sink.jump;
	stats.edgesFall = sink.fall;

	// ---- 3. ladder columns ------------------------------------------
	int ladderNodeCount = 0;
	for (int e = 0; e < entCount; e++) {
		const WorldEntInfo &ent = ents[e];
		if (!IsLadderClass(ent.classname)) continue;
		float cx = (ent.mins.x + ent.maxs.x) * 0.5f;
		float cy = (ent.mins.y + ent.maxs.y) * 0.5f;
		float zBot = ent.mins.z;
		float zTop = ent.maxs.z;
		if (zTop - zBot < 64.0f) continue;
		int firstLadder = cands.Size();
		int prev = -1;
		for (float z = zBot + 20.0f; z <= zTop + 1.0f; z += 46.0f) {
			CandNode cn;
			cn.pos = Vec3(cx, cy, z);
			cn.flags = NF_ONLADDER;
			cn.ix = -100000 - e; // unique-ish, never grid-neighbour matched
			cn.iy = -100000 - e;
			cands.Push(cn);
			int idx = cands.Size() - 1;
			if (prev >= 0) {
				sink.Add(prev, idx, (z - cands[prev].pos.z) * 1.25f, EF_LADDER);
				stats.edgesLadder++;
			}
			prev = idx;
			ladderNodeCount++;
		}
		if (prev < 0 || prev == firstLadder) continue;
		// Tie ladder ends into the ground graph (nearest candidates).
		const CandNode &ladderBot = cands[firstLadder];
		const CandNode &ladderTop = cands[prev];
		int bestBot = -1, bestTop = -1;
		float bestBotD = 1e9f, bestTopD = 1e9f;
		for (int i = 0; i < firstLadder; i++) {
			if (cands[i].flags & NF_ONLADDER) continue;
			float db = Distance(cands[i].pos, ladderBot.pos);
			if (db < bestBotD && db < 170.0f) { bestBotD = db; bestBot = i; }
			float dt = Distance(cands[i].pos, ladderTop.pos);
			if (dt < bestTopD && dt < 200.0f) { bestTopD = dt; bestTop = i; }
		}
		if (bestBot >= 0)
			sink.Add(bestBot, firstLadder, bestBotD * 1.2f + 10.0f, EF_NORMAL);
		if (bestTop >= 0)
			sink.Add(bestTop, prev, bestTopD * 1.2f + 10.0f, EF_NORMAL);
	}

	// ---- 4. keep only spawn-connected components --------------------
	Vec<char> alive;
	alive.Resize(cands.Size()); // value-initialised to 0
	Vec<int> stack;
	Vec<Vec<int> > adjacency;
	adjacency.Resize(cands.Size());
	for (int ei = 0; ei < edges.Size(); ei++) {
		adjacency[edges[ei].a].Push(edges[ei].b);
	}
	// Seeds: nearest candidate to every spawn entity.
	int seedCount = 0;
	for (int e = 0; e < entCount; e++) {
		if (!IsSpawnClass(ents[e].classname)) continue;
		int best = -1;
		float bestD = 1e18f;
		for (int i = 0; i < cands.Size(); i++) {
			float d = LengthSquared(cands[i].pos - ents[e].origin);
			if (d < bestD) { bestD = d; best = i; }
		}
		if (best >= 0 && bestD < 400.0f * 400.0f) {
			stack.Push(best);
			seedCount++;
		}
	}
	if (seedCount == 0) {
		// No spawn entities scanned (e.g. synthetic tests): keep all.
		for (int i = 0; i < cands.Size(); i++) alive[i] = 1;
	} else {
		while (!stack.Empty()) {
			int cur = stack.Back();
			stack.Pop();
			if (alive[cur]) continue;
			alive[cur] = 1;
			for (int ni = 0; ni < adjacency[cur].Size(); ni++)
				if (!alive[adjacency[cur][ni]])
					stack.Push(adjacency[cur][ni]);
		}
	}
	stats.pruned = 0;
	Vec<int> remap;
	remap.Resize(cands.Size());
	for (int i = 0; i < remap.Size(); i++) remap[i] = -1;
	for (int i = 0; i < cands.Size(); i++) {
		if (alive[i]) {
			remap[i] = graph.AddNode(cands[i].pos, cands[i].flags);
		} else {
			stats.pruned++;
		}
	}
	stats.nodesKept = graph.NodeCount();
	if (graph.Empty()) return false;
	for (int ei = 0; ei < edges.Size(); ei++) {
		const TempEdge &te = edges[ei];
		if (remap[te.a] >= 0 && remap[te.b] >= 0)
			graph.AddEdge(remap[te.a], remap[te.b], te.cost, te.flags, false);
	}
	graph.BuildIndex(160.0f);

	// ---- 5. interest points ------------------------------------------
	Vec<InterestPoint> &interest = graph.Interest();
	for (int e = 0; e < entCount; e++) {
		int wid, ammoPool;
		float value;
		int kind = ClassifyInterest(ents[e].classname, wid, ammoPool, value);
		if (kind < 0) continue;
		InterestPoint ip;
		ip.pos = ents[e].origin;
		ip.kind = kind;
		ip.wid = wid;
		ip.ammoPool = ammoPool;
		ip.value = value;
		ip.node = graph.NearestNode(ip.pos, 320.0f);
		if (ip.node < 0 && kind != IP_SPAWN) continue; // unreachable feature
		interest.Push(ip);
	}
	// Camp spots: farthest-point sampling away from spawns.
	{
		Vec<int> anchors;
		for (int i = 0; i < interest.Size(); i++)
			if (interest[i].kind == IP_SPAWN && interest[i].node >= 0)
				anchors.Push(interest[i].node);
		if (!anchors.Empty() && graph.NodeCount() > 40) {
			Vec<float> minDist;
			minDist.Resize(graph.NodeCount());
			for (int i = 0; i < graph.NodeCount(); i++) {
				float md = 1e18f;
				for (int a = 0; a < anchors.Size(); a++) {
					float d = Distance(graph.Node(i).pos, graph.Node(anchors[a]).pos);
					if (d < md) md = d;
				}
				minDist[i] = md;
			}
			for (int placed = 0; placed < 20; placed++) {
				int best = -1;
				float bestScore = 0;
				for (int i = 0; i < graph.NodeCount(); i++) {
					if (graph.Node(i).flags & NF_ONLADDER) continue;
					// Prefer elevated, out-of-the-way spots.
					float score = minDist[i] + graph.Node(i).pos.z * 0.15f;
					if (score > bestScore) { bestScore = score; best = i; }
				}
				if (best < 0 || bestScore < 500.0f) break;
				graph.Node(best).flags |= NF_CAMP;
				InterestPoint ip;
				ip.pos = graph.Node(best).pos;
				ip.node = best;
				ip.kind = IP_CAMP;
				ip.value = 40.0f;
				interest.Push(ip);
				for (int i = 0; i < graph.NodeCount(); i++) {
					float d = Distance(graph.Node(i).pos, ip.pos);
					if (d < minDist[i]) minDist[i] = d;
				}
			}
		}
	}
	stats.interestPoints = interest.Size();
	return graph.NodeCount() > 0;
}

} // namespace hlab
