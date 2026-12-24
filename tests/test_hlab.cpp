// test_hlab.cpp - native unit tests for the engine-agnostic core
// (containers, RNG, skill model, navgraph A*, nav builder against a
// synthetic heightfield, and bot-brain behaviour against a fake world).
// Build & run:  make test
#include "botbrain.h"
#include "navbuilder.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define IN_ATTACK 1

using namespace hlab;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                       \
	do {                                                       \
		g_checks++;                                            \
		if (!(cond)) {                                         \
			g_failures++;                                      \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
		}                                                      \
	} while (0)

#define CHECK_NEAR(a, b, eps, msg) CHECK(fabsf((a) - (b)) <= (eps), msg)

// ------------------------------------------------------------------ Vec
static void TestVec()
{
	Vec<int> v;
	for (int i = 0; i < 100; i++) v.Push(i);
	CHECK(v.Size() == 100, "vec size after pushes");
	bool ok = true;
	for (int i = 0; i < 100; i++) ok = ok && (v[i] == i);
	CHECK(ok, "vec contents");
	v.Resize(3);
	CHECK(v.Size() == 3 && v[2] == 2, "vec resize shrink");
	v.Resize(10);
	CHECK(v.Size() == 10 && v[5] == 0, "vec resize grow zero-fills");
	v.Clear();
	v.Push(7);
	CHECK(v.Size() == 1 && v[0] == 7, "vec clear+push");

	// Nested containers (the NavNode pattern).
	Vec<Vec<int> > nested;
	nested.Resize(4);
	nested[2].Push(42);
	nested[2].Push(43);
	CHECK(nested[2].Size() == 2 && nested[2][1] == 43, "nested vec push");
	Vec<NavNode> nodes;
	nodes.Resize(2);
	nodes[0].edges.Push(NavEdge(1, 10.0f, 0));
	CHECK(nodes[0].edges.Size() == 1, "navnode edges in vec");
	NavNode local;
	local.pos = Vec3(1, 2, 3);
	nodes.Push(local);
	CHECK(nodes.Size() == 3 && nodes[2].pos.z == 3.0f, "navnode push by value");
}

// ------------------------------------------------------------------ RNG
static void TestRng()
{
	Rng a(1234), b(1234);
	bool same = true;
	for (int i = 0; i < 1000; i++) same = same && (a.Next() == b.Next());
	CHECK(same, "rng deterministic for same seed");
	Rng c(99);
	float sum = 0;
	const int n = 20000;
	for (int i = 0; i < n; i++) sum += c.Gaussian();
	CHECK(fabsf(sum / n) < 0.05f, "gaussian mean ~0");
	Rng d(7);
	bool inRange = true;
	for (int i = 0; i < 1000; i++) {
		int v = d.RangeInt(2, 5);
		inRange = inRange && v >= 2 && v <= 5;
		float f = d.Range(-1.0f, 1.0f);
		inRange = inRange && f >= -1.0f && f < 1.0f;
	}
	CHECK(inRange, "rng ranges respected");
}

// --------------------------------------------------------------- skills
static void TestSkill()
{
	SkillParams recruit = SkillForScore(8);
	SkillParams normal = SkillForScore(50);
	SkillParams elite = SkillForScore(95);
	CHECK(recruit.reactionTime > normal.reactionTime && normal.reactionTime > elite.reactionTime,
		"reaction time decreases with skill");
	CHECK(recruit.aimErrorDeg > elite.aimErrorDeg, "aim error decreases with skill");
	CHECK(recruit.turnRate < elite.turnRate, "turn rate increases with skill");
	CHECK(recruit.hearingRadius < elite.hearingRadius, "hearing increases with skill");
	CHECK(elite.jumpSkill > 0.8f && recruit.jumpSkill < 0.3f, "jump skill spread");
	CHECK_NEAR(SkillForLevel(2.0f).reactionTime, normal.reactionTime, 0.001f,
		"level 2 == score 50 anchor");
	CHECK_NEAR(SkillForLevel(0.0f).skill, 8.0f, 0.001f, "level 0 anchor score");
	CHECK_NEAR(SkillForLevel(4.0f).skill, 95.0f, 0.001f, "level 4 anchor score");
	CHECK(StrEqual(SkillLevelName(2), "Normal"), "level names");
	// Clamping.
	CHECK_NEAR(SkillForScore(-50).skill, 8.0f, 0.001f, "skill clamped low");
	CHECK_NEAR(SkillForScore(500).skill, 95.0f, 0.001f, "skill clamped high");

	// Personality determinism.
	Rng r1(42), r2(42);
	Personality p1 = GeneratePersonality(r1, 50.0f);
	Personality p2 = GeneratePersonality(r2, 50.0f);
	CHECK_NEAR(p1.aggression, p2.aggression, 1e-9f, "personality deterministic (same seed)");
	Rng r3(43);
	Personality p3 = GeneratePersonality(r3, 50.0f);
	CHECK(fabsf(p1.aggression - p3.aggression) > 1e-6f || fabsf(p1.caution - p3.caution) > 1e-6f,
		"personality varies with seed");
	CHECK(p1.aggression >= 0.0f && p1.aggression <= 1.0f, "aggression in range");
}

