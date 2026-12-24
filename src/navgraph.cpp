// navgraph.cpp - A* over the waypoint graph, smoothing, persistence.
#include "navgraph.h"

namespace hlab {

namespace {
const char kMagic[9] = "HLABNAV2"; // v2: door edges
const unsigned int kFormatVersion = 1;

bool WriteAll(FILE *f, const void *data, int bytes)
{
	return bytes == 0 || (int)fwrite(data, 1, (size_t)bytes, f) == bytes;
}
bool ReadAll(FILE *f, void *data, int bytes)
{
	return bytes == 0 || (int)fread(data, 1, (size_t)bytes, f) == bytes;
}
bool ReadU32(FILE *f, unsigned int &v) { return ReadAll(f, &v, 4); }
bool WriteU32(FILE *f, unsigned int v) { return WriteAll(f, &v, 4); }
bool ReadI32(FILE *f, int &v) { return ReadAll(f, &v, 4); }
bool WriteI32(FILE *f, int v) { return WriteAll(f, &v, 4); }
bool ReadF32(FILE *f, float &v) { return ReadAll(f, &v, 4); }
bool WriteF32(FILE *f, float v) { return WriteAll(f, &v, 4); }
bool ReadVec3(FILE *f, Vec3 &v) { return ReadF32(f, v.x) && ReadF32(f, v.y) && ReadF32(f, v.z); }
bool WriteVec3(FILE *f, const Vec3 &v) { return WriteF32(f, v.x) && WriteF32(f, v.y) && WriteF32(f, v.z); }

// Binary heap of (fScore, node) for A*.
struct HeapItem {
	float f;
	int node;
};
void HeapPush(Vec<HeapItem> &heap, const HeapItem &item)
{
	heap.Push(item);
	int i = heap.Size() - 1;
	while (i > 0) {
		int parent = (i - 1) / 2;
		if (heap[parent].f <= heap[i].f) break;
		HeapItem tmp = heap[parent];
		heap[parent] = heap[i];
		heap[i] = tmp;
		i = parent;
	}
}
bool HeapPop(Vec<HeapItem> &heap, HeapItem &out)
{
	if (heap.Empty()) return false;
	out = heap[0];
	int last = heap.Size() - 1;
	heap[0] = heap[last];
	heap.Pop();
	int i = 0;
	for (;;) {
		int left = i * 2 + 1, right = left + 1, smallest = i;
		if (left < heap.Size() && heap[left].f < heap[smallest].f) smallest = left;
		if (right < heap.Size() && heap[right].f < heap[smallest].f) smallest = right;
		if (smallest == i) break;
		HeapItem tmp = heap[smallest];
		heap[smallest] = heap[i];
		heap[i] = tmp;
		i = smallest;
	}
	return true;
}

float Heuristic(const NavNode &a, const NavNode &b)
{
	// Euclidean distance is admissible here: edge costs are always
	// >= geometric distance between their endpoints (multipliers >= 1).
	return Distance(a.pos, b.pos);
}

} // namespace

NavGraph::NavGraph()
	: m_bspSize(0), m_bspHash(0), m_cellSize(160.0f), m_indexBuilt(false), m_visitToken(0)
{
	m_mapName[0] = 0;
}

NavGraph::~NavGraph() {}

void NavGraph::Clear()
{
	m_nodes.Free();
	m_interest.Free();
	m_blocked.Free();
	m_indexBuckets.Free();
	m_indexEntries.Free();
	m_gScore.Free();
	m_cameFrom.Free();
	m_visitStamp.Free();
	m_visitToken = 0;
	m_indexBuilt = false;
	m_bspSize = 0;
	m_bspHash = 0;
	m_mapName[0] = 0;
	m_boundsMins = Vec3(0, 0, 0);
	m_boundsMaxs = Vec3(0, 0, 0);
}

int NavGraph::TotalEdgeCount() const
{
	int total = 0;
	for (int i = 0; i < m_nodes.Size(); i++)
		total += m_nodes[i].edges.Size();
	return total;
}

void NavGraph::SetMapSignature(const char *mapName, unsigned int bspSize, unsigned int bspHash)
{
	StrCopy(m_mapName, (int)sizeof(m_mapName), mapName ? mapName : "");
	m_bspSize = bspSize;
	m_bspHash = bspHash;
}

int NavGraph::AddNode(const Vec3 &pos, int flags)
{
	NavNode n;
	n.pos = pos;
	n.flags = flags;
	m_nodes.Push(n);
	return m_nodes.Size() - 1;
}

static int FindDirectedEdge(const NavNode &node, int to)
{
	for (int i = 0; i < node.edges.Size(); i++)
		if (node.edges[i].to == to) return i;
	return -1;
}

void NavGraph::AddEdge(int a, int b, float cost, int flags, bool bidirectional)
{
	if (a < 0 || b < 0 || a >= m_nodes.Size() || b >= m_nodes.Size() || a == b)
		return;
	int existing = FindDirectedEdge(m_nodes[a], b);
	if (existing >= 0) {
		if (cost < m_nodes[a].edges[existing].cost) {
			m_nodes[a].edges[existing].cost = cost;
			m_nodes[a].edges[existing].flags = flags;
		}
	} else {
		m_nodes[a].edges.Push(NavEdge(b, cost, flags));
	}
	if (bidirectional) {
		int existingB = FindDirectedEdge(m_nodes[b], a);
		if (existingB >= 0) {
			if (cost < m_nodes[b].edges[existingB].cost) {
				m_nodes[b].edges[existingB].cost = cost;
				m_nodes[b].edges[existingB].flags = flags;
			}
		} else {
			m_nodes[b].edges.Push(NavEdge(a, cost, flags));
		}
	}
}

int NavGraph::EdgeFlagsBetween(int a, int b) const
{
	if (a < 0 || a >= m_nodes.Size()) return -1;
	int i = FindDirectedEdge(m_nodes[a], b);
	return i >= 0 ? m_nodes[a].edges[i].flags : -1;
}

float NavGraph::EdgeCostBetween(int a, int b) const
{
	if (a < 0 || a >= m_nodes.Size()) return -1.0f;
	int i = FindDirectedEdge(m_nodes[a], b);
	return i >= 0 ? m_nodes[a].edges[i].cost : -1.0f;
}

void NavGraph::CellOf(const Vec3 &pos, int &cx, int &cy, int &cz) const
{
	cx = (int)floorf(pos.x / m_cellSize);
	cy = (int)floorf(pos.y / m_cellSize);
	cz = (int)floorf(pos.z / m_cellSize);
}

unsigned int NavGraph::CellHash(int cx, int cy, int cz) const
{
	unsigned int h = 2166136261u;
	h ^= (unsigned int)(cx * 73856093);
	h ^= (unsigned int)(cy * 19349663);
	h ^= (unsigned int)(cz * 83492791);
	h *= 16777619u;
	return h;
}

void NavGraph::BuildIndex(float cellSize)
{
	m_cellSize = cellSize > 8.0f ? cellSize : 160.0f;
	m_indexBuilt = false;
	m_indexEntries.Free();
	m_indexBuckets.Free();
	int n = m_nodes.Size();
	if (n == 0) return;
	int buckets = 16;
	while (buckets < n * 2) buckets *= 2;
	m_indexBuckets.Resize(buckets);
	for (int i = 0; i < buckets; i++) m_indexBuckets[i] = -1;
	m_indexEntries.Reserve(n);
	for (int i = 0; i < n; i++) {
		int cx, cy, cz;
		CellOf(m_nodes[i].pos, cx, cy, cz);
		GridEntry e;
		e.cx = cx; e.cy = cy; e.cz = cz; e.node = i;
		unsigned int h = CellHash(cx, cy, cz) & (unsigned int)(buckets - 1);
		e.next = m_indexBuckets[(int)h];
		m_indexBuckets[(int)h] = m_indexEntries.Size();
		m_indexEntries.Push(e);
	}
	m_indexBuilt = true;
}

int NavGraph::NearestNodeLinear(const Vec3 &pos, float maxDist) const
{
	int best = -1;
	float bestD2 = maxDist * maxDist;
	for (int i = 0; i < m_nodes.Size(); i++) {
		float d2 = LengthSquared(m_nodes[i].pos - pos);
		if (d2 < bestD2) {
			bestD2 = d2;
			best = i;
		}
	}
	return best;
}

int NavGraph::NearestNode(const Vec3 &pos, float maxDist) const
{
	if (m_nodes.Empty()) return -1;
	if (!m_indexBuilt) return NearestNodeLinear(pos, maxDist);
	int best = -1;
	float bestD2 = maxDist * maxDist;
	int pcx, pcy, pcz;
	CellOf(pos, pcx, pcy, pcz);
	int range = (int)ceilf(maxDist / m_cellSize);
	unsigned int mask = (unsigned int)(m_indexBuckets.Size() - 1);
	for (int dx = -range; dx <= range; dx++)
	for (int dy = -range; dy <= range; dy++)
	for (int dz = -range; dz <= range; dz++) {
		int cx = pcx + dx, cy = pcy + dy, cz = pcz + dz;
		unsigned int h = CellHash(cx, cy, cz) & mask;
		for (int ei = m_indexBuckets[(int)h]; ei >= 0; ei = m_indexEntries[ei].next) {
			const GridEntry &e = m_indexEntries[ei];
			if (e.cx != cx || e.cy != cy || e.cz != cz) continue;
			float d2 = LengthSquared(m_nodes[e.node].pos - pos);
			if (d2 < bestD2) {
				bestD2 = d2;
				best = e.node;
			}
		}
	}
	return best;
}

bool NavGraph::EdgeBlocked(int a, int b, float nowTime) const
{
	for (int i = 0; i < m_blocked.Size(); i++) {
		const TempBlockedEdge &be = m_blocked[i];
		if (be.until > nowTime &&
			((be.a == a && be.b == b) || (be.a == b && be.b == a)))
			return true;
	}
	return false;
}

float NavGraph::EdgeCostAdjusted(const NavEdge &e, const PathOptions &opt) const
{
	float mult = 1.0f;
	if (e.flags & EF_JUMP) mult += opt.jumpPenalty;
	if (e.flags & EF_FALL) mult += opt.fallPenalty;
	if (e.flags & EF_LADDER) mult += opt.ladderPenalty;
	if (e.flags & EF_WATER) mult += opt.waterPenalty;
	if (e.flags & EF_CROUCH) mult += opt.crouchPenalty;
	if (e.flags & EF_DOOR) mult += opt.doorPenalty;
	return e.cost * mult;
}

bool NavGraph::FindPath(int startNode, int goalNode, Vec<PathPoint> &outPath,
	const PathOptions &options, float nowTime) const
{
	outPath.Clear();
	const int n = m_nodes.Size();
	if (n == 0 || startNode < 0 || goalNode < 0 || startNode >= n || goalNode >= n)
		return false;
	if (startNode == goalNode) {
		PathPoint pp;
		pp.pos = m_nodes[startNode].pos;
		pp.node = startNode;
		outPath.Push(pp);
		return true;
	}

	// Timestamped scratch arrays avoid reallocation per search.
	m_gScore.Resize(n);
	m_cameFrom.Resize(n);
	m_visitStamp.Resize(n);
	m_visitToken++;
	if (m_visitToken == 0x7fffffff) { // extreme corner: reset stamps
		for (int i = 0; i < n; i++) m_visitStamp[i] = 0;
		m_visitToken = 1;
	}
	const int token = m_visitToken;
	Vec<HeapItem> open;
	HeapItem startItem;
	startItem.f = Heuristic(m_nodes[startNode], m_nodes[goalNode]);
	startItem.node = startNode;
	HeapPush(open, startItem);
	m_visitStamp[startNode] = token;
	m_gScore[startNode] = 0.0f;
	m_cameFrom[startNode] = -1;

	bool found = false;
	while (!open.Empty()) {
		HeapItem cur;
		HeapPop(open, cur);
		int node = cur.node;
		if (m_visitStamp[node] != token) continue; // stale entry guard
		if (node == goalNode) { found = true; break; }
		const NavNode &nn = m_nodes[node];
		for (int ei = 0; ei < nn.edges.Size(); ei++) {
			const NavEdge &edge = nn.edges[ei];
			int nb = edge.to;
			if (nb < 0 || nb >= n) continue;
			if (EdgeBlocked(node, nb, nowTime)) continue;
			float tentative = m_gScore[node] + EdgeCostAdjusted(edge, options);
			if (m_visitStamp[nb] != token || tentative < m_gScore[nb]) {
				m_visitStamp[nb] = token;
				m_gScore[nb] = tentative;
				m_cameFrom[nb] = node;
				HeapItem item;
				item.f = tentative + Heuristic(m_nodes[nb], m_nodes[goalNode]);
				item.node = nb;
				HeapPush(open, item);
			}
		}
	}
	if (!found) {
		outPath.Clear();
		return false;
	}
	// Reconstruct goal -> start, then reverse.
	Vec<int> revNodes;
	int at = goalNode;
	while (at != -1) {
		revNodes.Push(at);
		if (at == startNode) break;
		at = m_cameFrom[at];
	}
	if (at != startNode) {
		outPath.Clear();
		return false;
	}
	for (int i = revNodes.Size() - 1; i >= 0; i--) {
		PathPoint pp;
		pp.node = revNodes[i];
		pp.pos = m_nodes[pp.node].pos;
		if (i >= 0 && pp.node != startNode) {
			int prev = (i + 1 < revNodes.Size()) ? revNodes[i + 1] : -1;
			// revNodes is goal-first; the predecessor in travel order is
			// the next entry in this reversed array.
			pp.edgeFlags = prev >= 0 ? EdgeFlagsBetween(prev, pp.node) : 0;
			pp.edgeCost = prev >= 0 ? EdgeCostBetween(prev, pp.node) : 0.0f;
			if (pp.edgeFlags < 0) pp.edgeFlags = 0;
		}
		outPath.Push(pp);
	}
	return true;
}

bool NavGraph::FindPathBetween(const Vec3 &from, const Vec3 &to, Vec<PathPoint> &outPath,
	const PathOptions &options, float nowTime, float snapDist) const
{
	int a = NearestNode(from, snapDist);
	int b = NearestNode(to, snapDist);
	if (a < 0 || b < 0) {
		outPath.Clear();
		return false;
	}
	if (!FindPath(a, b, outPath, options, nowTime))
		return false;
	// Replace the first/last points with the exact request positions
	// when they lie reasonably close to their snapped node.
	if (!outPath.Empty() && Distance(from, outPath[0].pos) <= snapDist)
		outPath[0].pos = from;
	if (!outPath.Empty() && Distance(to, outPath.Back().pos) <= snapDist)
		outPath.Back().pos = to;
	return true;
}

void NavGraph::SmoothPath(Vec<PathPoint> &path, WalkSegmentFn walkable, void *ctx) const
{
	if (!walkable || path.Size() < 3) return;
	Vec<PathPoint> out;
	int anchor = 0;
	out.Push(path[0]);
	while (anchor < path.Size() - 1) {
		// Never smooth across a manoeuvre: land exactly on the point
		// reached by a jump/fall/ladder edge, then restart from it.
		int farthest = anchor + 1;
		for (int probe = path.Size() - 1; probe > anchor + 1; probe--) {
			if (path[probe].edgeFlags & (EF_JUMP | EF_FALL | EF_LADDER))
				continue; // do not skip over this point
			if (walkable(ctx, path[anchor].pos, path[probe].pos)) {
				farthest = probe;
				break;
			}
		}
		out.Push(path[farthest]);
		anchor = farthest;
	}
	path.Clear();
	for (int i = 0; i < out.Size(); i++)
		path.Push(out[i]);
}

void NavGraph::BlockEdge(int a, int b, float untilTime)
{
	if (a < 0 || b < 0) return;
	for (int i = 0; i < m_blocked.Size(); i++) {
		if ((m_blocked[i].a == a && m_blocked[i].b == b) ||
			(m_blocked[i].a == b && m_blocked[i].b == a)) {
			if (untilTime > m_blocked[i].until) m_blocked[i].until = untilTime;
			return;
		}
	}
	m_blocked.Push(TempBlockedEdge(a, b, untilTime));
}

void NavGraph::PruneBlocked(float nowTime)
{
	for (int i = m_blocked.Size() - 1; i >= 0; i--)
		if (m_blocked[i].until <= nowTime)
			m_blocked.RemoveSwap(i);
}

int NavGraph::RandomFarNode(Rng &rng, const Vec3 &from, float minDist) const
{
	if (m_nodes.Empty()) return -1;
	int best = -1;
	float bestD = minDist;
	for (int tries = 0; tries < 24; tries++) {
		int cand = rng.RangeInt(0, m_nodes.Size() - 1);
		float d = Distance(m_nodes[cand].pos, from);
		if (d > bestD) {
			bestD = d;
			best = cand;
			if (d > minDist * 2.5f) break;
		}
	}
	if (best < 0) best = rng.RangeInt(0, m_nodes.Size() - 1);
	return best;
}

bool NavGraph::Save(const char *path) const
{
	FILE *f = fopen(path, "wb");
	if (!f) return false;
	bool ok = true;
	ok = ok && WriteAll(f, kMagic, 8);
	ok = ok && WriteU32(f, kFormatVersion);
	ok = ok && WriteU32(f, (unsigned int)m_nodes.Size());
	ok = ok && WriteU32(f, (unsigned int)TotalEdgeCount());
	ok = ok && WriteVec3(f, m_boundsMins) && WriteVec3(f, m_boundsMaxs);
	ok = ok && WriteU32(f, m_bspSize) && WriteU32(f, m_bspHash);
	char nameBuf[64];
	memset(nameBuf, 0, sizeof(nameBuf));
	StrCopy(nameBuf, (int)sizeof(nameBuf), m_mapName);
	ok = ok && WriteAll(f, nameBuf, 64);
	for (int i = 0; ok && i < m_nodes.Size(); i++) {
		const NavNode &n = m_nodes[i];
		ok = ok && WriteVec3(f, n.pos) && WriteU32(f, (unsigned int)n.flags);
	}
	for (int i = 0; ok && i < m_nodes.Size(); i++) {
		const NavNode &n = m_nodes[i];
		ok = ok && WriteU32(f, (unsigned int)n.edges.Size());
		for (int e = 0; ok && e < n.edges.Size(); e++) {
			ok = ok && WriteI32(f, n.edges[e].to) && WriteF32(f, n.edges[e].cost) &&
				WriteU32(f, (unsigned int)n.edges[e].flags);
		}
	}
	ok = ok && WriteU32(f, (unsigned int)m_interest.Size());
	for (int i = 0; ok && i < m_interest.Size(); i++) {
		const InterestPoint &ip = m_interest[i];
		ok = ok && WriteVec3(f, ip.pos) && WriteI32(f, ip.node) && WriteI32(f, ip.kind) &&
			WriteI32(f, ip.wid) && WriteI32(f, ip.ammoPool) && WriteF32(f, ip.value);
	}
	fclose(f);
	return ok;
}

bool NavGraph::Load(const char *path, const char *mapName, unsigned int bspSize, unsigned int bspHash)
{
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	bool ok = true;
	char magic[8];
	ok = ok && ReadAll(f, magic, 8) && memcmp(magic, kMagic, 8) == 0;
	unsigned int version = 0, nodeCount = 0, edgeTotal = 0;
	ok = ok && ReadU32(f, version) && version == kFormatVersion;
	ok = ok && ReadU32(f, nodeCount) && ReadU32(f, edgeTotal);
	if (nodeCount > 200000u) ok = false; // sanity cap against corrupt files
	Vec3 mins, maxs;
	ok = ok && ReadVec3(f, mins) && ReadVec3(f, maxs);
	unsigned int storedSize = 0, storedHash = 0;
	ok = ok && ReadU32(f, storedSize) && ReadU32(f, storedHash);
	char storedName[65];
	memset(storedName, 0, sizeof(storedName));
	ok = ok && ReadAll(f, storedName, 64);
	// Signature must match the live map, otherwise the cache describes
	// a different brush layout and is worse than useless.
	if (ok && (storedSize != bspSize || storedHash != bspHash ||
			(mapName && !StrEqualCI(storedName, mapName))))
		ok = false;
	if (!ok) {
		fclose(f);
		return false;
	}
	Clear();
	SetMapSignature(mapName ? mapName : storedName, bspSize, bspHash);
	m_boundsMins = mins;
	m_boundsMaxs = maxs;
	m_nodes.Resize((int)nodeCount);
	for (unsigned int i = 0; ok && i < nodeCount; i++) {
		unsigned int flags = 0;
		ok = ok && ReadVec3(f, m_nodes[(int)i].pos) && ReadU32(f, flags);
		m_nodes[(int)i].flags = (int)flags;
	}
	for (unsigned int i = 0; ok && i < nodeCount; i++) {
		unsigned int count = 0;
		ok = ok && ReadU32(f, count);
		if (count > 64u) ok = false;
		m_nodes[(int)i].edges.Reserve((int)count);
		for (unsigned int e = 0; ok && e < count; e++) {
			int to = -1, flags = 0;
			unsigned int uflags = 0;
			float cost = 0;
			ok = ok && ReadI32(f, to) && ReadF32(f, cost) && ReadU32(f, uflags);
			flags = (int)uflags;
			if (ok) m_nodes[(int)i].edges.Push(NavEdge(to, cost, flags));
		}
	}
	unsigned int interestCount = 0;
	ok = ok && ReadU32(f, interestCount);
	if (interestCount > 100000u) ok = false;
	for (unsigned int i = 0; ok && i < interestCount; i++) {
		InterestPoint ip;
		ok = ok && ReadVec3(f, ip.pos) && ReadI32(f, ip.node) && ReadI32(f, ip.kind) &&
			ReadI32(f, ip.wid) && ReadI32(f, ip.ammoPool) && ReadF32(f, ip.value);
		if (ok) m_interest.Push(ip);
	}
	fclose(f);
	if (!ok) {
		Clear();
		return false;
	}
	BuildIndex();
	return true;
}

} // namespace hlab
