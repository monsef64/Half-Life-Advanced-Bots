// hlab_util.h - small shared utilities for the HLAB metamod plugin.
//
// Deliberately free of STL / exceptions / RTTI: HLDS Linux (build 10211)
// loads plugins as 32-bit .so files into a process owned by the engine,
// and the classic metamod plugin build avoids depending on libstdc++
// being importable at dlopen() time.  Everything here is header-only and
// engine-agnostic so the same code is exercised by the native unit tests.
#ifndef HLAB_UTIL_H
#define HLAB_UTIL_H

#include <math.h>
#include <new>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace hlab {

// ------------------------------------------------------------------ Vec3
struct Vec3 {
	float x, y, z;
	Vec3() : x(0), y(0), z(0) {}
	Vec3(float ix, float iy, float iz) : x(ix), y(iy), z(iz) {}
	float operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
	float &operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
};

inline Vec3 operator+(const Vec3 &a, const Vec3 &b) { return Vec3(a.x + b.x, a.y + b.y, a.z + b.z); }
inline Vec3 operator-(const Vec3 &a, const Vec3 &b) { return Vec3(a.x - b.x, a.y - b.y, a.z - b.z); }
inline Vec3 operator*(const Vec3 &a, float s) { return Vec3(a.x * s, a.y * s, a.z * s); }
inline Vec3 operator*(float s, const Vec3 &a) { return Vec3(a.x * s, a.y * s, a.z * s); }
inline Vec3 operator/(const Vec3 &a, float s) { return Vec3(a.x / s, a.y / s, a.z / s); }
inline Vec3 &operator+=(Vec3 &a, const Vec3 &b) { a.x += b.x; a.y += b.y; a.z += b.z; return a; }
inline Vec3 &operator-=(Vec3 &a, const Vec3 &b) { a.x -= b.x; a.y -= b.y; a.z -= b.z; return a; }
inline Vec3 &operator*=(Vec3 &a, float s) { a.x *= s; a.y *= s; a.z *= s; return a; }
inline bool operator==(const Vec3 &a, const Vec3 &b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
inline bool operator!=(const Vec3 &a, const Vec3 &b) { return !(a == b); }

inline float Dot(const Vec3 &a, const Vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(const Vec3 &a, const Vec3 &b)
{
	return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
inline float LengthSquared(const Vec3 &a) { return Dot(a, a); }
inline float Length(const Vec3 &a) { return (float)sqrt((double)Dot(a, a)); }
inline float Length2D(const Vec3 &a) { return (float)sqrt((double)(a.x * a.x + a.y * a.y)); }
inline float Distance(const Vec3 &a, const Vec3 &b) { return Length(a - b); }
inline float Distance2D(const Vec3 &a, const Vec3 &b)
{
	float dx = a.x - b.x, dy = a.y - b.y;
	return (float)sqrt((double)(dx * dx + dy * dy));
}
inline Vec3 Normalize(const Vec3 &a)
{
	float l = Length(a);
	if (l < 1e-6f)
		return Vec3(0, 0, 0);
	return a / l;
}
inline Vec3 Normalize2D(const Vec3 &a)
{
	float l = Length2D(a);
	if (l < 1e-6f)
		return Vec3(0, 0, 0);
	return Vec3(a.x / l, a.y / l, 0);
}
inline float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline Vec3 LerpVec(const Vec3 &a, const Vec3 &b, float t) { return a + (b - a) * t; }

// ---------------------------------------------------------------- Angles
// GoldSrc angles: pitch (+ = look down), yaw (0 = +X, CCW positive), roll.
const float kPi = 3.14159265358979323846f;
const float kRadToDeg = 180.0f / kPi;
const float kDegToRad = kPi / 180.0f;

inline float WrapAngle(float a)
{
	while (a > 180.0f) a -= 360.0f;
	while (a < -180.0f) a += 360.0f;
	return a;
}
inline float AngleDiff(float target, float current) { return WrapAngle(target - current); }

// Forward unit vector for pitch/yaw.
inline Vec3 AngleVectors(float pitchDeg, float yawDeg)
{
	float p = pitchDeg * kDegToRad, y = yawDeg * kDegToRad;
	float cp = (float)cos((double)p);
	return Vec3(cp * (float)cos((double)y), cp * (float)sin((double)y), -(float)sin((double)p));
}

// Yaw (deg) pointing from->to in the XY plane.
inline float YawTo(const Vec3 &from, const Vec3 &to)
{
	return (float)atan2((double)(to.y - from.y), (double)(to.x - from.x)) * kRadToDeg;
}

// Pitch (deg, GoldSrc sign: positive looks down) from->to.
inline float PitchTo(const Vec3 &from, const Vec3 &to)
{
	float d2 = Distance2D(from, to);
	return (float)atan2(-(double)(to.z - from.z), (double)d2) * kRadToDeg;
}

// Move current toward target by at most maxDelta (shortest wrap-aware path).
inline float TurnToward(float current, float target, float maxDelta)
{
	float d = AngleDiff(target, current);
	if (d > maxDelta) d = maxDelta;
	else if (d < -maxDelta) d = -maxDelta;
	return WrapAngle(current + d);
}

// -------------------------------------------------------------------- RNG
class Rng {
public:
	Rng() : m_state(0x9E3779B9u), m_spareReady(false), m_spare(0) {}
	explicit Rng(unsigned int seed) { Seed(seed); }
	void Seed(unsigned int seed)
	{
		m_state = seed ? seed : 0x9E3779B9u;
		m_spareReady = false;
		for (int i = 0; i < 8; i++)
			Next(); // warm up xorshift
	}
	unsigned int Next()
	{
		unsigned int x = m_state;
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		m_state = x;
		return x;
	}
	// Uniform float in [0,1).
	float Float() { return (float)(Next() >> 8) * (1.0f / 16777216.0f); }
	float Range(float lo, float hi) { return lo + Float() * (hi - lo); }
	int RangeInt(int lo, int hi) // inclusive both ends
	{
		if (hi <= lo) return lo;
		return lo + (int)(Next() % (unsigned int)(hi - lo + 1));
	}
	bool Chance(float p) { return Float() < p; }
	// Approximately standard-normal sample (Marsaglia polar method).
	float Gaussian()
	{
		if (m_spareReady) {
			m_spareReady = false;
			return m_spare;
		}
		float u, v, s;
		do {
			u = Range(-1.0f, 1.0f);
			v = Range(-1.0f, 1.0f);
			s = u * u + v * v;
		} while (s >= 1.0f || s < 1e-9f);
		float mul = (float)sqrt((double)(-2.0 * log((double)s) / s));
		m_spare = v * mul;
		m_spareReady = true;
		return u * mul;
	}
	float GaussianClamped(float clampSigma)
	{
		float g = Gaussian();
		if (g > clampSigma) g = clampSigma;
		else if (g < -clampSigma) g = -clampSigma;
		return g;
	}

private:
	unsigned int m_state;
	bool m_spareReady;
	float m_spare;
};

// ----------------------------------------------------------------- Strings
inline int StrLenN(const char *s, int maxLen)
{
	int n = 0;
	while (s[n] && n < maxLen) n++;
	return n;
}
inline void StrCopy(char *dst, int dstSize, const char *src)
{
	if (!dst || dstSize <= 0) return;
	int i = 0;
	if (src)
		for (; src[i] && i < dstSize - 1; i++)
			dst[i] = src[i];
	dst[i] = 0;
}
inline bool StrEqual(const char *a, const char *b)
{
	if (!a || !b) return a == b;
	return strcmp(a, b) == 0;
}
inline char LowerChar(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
inline bool StrEqualCI(const char *a, const char *b)
{
	if (!a || !b) return a == b;
	while (*a && *b) {
		if (LowerChar(*a) != LowerChar(*b)) return false;
		a++; b++;
	}
	return *a == 0 && *b == 0;
}
inline bool StrContainsCI(const char *haystack, const char *needle)
{
	if (!haystack || !needle || !*needle) return false;
	int n = 0;
	while (needle[n]) n++;
	for (int i = 0; haystack[i]; i++) {
		int j = 0;
		while (j < n && haystack[i + j] && LowerChar(haystack[i + j]) == LowerChar(needle[j])) j++;
		if (j == n) return true;
	}
	return false;
}
inline bool StrStartsWith(const char *s, const char *prefix)
{
	if (!s || !prefix) return false;
	while (*prefix) {
		if (*s != *prefix) return false;
		s++; prefix++;
	}
	return true;
}
inline void Format(char *buf, int size, const char *fmt, ...)
{
	if (!buf || size <= 0) return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, (size_t)size, fmt, ap);
	va_end(ap);
	buf[size - 1] = 0;
}
// Parse leading float from text; returns true on success.
inline bool ParseFloat(const char *s, float &out)
{
	if (!s) return false;
	char *end = NULL;
	double v = strtod(s, &end);
	if (end == s) return false;
	out = (float)v;
	return true;
}
inline bool ParseInt(const char *s, int &out)
{
	float f;
	if (!ParseFloat(s, f)) return false;
	out = (int)f;
	return true;
}

// ------------------------------------------------------------ Simple array
// Minimal growable array on malloc/free (no exceptions, no libstdc++
// dependency when built freestanding).  Copy construction/assignment
// *steal* the source buffer and leave it empty - this container is an
// owner, and every call site (Push of a local, path smoothing, ...) is
// written with that transfer-of-ownership in mind.  Slots are properly
// constructed/destroyed via placement new so nested containers such as
// Vec<Vec<int>> or NavNode{ edges } work safely.
template <typename T>
class Vec {
public:
	Vec() : m_data(NULL), m_size(0), m_cap(0), m_constructed(0) {}
	Vec(const Vec &other) : m_data(other.m_data), m_size(other.m_size), m_cap(other.m_cap),
		m_constructed(other.m_constructed)
	{
		((Vec &)other).m_data = NULL;
		((Vec &)other).m_size = 0;
		((Vec &)other).m_cap = 0;
		((Vec &)other).m_constructed = 0;
	}
	Vec &operator=(Vec &other)
	{
		if (this == &other) return *this;
		DestroyConstructed();
		free(m_data);
		m_data = other.m_data;
		m_size = other.m_size;
		m_cap = other.m_cap;
		m_constructed = other.m_constructed;
		other.m_data = NULL;
		other.m_size = 0;
		other.m_cap = 0;
		other.m_constructed = 0;
		return *this;
	}
	~Vec() { Free(); }
	void Free()
	{
		DestroyConstructed();
		free(m_data);
		m_data = NULL;
		m_size = m_cap = m_constructed = 0;
	}
	void Clear() { m_size = 0; }
	int Size() const { return m_size; }
	int Capacity() const { return m_cap; }
	bool Empty() const { return m_size == 0; }
	T *Data() { return m_data; }
	const T *Data() const { return m_data; }
	T &operator[](int i) { return m_data[i]; }
	const T &operator[](int i) const { return m_data[i]; }
	T &Back() { return m_data[m_size - 1]; }
	const T &Back() const { return m_data[m_size - 1]; }

	void Reserve(int want)
	{
		if (want <= m_cap) return;
		int cap = m_cap ? m_cap : 8;
		while (cap < want) cap *= 2;
		T *nd = (T *)realloc(m_data, sizeof(T) * (size_t)cap);
		if (!nd) return; // out of memory: keep old storage
		m_data = nd;
		m_cap = cap;
	}
	void Resize(int want)
	{
		if (want < 0) want = 0;
		Reserve(want);
		if (want > m_constructed) {
			for (int i = m_constructed; i < want; i++)
				new (&m_data[i]) T();
			m_constructed = want;
		} else if (want < m_constructed) {
			for (int i = want; i < m_constructed; i++)
				m_data[i].~T();
			m_constructed = want;
		}
		m_size = want;
	}
	void Push(const T &value)
	{
		if (m_size >= m_cap) Reserve(m_cap ? m_cap * 2 : 8);
		if (m_size >= m_cap) return; // realloc failed inside Reserve
		if (m_size == m_constructed) {
			new (&m_data[m_size]) T(value);
			m_constructed++;
		} else {
			// Steal-assign: the source is consumed by design, hence
			// the const_cast (call sites never push truly-const data).
			m_data[m_size] = const_cast<T &>(value);
		}
		m_size++;
	}
	void Pop() { if (m_size > 0) m_size--; }
	void Insert(int index, const T &value)
	{
		if (index < 0) index = 0;
		if (index > m_size) index = m_size;
		Push(value);
		for (int i = m_size - 1; i > index; i--)
			m_data[i] = m_data[i - 1];
		m_data[index] = value;
	}
	void RemoveAt(int index)
	{
		if (index < 0 || index >= m_size) return;
		for (int i = index; i + 1 < m_size; i++)
			m_data[i] = m_data[i + 1];
		m_size--;
	}
	// Swap-remove (order not preserved) - handy for candidate lists.
	void RemoveSwap(int index)
	{
		if (index < 0 || index >= m_size) return;
		m_size--;
		if (index != m_size) m_data[index] = m_data[m_size];
	}
	int IndexOf(const T &value) const
	{
		for (int i = 0; i < m_size; i++)
			if (m_data[i] == value) return i;
		return -1;
	}
	bool Contains(const T &value) const { return IndexOf(value) >= 0; }

private:
	void DestroyConstructed()
	{
		for (int i = 0; i < m_constructed; i++)
			m_data[i].~T();
		m_constructed = 0;
	}
	T *m_data;
	int m_size;
	int m_cap;
	int m_constructed;
};

// FNV-1a 32-bit hash over a byte block (used for map signatures).
inline unsigned int Fnv1a(const unsigned char *data, int len, unsigned int hash)
{
	for (int i = 0; i < len; i++) {
		hash ^= (unsigned int)data[i];
		hash *= 16777619u;
	}
	return hash;
}
inline unsigned int Fnv1aStr(const char *s, unsigned int hash)
{
	if (!s) return hash;
	while (*s) {
		hash ^= (unsigned char)*s++;
		hash *= 16777619u;
	}
	return hash;
}

} // namespace hlab

#endif // HLAB_UTIL_H