// ------------------------------------------------------------ navgraph
static NavGraph MakeManualGraph()
{
	NavGraph g;
	// 3x3 grid, spacing 100, z=0.  Node id = y*3+x.
	for (int y = 0; y < 3; y++)
		for (int x = 0; x < 3; x++)
			g.AddNode(Vec3((float)(x * 100), (float)(y * 100), 0.0f), NF_NONE);
	for (int y = 0; y < 3; y++)
		for (int x = 0; x < 3; x++) {
			int id = y * 3 + x;
			if (x < 2) g.AddEdge(id, id + 1, 100.0f, EF_NORMAL);
			if (y < 2) g.AddEdge(id, id + 3, 100.0f, EF_NORMAL);
		}
	// A jump-only shortcut across the middle.
	g.AddEdge(3, 5, 60.0f, EF_JUMP);
	g.BuildIndex(160.0f);
	return g;
}

static void TestNavGraph()
{
	NavGraph g = MakeManualGraph();
	CHECK(g.NodeCount() == 9, "manual graph nodes");
	CHECK(g.TotalEdgeCount() == 26, "manual graph edges (12 grid pairs + jump shortcut, bidirectional)");
	CHECK(g.EdgeFlagsBetween(3, 5) == EF_JUMP, "jump shortcut edge flags");

	PathOptions opt;
	Vec<PathPoint> path;
	bool ok = g.FindPath(0, 2, path, opt, 0.0f);
	CHECK(ok && path.Size() >= 3, "path 0->2 exists");
	CHECK(!path.Empty() && path[0].node == 0 && path.Back().node == 2, "path endpoints");

	// Cheapest route uses the jump shortcut (3 -> 5) when available:
	// 0->3 (100) + jump (60 x 1.7 adjusted = 102) -> 5 -> 2 (100).
	// Adjusted jump cost 102 still beats the plain 4-edge route (400),
	// but the plain route via row 2 is 4x100=400 vs 302; either way a
	// path exists.  Now block the jump edge: A* must detour.
	g.BlockEdge(3, 5, 100.0f);
	ok = g.FindPath(0, 2, path, opt, 10.0f);
	CHECK(ok, "path survives blocked jump edge");
	bool usedJump = false;
	for (int i = 0; i < path.Size(); i++)
		if (path[i].edgeFlags & EF_JUMP) usedJump = true;
	CHECK(!usedJump, "blocked jump edge not used");

	// Block expires.
	ok = g.FindPath(0, 2, path, opt, 101.0f);
	CHECK(ok, "path after block expiry");

	// Nearest node.
	CHECK(g.NearestNode(Vec3(205, 95, 0), 50.0f) == 5, "nearest node lookup");
	CHECK(g.NearestNode(Vec3(9000, 9000, 0), 50.0f) == -1, "nearest node miss");

	// No-path case: isolated node graph.
	NavGraph iso;
	iso.AddNode(Vec3(0, 0, 0), 0);
	iso.AddNode(Vec3(500, 0, 0), 0);
	Vec<PathPoint> p2;
	CHECK(!iso.FindPath(0, 1, p2, opt, 0.0f), "unreachable returns false");

	// Persistence round-trip.
	g.SetMapSignature("testmap", 12345, 67890);
	const char *tmp = "build-test/testmap.nav";
	CHECK(g.Save(tmp), "nav save");
	NavGraph g2;
	CHECK(g2.Load(tmp, "testmap", 12345, 67890), "nav load with matching signature");
	CHECK(g2.NodeCount() == g.NodeCount(), "nav roundtrip node count");
	CHECK(g2.TotalEdgeCount() == g.TotalEdgeCount(), "nav roundtrip edge count");
	Vec<PathPoint> p3;
	CHECK(g2.FindPath(0, 8, p3, opt, 0.0f), "path in loaded graph");
	NavGraph g3;
	CHECK(!g3.Load(tmp, "testmap", 999, 67890), "load rejects wrong signature");
	NavGraph g4;
	CHECK(!g4.Load(tmp, "othermap", 12345, 67890), "load rejects wrong map name");
}

// --------------------------------------------------- navbuilder (fake world)
// Heightfield world in "surface Z" space; tracer converts to the
// origin-space convention (+36) the builder expects.
struct FakeTracer : INavTracer {
	// Surfaces (top heights) at a column.  Returns false for void (trench).
	bool SurfacesAt(float x, float y, float out[4], int &count) const
	{
		count = 0;
		// Trench across the middle (jumpable gap), except far side.
		if (x > 480.0f && x < 575.0f && y > -1000.0f && y < 400.0f) {
			return false; // void
		}
		// Solid block plateau (200 high) with a gap at y > 640.
		if (x > 640.0f && x < 730.0f && y < 640.0f) {
			out[count++] = 200.0f;
			return true;
		}
		out[count++] = 0.0f;
		return true;
	}
	bool HasSurfaceNear(float x, float y, float surfaceZ) const
	{
		float s[4];
		int n = 0;
		if (!SurfacesAt(x, y, s, n)) return false;
		for (int i = 0; i < n; i++)
			if (fabsf(s[i] - surfaceZ) < 2.0f) return true;
		return false;
	}
	float TopSurfaceAt(float x, float y, bool &exists) const
	{
		float s[4];
		int n = 0;
		exists = SurfacesAt(x, y, s, n);
		if (!exists || n == 0) return 0;
		float best = -1e18f;
		for (int i = 0; i < n; i++) if (s[i] > best) best = s[i];
		return best;
	}

	bool ProbeFloor(float x, float y, float zTop, float zBottom,
		float &outFloorZ, float &outNormalZ, int &outContents) const
	{
		float s[4];
		int n = 0;
		if (!SurfacesAt(x, y, s, n)) return false;
		bool found = false;
		float best = 0;
		for (int i = 0; i < n; i++) {
			float originZ = s[i] + 36.0f;
			if (originZ <= zTop + 1.0f && originZ >= zBottom - 1.0f) {
				if (!found || originZ > best) { best = originZ; found = true; }
			}
		}
		if (!found) return false;
		outFloorZ = best;
		outNormalZ = 1.0f;
		outContents = -2; // CONTENTS_SOLID-ish ground
		return true;
	}
	bool HullFitsStanding(const Vec3 &pos) const
	{
		return HasSurfaceNear(pos.x, pos.y, pos.z - 36.0f);
	}
	bool HullFitsCrouching(const Vec3 &pos) const
	{
		// Ducking fits anywhere the standing origin does, and also
		// with a lower ceiling - fake world has no ceilings.
		return HullFitsStanding(pos);
	}
	bool SegmentWalkable(const Vec3 &a, const Vec3 &b) const
	{
		float dist = Distance2D(a, b);
		int steps = (int)ceilf(dist / 24.0f);
		if (steps < 1) steps = 1;
		float prevZ = a.z;
		for (int i = 1; i <= steps; i++) {
			float t = (float)i / (float)steps;
			float x = Lerp(a.x, b.x, t), y = Lerp(a.y, b.y, t);
			float ez = Lerp(a.z, b.z, t);
			bool exists;
			float top = TopSurfaceAt(x, y, exists);
			if (!exists) return false;
			float oz = top + 36.0f;
			if (fabsf(oz - ez) > 36.0f) return false;
			if (i > 1 && fabsf(oz - prevZ) > 42.0f) return false;
			prevZ = oz;
		}
		return true;
	}
	bool SegmentJumpable(const Vec3 &a, const Vec3 &b) const
	{
		float dist = Distance2D(a, b);
		int steps = (int)ceilf(dist / 20.0f);
		if (steps < 2) steps = 2;
		for (int i = 1; i < steps; i++) {
			float t = (float)i / (float)steps;
			float x = Lerp(a.x, b.x, t), y = Lerp(a.y, b.y, t);
			float feetZ = Lerp(a.z, b.z, t) - 36.0f + 4.0f * t * (1.0f - t) * 42.0f;
			bool exists;
			float top = TopSurfaceAt(x, y, exists);
			if (exists && top > feetZ + 4.0f) return false; // arc clips the block
		}
		return true;
	}
	bool SegmentFallClear(const Vec3 &a, const Vec3 &b) const
	{
		float dist = Distance2D(a, b);
		int steps = (int)ceilf(dist / 20.0f);
		if (steps < 1) steps = 1;
		for (int i = 1; i < steps; i++) {
			float t = (float)i / (float)steps;
			float x = Lerp(a.x, b.x, t), y = Lerp(a.y, b.y, t);
			float feetZ = Lerp(a.z, b.z, t) - 36.0f;
			bool exists;
			float top = TopSurfaceAt(x, y, exists);
			if (exists && top > feetZ + 4.0f) return false;
		}
		return true;
	}
	bool PointInWater(const Vec3 &) const { return false; }
};

static void TestNavBuilder()
{
	// Classifier checks first (cheap).
	{
		int wid, pool;
		float value;
		CHECK(ClassifyInterest("weapon_mp5", wid, pool, value) == IP_WEAPON && wid == WID_MP5,
			"classify mp5");
		CHECK(ClassifyInterest("ammo_9mmclip", wid, pool, value) == IP_AMMO && pool == AP_9MM,
			"classify 9mm ammo");
		CHECK(ClassifyInterest("item_healthkit", wid, pool, value) == IP_HEALTH, "classify health");
		CHECK(ClassifyInterest("func_ladder", wid, pool, value) == -1, "ladder not interest");
	}

	FakeTracer tracer;
	Vec<WorldEntInfo> ents;
	WorldEntInfo e;
	StrCopy(e.classname, (int)sizeof(e.classname), "info_player_deathmatch");
	e.origin = Vec3(100, 100, 36); // origin-space spawn
	ents.Push(e);
	StrCopy(e.classname, (int)sizeof(e.classname), "info_player_deathmatch");
	e.origin = Vec3(900, 900, 36);
	ents.Push(e);
	StrCopy(e.classname, (int)sizeof(e.classname), "func_ladder");
	e.origin = Vec3(708, 300, 100);
	e.mins = Vec3(700, 292, 36);
	e.maxs = Vec3(716, 308, 236);
	ents.Push(e);
	StrCopy(e.classname, (int)sizeof(e.classname), "weapon_mp5");
	e.origin = Vec3(200, 200, 46);
	e.mins = e.maxs = e.origin;
	ents.Push(e);
	StrCopy(e.classname, (int)sizeof(e.classname), "item_healthkit");
	e.origin = Vec3(800, 200, 46);
	e.mins = e.maxs = e.origin;
	ents.Push(e);

	NavGraph graph;
	NavBuildParams params;
	NavBuildStats stats;
	Vec3 bmins(-100, -100, -200), bmaxs(1100, 1100, 700);
	bool ok = BuildNavGraph(tracer, ents.Data(), ents.Size(), bmins, bmaxs, graph, params, stats);
	CHECK(ok, "builder produced a graph");
	CHECK(graph.NodeCount() > 100, "builder sampled many nodes");
	CHECK(stats.edgesJump > 0, "builder created jump edges over the trench");
	CHECK(stats.edgesLadder > 0, "builder created ladder edges");

	// Interest points snapped.
	bool sawMp5 = false, sawHealth = false, sawCamp = false;
	int ladderEdges = 0;
	for (int i = 0; i < graph.Interest().Size(); i++) {
		const InterestPoint &ip = graph.Interest()[i];
		if (ip.kind == IP_WEAPON && ip.wid == WID_MP5) sawMp5 = true;
		if (ip.kind == IP_HEALTH) sawHealth = true;
		if (ip.kind == IP_CAMP) sawCamp = true;
	}
	for (int n = 0; n < graph.NodeCount(); n++)
		for (int ei = 0; ei < graph.Node(n).edges.Size(); ei++)
			if (graph.Node(n).edges[ei].flags & EF_LADDER) ladderEdges++;
	CHECK(sawMp5, "mp5 interest point present");
	CHECK(sawHealth, "health interest point present");
	CHECK(sawCamp, "camp interest points generated");
	CHECK(ladderEdges > 0, "ladder edges in graph");

	// Path across the map exists (possibly jumping the trench).
	PathOptions opt;
	Vec<PathPoint> path;
	bool pathOk = graph.FindPathBetween(Vec3(120, 120, 36), Vec3(880, 880, 36), path, opt, 0.0f, 300.0f);
	CHECK(pathOk && path.Size() >= 2, "cross-map path exists");

	// Path from west to east at y=200 must detour: the plateau block
	// spans x 640..730 for y<640, so a flat route is impossible; the
	// path must climb over via the gap (maxY > 640) or fall edges.
	Vec<PathPoint> path2;
	bool path2Ok = graph.FindPathBetween(Vec3(200, 300, 36), Vec3(800, 300, 236), path2, opt, 0.0f, 300.0f);
	CHECK(path2Ok, "path to plateau exists");
	float maxY = -1e9f;
	for (int i = 0; i < path2.Size(); i++)
		if (path2[i].pos.y > maxY) maxY = path2[i].pos.y;
	CHECK(maxY > 600.0f, "path detours around the block through the gap");
}

// ------------------------------------------------------------- brain
struct FakeWorld : IBotWorld {
	NavGraph *graph;
	bool FindPath(const Vec3 &from, const Vec3 &to, Vec<PathPoint> &out, float now)
	{
		PathOptions opt;
		if (!graph->FindPathBetween(from, to, out, opt, now, 400.0f))
			return false;
		return true;
	}
	int NearestNode(const Vec3 &pos, float maxDist) const { return graph->NearestNode(pos, maxDist); }
	int RandomFarNode(Rng &rng, const Vec3 &from, float minDist) const
	{
		return graph->RandomFarNode(rng, from, minDist);
	}
	Vec3 NodePos(int node) const { return graph->Node(node).pos; }
	void BlockEdgeNear(const Vec3 &a, const Vec3 &b, float until)
	{
		int na = graph->NearestNode(a, 250.0f);
		int nb = graph->NearestNode(b, 250.0f);
		if (na >= 0 && nb >= 0) graph->BlockEdge(na, nb, until);
	}
	bool LosClear(const Vec3 &, const Vec3 &) const { return true; }
};

static NavGraph MakeGridGraph(int nx, int ny, float step)
{
	NavGraph g;
	for (int y = 0; y < ny; y++)
		for (int x = 0; x < nx; x++)
			g.AddNode(Vec3(x * step, y * step, 36.0f), NF_NONE);
	for (int y = 0; y < ny; y++)
		for (int x = 0; x < nx; x++) {
			int id = y * nx + x;
			if (x + 1 < nx) g.AddEdge(id, id + 1, step, EF_NORMAL);
			if (y + 1 < ny) g.AddEdge(id, id + nx, step, EF_NORMAL);
		}
	g.BuildIndex(160.0f);
	return g;
}

static void FillBaseSense(BotSense &s, float now, const Vec3 &pos)
{
	s.now = now;
	s.frameDt = 0.05f;
	s.pos = pos;
	s.eyePos = Vec3(pos.x, pos.y, pos.z + 34.0f);
	s.velocity = Vec3(0, 0, 0);
	s.health = 100;
	s.armor = 0;
	s.alive = true;
	s.onGround = true;
	s.ducked = false;
	s.inWater = false;
	s.viewPitch = 0;
	s.viewYaw = 0;
	s.weaponsMask = (1 << WID_CROWBAR) | (1 << WID_MP5) | (1 << WID_GLOCK);
	s.currentWeapon = WID_MP5;
	s.enemyCount = 0;
	s.noiseCount = 0;
	s.pickupCount = 0;
	s.lastDamager = -1;
	s.lastDamageTime = -1000.0f;
}

static void TestBrainCombat()
{
	NavGraph graph = MakeGridGraph(12, 12, 100.0f);
	FakeWorld world;
	world.graph = &graph;

	{
		// Elite bot engaging a visible enemy 200u away: must come to
		// face the target and fire within ~1.2s.
		Bot bot;
		Rng prng(5);
		bot.Init(1, "EliteBot", 95.0f, prng);
		bool fired = false;
		float firedAt = -1;
		float yawErrAtFire = 1e9f;
		for (int frame = 0; frame < 60; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.viewYaw = 0.0f; // enemy is +X: yaw 0 already faces it... offset:
			s.viewYaw = 90.0f; // start facing away (+Y) to test turning
			EnemySense &e = s.enemies[0];
			e.index = 2;
			e.alive = true;
			e.visible = true;
			e.pos = Vec3(700, 500, 36);
			e.eyePos = Vec3(700, 500, 70);
			e.velocity = Vec3(0, 0, 0);
			e.dist = 200.0f;
			e.health = 100;
			e.weapon = WID_MP5;
			e.firing = false;
			s.enemyCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			if ((cmd.buttons & IN_ATTACK) && !fired) {
				fired = true;
				firedAt = s.now;
				yawErrAtFire = fabsf(AngleDiff(0.0f, cmd.viewAngles.y));
			}
		}
		CHECK(fired, "elite bot fires at visible enemy");
		CHECK(firedAt < 1.2f, "elite bot reacts quickly");
		CHECK(yawErrAtFire < 25.0f, "elite bot is aimed at target when firing");
	}

	{
		// Recruit must NOT fire immediately (reaction delay).
		Bot bot;
		Rng prng(6);
		bot.Init(1, "RecruitBot", 8.0f, prng);
		bool firedEarly = false;
		for (int frame = 0; frame < 8; frame++) { // first 0.4s
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.viewYaw = 90.0f;
			EnemySense &e = s.enemies[0];
			e.index = 2;
			e.alive = true;
			e.visible = true;
			e.pos = Vec3(700, 500, 36);
			e.eyePos = Vec3(700, 500, 70);
			e.dist = 200.0f;
			e.health = 100;
			e.weapon = WID_MP5;
			s.enemyCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			if (cmd.buttons & IN_ATTACK) firedEarly = true;
		}
		CHECK(!firedEarly, "recruit bot respects reaction delay");
	}
}

static void TestBrainEmptyWeaponSwitch()
{
	NavGraph graph = MakeGridGraph(12, 12, 100.0f);
	FakeWorld world;
	world.graph = &graph;

	{
		// MP5+Glock share one believed 9mm pool.  Once the estimate
		// is spent firing, the bot must abandon the dry guns for the
		// crowbar instead of clicking forever.  (The harness never
		// actually switches currentWeapon, so we watch the commands.)
		Bot bot;
		Rng prng(21);
		bot.Init(1, "DryBot", 50.0f, prng);
		bool sawCrowbarCmd = false;
		bool firedAfterDry = false;
		for (int frame = 0; frame < 600; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.viewYaw = 0.0f;
			s.weaponsMask = (1 << WID_CROWBAR) | (1 << WID_MP5) | (1 << WID_GLOCK);
			s.currentWeapon = WID_MP5;
			EnemySense &e = s.enemies[0];
			e.index = 2;
			e.alive = true;
			e.visible = true;
			e.pos = Vec3(700, 500, 36);
			e.eyePos = Vec3(700, 500, 70);
			e.velocity = Vec3(0, 0, 0);
			e.dist = 200.0f;
			e.health = 100;
			e.weapon = WID_MP5;
			e.firing = false;
			s.enemyCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			if (cmd.weaponCmd[0] && StrEqual(cmd.weaponCmd, "weapon_crowbar"))
				sawCrowbarCmd = true;
			if (sawCrowbarCmd && (cmd.buttons & IN_ATTACK))
				firedAfterDry = true;
		}
		CHECK(sawCrowbarCmd, "bot abandons dry guns for the crowbar");
		CHECK(!firedAfterDry, "bot stops firing the dry gun after switching away");
	}

	{
		// Dry shotgun, loaded Glock in the same inventory: switch to
		// the weapon that still has believed ammo.
		Bot bot;
		Rng prng(22);
		bot.Init(1, "DryShot", 50.0f, prng);
		bool sawGlockCmd = false;
		for (int frame = 0; frame < 600; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.viewYaw = 0.0f;
			s.weaponsMask = (1 << WID_CROWBAR) | (1 << WID_GLOCK) | (1 << WID_SHOTGUN);
			s.currentWeapon = WID_SHOTGUN;
			EnemySense &e = s.enemies[0];
			e.index = 2;
			e.alive = true;
			e.visible = true;
			e.pos = Vec3(700, 500, 36);
			e.eyePos = Vec3(700, 500, 70);
			e.velocity = Vec3(0, 0, 0);
			e.dist = 200.0f;
			e.health = 100;
			e.weapon = WID_MP5;
			e.firing = false;
			s.enemyCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			if (cmd.weaponCmd[0] && StrEqual(cmd.weaponCmd, "weapon_glock"))
				sawGlockCmd = true;
		}
		CHECK(sawGlockCmd, "bot switches dry shotgun to loaded glock");
	}
}

static void TestBrainGarg()
{
	NavGraph graph = MakeGridGraph(12, 12, 100.0f);
	FakeWorld world;
	world.graph = &graph;

	{
		// Gargantua active but unseen: bot should head-hunt its
		// last known position instead of exploring/camping.
		Bot bot;
		Rng prng(31);
		bot.Init(1, "GargHunter", 50.0f, prng);
		for (int frame = 0; frame < 40; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.gargActive = true;
			s.gargPos = Vec3(950, 500, 36);
			BotCmd cmd;
			bot.Think(s, world, cmd);
		}
		CHECK(bot.Goal() == GOAL_HUNT, "bot hunts gargantua position when active");
	}

	{
		// Gargantua visible BEHIND the bot (outside FOV): index 0 is
		// FOV-exempt, so the bot turns and engages it anyway.  The
		// bot carries an RPG - bullet guns are filtered out while
		// a gargantua is up (see third block).
		Bot bot;
		Rng prng(32);
		bot.Init(1, "GargTurner", 50.0f, prng);
		bool fired = false;
		float yawErrAtFire = 1e9f;
		for (int frame = 0; frame < 160; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(1000, 500, 36));
			s.weaponsMask = (1 << WID_CROWBAR) | (1 << WID_RPG);
			s.currentWeapon = WID_RPG;
			s.viewYaw = 0.0f; // facing +X; gargantua is at -X (behind)
			s.gargActive = true;
			s.gargPos = Vec3(100, 500, 36);
			EnemySense &e = s.enemies[0];
			e.index = 0;
			e.alive = true;
			e.visible = true;
			e.pos = Vec3(100, 500, 36);
			e.eyePos = Vec3(100, 500, 140);
			e.velocity = Vec3(0, 0, 0);
			e.dist = 900.0f;
			e.health = 900;
			e.weapon = WID_NONE;
			e.firing = false;
			s.enemyCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			if ((cmd.buttons & IN_ATTACK) && !fired) {
				fired = true;
				yawErrAtFire = fabsf(AngleDiff(180.0f, cmd.viewAngles.y));
			}
		}
		CHECK(fired, "bot turns and fires at gargantua behind it");
		CHECK(yawErrAtFire < 30.0f, "bot is facing gargantua when firing");
	}

	{
		// Only bullet guns vs a gargantua: the bot must not keep
		// shooting (99% resist in the game DLL).  The brain
		// filters to garg-effective weapons, leaving the crowbar.
		Bot bot;
		Rng prng(33);
		bot.Init(1, "GargBullet", 50.0f, prng);
		bool switchedToCrowbar = false;
		bool firedMp5Late = false;
		int currentWeapon = WID_MP5; // mimic the game applying switches
		for (int frame = 0; frame < 160; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.currentWeapon = currentWeapon;
			s.viewYaw = 0.0f;
			s.gargActive = true;
			s.gargPos = Vec3(900, 500, 36);
			EnemySense &e = s.enemies[0];
			e.index = 0;
			e.alive = true;
			e.visible = true;
			e.pos = Vec3(900, 500, 36);
			e.eyePos = Vec3(900, 500, 150);
			e.velocity = Vec3(0, 0, 0);
			e.dist = 400.0f;
			e.health = 900;
			e.weapon = WID_NONE;
			e.firing = false;
			s.enemyCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			if (cmd.weaponCmd[0] && StrEqual(cmd.weaponCmd, "weapon_crowbar")) {
				switchedToCrowbar = true;
				currentWeapon = WID_CROWBAR;
			}
			if (frame > 15 && (cmd.buttons & IN_ATTACK) &&
			    currentWeapon == WID_MP5)
				firedMp5Late = true;
		}
		CHECK(switchedToCrowbar, "bot abandons bullet gun vs gargantua");
		CHECK(!firedMp5Late, "bot stops wasting bullets on gargantua");
	}
}

static void TestBrainDoors()
{
	NavGraph graph = MakeGridGraph(12, 12, 100.0f);
	FakeWorld world;
	world.graph = &graph;

	// Bot paths east to a weapon pickup; a closed door blocks it
	// for 2s, then opens.  Expected: stop on its own side (no
	// creeping, no backing), face the door and pulse +use, then
	// proceed once the way is clear.
	Bot bot;
	Rng prng(41);
	bot.Init(1, "DoorBot", 50.0f, prng);
	bool stoppedWhileClosed = false;
	bool pressedUse = false;
	bool backedWhileClosed = false;
	bool movedAfterOpen = false;
	for (int frame = 0; frame < 140; frame++) {
		BotSense s;
		FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
		s.weaponsMask = (1 << WID_CROWBAR);
		s.currentWeapon = WID_CROWBAR;
		s.viewYaw = 0.0f; // facing +X, toward pickup and door
		PickupSense &p = s.pickups[0];
		p.kind = IP_WEAPON;
		p.wid = WID_RPG;
		p.taken = false;
		p.pos = Vec3(950, 500, 36);
		p.dist = 450.0f;
		s.pickupCount = 1;
		bool closed = frame >= 10 && frame < 50;
		if (closed) {
			s.doorAhead = true;
			s.doorPos = Vec3(580, 500, 70);
		}
		BotCmd cmd;
		bot.Think(s, world, cmd);
		if (closed) {
			if (cmd.forwardMove == 0.0f && cmd.sideMove == 0.0f)
				stoppedWhileClosed = true;
			if (cmd.buttons & 0x0020)
				pressedUse = true;
			if (cmd.forwardMove < 0.0f || cmd.sideMove < 0.0f)
				backedWhileClosed = true;
		}
		if (frame >= 50 && cmd.forwardMove > 0.1f)
			movedAfterOpen = true;
	}
	CHECK(stoppedWhileClosed, "bot stops at closed door on its own side");
	CHECK(pressedUse, "bot pulses +use facing the door");
	CHECK(!backedWhileClosed, "bot does not back into the door interaction");
	CHECK(movedAfterOpen, "bot proceeds once the door opens");
}

static void TestBrainGoals()
{
	NavGraph graph = MakeGridGraph(12, 12, 100.0f);
	FakeWorld world;
	world.graph = &graph;

	{
		// Hurt bot with a health pickup nearby -> HEAL goal.
		Bot bot;
		Rng prng(11);
		bot.Init(1, "HurtBot", 50.0f, prng);
		for (int frame = 0; frame < 20; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.health = 15.0f;
			PickupSense &p = s.pickups[0];
			p.kind = IP_HEALTH;
			p.pos = Vec3(650, 500, 36);
			p.dist = 150.0f;
			p.value = 100.0f;
			s.pickupCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
		}
		CHECK(bot.Goal() == GOAL_HEAL, "hurt bot seeks health");
	}

	{
		// Crowbar-only bot with an MP5 nearby -> PICKUP goal.
		Bot bot;
		Rng prng(12);
		bot.Init(1, "NewBot", 50.0f, prng);
		for (int frame = 0; frame < 20; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, Vec3(500, 500, 36));
			s.weaponsMask = (1 << WID_CROWBAR);
			s.currentWeapon = WID_CROWBAR;
			PickupSense &p = s.pickups[0];
			p.kind = IP_WEAPON;
			p.wid = WID_MP5;
			p.pos = Vec3(700, 500, 36);
			p.dist = 200.0f;
			p.value = 70.0f;
			s.pickupCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
		}
		CHECK(bot.Goal() == GOAL_PICKUP, "unarmed bot seeks a weapon");
	}

	{
		// Movement integration: bot pathing to a distant health pickup
		// actually closes the distance under simple kinematics.
		Bot bot;
		Rng prng(13);
		bot.Init(1, "Walker", 60.0f, prng);
		Vec3 pos(300, 500, 36);
		float yaw = 0.0f;
		for (int frame = 0; frame < 300; frame++) {
			BotSense s;
			FillBaseSense(s, frame * 0.05f, pos);
			s.health = 15.0f;
			s.viewYaw = yaw;
			PickupSense &p = s.pickups[0];
			p.kind = IP_HEALTH;
			p.pos = Vec3(900, 500, 36);
			p.dist = Distance(pos, p.pos);
			p.value = 100.0f;
			s.pickupCount = 1;
			BotCmd cmd;
			bot.Think(s, world, cmd);
			yaw = cmd.viewAngles.y;
			Vec3 fwd = AngleVectors(cmd.viewAngles.x, cmd.viewAngles.y);
			Vec3 right(fwd.y, -fwd.x, 0.0f); // matches our sidemove convention test-side
			right = Normalize2D(right);
			Vec3 fwd2 = Normalize2D(fwd);
			pos += fwd2 * (cmd.forwardMove * 220.0f * 0.05f);
			pos += right * (cmd.sideMove * 220.0f * 0.05f);
			pos.z = 36.0f;
			if (Distance2D(pos, Vec3(900, 500, 36)) < 90.0f) break;
		}
		CHECK(Distance2D(pos, Vec3(900, 500, 36)) < 220.0f, "bot walks toward its goal");
	}
}

int main()
{
	TestVec();
	TestRng();
	TestSkill();
	TestNavGraph();
	TestNavBuilder();
	TestBrainCombat();
	TestBrainEmptyWeaponSwitch();
	TestBrainGarg();
	TestBrainDoors();
	TestBrainGoals();
	printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
