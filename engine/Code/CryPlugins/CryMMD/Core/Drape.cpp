// MmdCore - cape drape pre-bake (see MmdCore/Drape.h).
#include "MmdCore/Drape.h"
#include "MmdCore/Character.h"
#include "MmdCore/Json.h"
#include "MmdCore/Physics.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>
#include <unordered_map>

namespace mmd
{
namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kMass = 1e-4;       // particle mass of the settle (prototype)
constexpr double kDamping = 4.0;     // 1/s velocity damping of the settle
constexpr double kContactKeep = 0.5; // velocity kept after a collider contact (friction)

// ---------------------------------------------------------------- small matrix helpers (row-major, column vectors)
DMat3 Mul(const DMat3& a, const DMat3& b)
{
	DMat3 r;
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
	return r;
}
DMat3 T(const DMat3& a)
{
	DMat3 r;
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			r.m[i][j] = a.m[j][i];
	return r;
}
DVec3 Mul(const DMat3& a, const DVec3& v)
{
	return { a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
	         a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z };
}
DMat3 ExpMap(const DVec3& v)
{
	const double a = v.Length();
	DMat3        r;
	if (a < 1e-12)
		return r;
	const DVec3  k = v * (1.0 / a);
	const double K[3][3] = { { 0, -k.z, k.y }, { k.z, 0, -k.x }, { -k.y, k.x, 0 } };
	double       K2[3][3];
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			K2[i][j] = K[i][0] * K[0][j] + K[i][1] * K[1][j] + K[i][2] * K[2][j];
	const double s = std::sin(a), c = 1.0 - std::cos(a);
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			r.m[i][j] = (i == j ? 1.0 : 0.0) + s * K[i][j] + c * K2[i][j];
	return r;
}
double AngleDeg(const DMat3& r)
{
	const double c = std::max(-1.0, std::min(1.0, (r.m[0][0] + r.m[1][1] + r.m[2][2] - 1.0) * 0.5));
	return std::acos(c) * 180.0 / kPi;
}
DMat3 AxisRot(const DVec3& axis, double deg)
{
	return ExpMap(axis.Normalized() * (deg * kPi / 180.0));
}
bool Finite(const DVec3& v)
{
	return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

struct PosedCollider
{
	DVec3  c;
	DMat3  r;
	DVec3  h;
	double radius = 0.0;
	double reach = 0.0;   // |h| + r + 5 cm (broad phase, per axis)
};

//! Signed distance and outward gradient (world) of p to a lozenge (prototype lozenge_sd).
double LozengeSd(const DVec3& p, const PosedCollider& c, DVec3& grad)
{
	const DVec3  l = Mul(T(c.r), p - c.c);
	const double L[3] = { l.x, l.y, l.z };
	const double H[3] = { c.h.x, c.h.y, c.h.z };
	double       s[3], q[3], out[3];
	for (int k = 0; k < 3; ++k)
	{
		s[k] = L[k] >= 0.0 ? 1.0 : -1.0;
		q[k] = std::fabs(L[k]) - H[k];
		out[k] = std::max(q[k], 0.0);
	}
	const double lo = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
	double       gl[3] = { 0, 0, 0 };
	double       d;
	if (lo <= 1e-12)
	{
		int ax = 0;
		for (int k = 1; k < 3; ++k)
			if (q[k] > q[ax])
				ax = k;
		gl[ax] = s[ax];
		d = q[ax] - c.radius;
	}
	else
	{
		for (int k = 0; k < 3; ++k)
			gl[k] = s[k] * out[k] / lo;
		d = lo - c.radius;
	}
	grad = Mul(c.r, DVec3(gl[0], gl[1], gl[2]));
	return d;
}

// ---------------------------------------------------------------- skeleton state
struct Skeleton
{
	std::vector<int>   parent;
	std::vector<DMat3> B;     // bind world rotation
	std::vector<DVec3> c;     // bind world position
	std::vector<DMat3> r0;    // bind relative rotation
	std::vector<DVec3> o;     // bind relative offset (parent frame)

	explicit Skeleton(const DrapeInput& in)
	{
		const std::size_t n = in.parent.size();
		parent = in.parent;
		B.resize(n);
		c = in.bindPosition;
		r0.resize(n);
		o.resize(n);
		for (std::size_t j = 0; j < n; ++j)
			B[j] = DMat3::FromQuat(in.bindRotation[j].Normalized());
		for (std::size_t j = 0; j < n; ++j)
		{
			const int p = parent[j];
			if (p < 0)
			{
				r0[j] = B[j];
				o[j] = c[j];
			}
			else
			{
				r0[j] = Mul(T(B[static_cast<std::size_t>(p)]), B[j]);
				o[j] = Mul(T(B[static_cast<std::size_t>(p)]), c[j] - c[static_cast<std::size_t>(p)]);
			}
		}
	}

	//! D: parent-frame rotation pre-multiplied to the bind relative rotation (identity when absent).
	void Fk(const std::vector<DMat3>& D, const std::vector<char>& hasD, std::vector<DMat3>& G, std::vector<DVec3>& Tp) const
	{
		const std::size_t n = parent.size();
		G.resize(n);
		Tp.resize(n);
		for (std::size_t j = 0; j < n; ++j)
		{
			const DMat3 r = hasD[j] ? Mul(D[j], r0[j]) : r0[j];
			const int   p = parent[j];
			if (p < 0)
			{
				G[j] = r;
				Tp[j] = o[j];
			}
			else
			{
				G[j] = Mul(G[static_cast<std::size_t>(p)], r);
				Tp[j] = Tp[static_cast<std::size_t>(p)] + Mul(G[static_cast<std::size_t>(p)], o[j]);
			}
		}
	}
};

struct Skinned
{
	std::vector<DVec3>               x;    // blended
	std::vector<std::array<DVec3, 4>> xk;  // per influence
};

void Skin(const DrapeInput& in, const Skeleton& sk, const std::vector<DMat3>& G, const std::vector<DVec3>& Tp, Skinned& out)
{
	const std::size_t n = in.positions.size();
	out.x.assign(n, DVec3());
	out.xk.assign(n, {});
	for (std::size_t i = 0; i < n; ++i)
		for (int k = 0; k < 4; ++k)
		{
			const int j = in.joints[i][static_cast<std::size_t>(k)];
			if (j < 0)
				continue;
			const std::size_t ju = static_cast<std::size_t>(j);
			// M = G B^T, t = T - M c
			const DVec3 local = Mul(T(sk.B[ju]), in.positions[i] - sk.c[ju]);
			const DVec3 xk = Mul(G[ju], local) + Tp[ju];
			out.xk[i][static_cast<std::size_t>(k)] = xk;
			out.x[i] += xk * in.weights[i][static_cast<std::size_t>(k)];
		}
}

std::vector<PosedCollider> PoseColliders(const DrapeInput& in, const Skeleton& sk, const std::vector<DMat3>& G, const std::vector<DVec3>& Tp)
{
	std::vector<PosedCollider> out;
	for (const DrapeCollider& dc : in.colliders)
	{
		if (dc.joint < 0 || static_cast<std::size_t>(dc.joint) >= sk.parent.size())
			continue;
		const std::size_t j = static_cast<std::size_t>(dc.joint);
		const DMat3       Rq = DMat3::FromQuat(dc.rotation.Normalized());
		const DMat3       Rl = Mul(T(sk.B[j]), Rq);
		const DVec3       tl = Mul(T(sk.B[j]), dc.center - sk.c[j]);
		PosedCollider     pc;
		pc.c = Mul(G[j], tl) + Tp[j];
		pc.r = Mul(G[j], Rl);
		pc.h = dc.half;
		pc.radius = dc.radius;
		pc.reach = dc.half.Length() + dc.radius + 0.05;
		out.push_back(pc);
	}
	return out;
}

// ---------------------------------------------------------------- mesh links
struct Links
{
	std::vector<std::array<std::uint32_t, 2>> edges;  // sorted unique
	std::vector<std::array<std::uint32_t, 2>> bend;   // opposite vertices of the two triangles of an edge, sorted unique
};

Links MeshLinks(const std::vector<std::array<std::uint32_t, 3>>& tris)
{
	std::map<std::array<std::uint32_t, 2>, std::vector<std::uint32_t>> E;
	for (const auto& t : tris)
		for (int a = 0; a < 3; ++a)
		{
			std::uint32_t u = t[static_cast<std::size_t>(a)], v = t[static_cast<std::size_t>((a + 1) % 3)];
			if (u > v)
				std::swap(u, v);
			E[{ u, v }].push_back(t[static_cast<std::size_t>((a + 2) % 3)]);
		}
	Links                                    L;
	std::set<std::array<std::uint32_t, 2>> bend;
	for (const auto& kv : E)
	{
		L.edges.push_back(kv.first);
		if (kv.second.size() == 2 && kv.second[0] != kv.second[1])
			bend.insert({ std::min(kv.second[0], kv.second[1]), std::max(kv.second[0], kv.second[1]) });
	}
	L.bend.assign(bend.begin(), bend.end());
	return L;
}

//! Greedy colouring in link order (prototype `color`): links of one colour share no particle.
std::vector<std::vector<std::size_t>> Colour(const std::vector<std::array<std::uint32_t, 2>>& links, std::size_t n)
{
	std::vector<std::set<int>> used(n);
	std::vector<int>           col(links.size(), 0);
	int                        maxc = -1;
	for (std::size_t i = 0; i < links.size(); ++i)
	{
		int c = 0;
		while (used[links[i][0]].count(c) || used[links[i][1]].count(c))
			++c;
		col[i] = c;
		used[links[i][0]].insert(c);
		used[links[i][1]].insert(c);
		maxc = std::max(maxc, c);
	}
	std::vector<std::vector<std::size_t>> groups(static_cast<std::size_t>(maxc + 1));
	for (std::size_t i = 0; i < links.size(); ++i)
		groups[static_cast<std::size_t>(col[i])].push_back(i);
	return groups;
}

// ---------------------------------------------------------------- spatial hash (close particle pairs)
std::int64_t CellKey(std::int64_t x, std::int64_t y, std::int64_t z)
{
	const std::uint64_t m = (1ull << 21) - 1;
	const std::uint64_t k = ((static_cast<std::uint64_t>(x) & m) << 42) | ((static_cast<std::uint64_t>(y) & m) << 21) | (static_cast<std::uint64_t>(z) & m);
	return static_cast<std::int64_t>(k);
}

//! Pairs i < j closer than radius; active: at least one of them; deterministic order (i ascending, then j ascending).
std::vector<std::array<std::uint32_t, 2>> ClosePairs(const std::vector<DVec3>& X, double radius, const std::vector<char>& active,
                                                    const std::set<std::uint64_t>* exclude)
{
	std::unordered_map<std::int64_t, std::vector<std::uint32_t>> grid;
	auto cellOf = [&](const DVec3& p, std::int64_t& cx, std::int64_t& cy, std::int64_t& cz) {
		cx = static_cast<std::int64_t>(std::floor(p.x / radius));
		cy = static_cast<std::int64_t>(std::floor(p.y / radius));
		cz = static_cast<std::int64_t>(std::floor(p.z / radius));
	};
	for (std::uint32_t i = 0; i < X.size(); ++i)
	{
		std::int64_t cx, cy, cz;
		cellOf(X[i], cx, cy, cz);
		grid[CellKey(cx, cy, cz)].push_back(i);
	}
	std::vector<std::array<std::uint32_t, 2>> out;
	std::vector<std::uint32_t>               cand;
	const double                             r2 = radius * radius;
	for (std::uint32_t i = 0; i < X.size(); ++i)
	{
		std::int64_t cx, cy, cz;
		cellOf(X[i], cx, cy, cz);
		cand.clear();
		for (std::int64_t dx = -1; dx <= 1; ++dx)
			for (std::int64_t dy = -1; dy <= 1; ++dy)
				for (std::int64_t dz = -1; dz <= 1; ++dz)
				{
					auto it = grid.find(CellKey(cx + dx, cy + dy, cz + dz));
					if (it == grid.end())
						continue;
					for (std::uint32_t j : it->second)
						if (j > i)
							cand.push_back(j);
				}
		std::sort(cand.begin(), cand.end());
		for (std::uint32_t j : cand)
		{
			const DVec3 d = X[i] - X[j];
			if (d.Dot(d) >= r2 || !(active[i] || active[j]))
				continue;
			if (exclude && exclude->count((static_cast<std::uint64_t>(i) << 32) | j))
				continue;
			out.push_back({ i, j });
		}
	}
	return out;
}

// ---------------------------------------------------------------- settle (small-step XPBD, prototype `settle`)
std::vector<DVec3> Settle(const DrapeInput& in, const std::vector<DVec3>& X0, const std::vector<char>& freeP, const Links& L,
                          const std::vector<PosedCollider>& prox, double& maxSpeedLast, int& selfContacts)
{
	const DrapeParams& prm = in.params;
	const double       h = prm.substep;
	const std::size_t  N = X0.size();
	std::vector<DVec3> P = X0, V(N), Xp(N);
	std::vector<double> w(N);
	for (std::size_t i = 0; i < N; ++i)
		w[i] = freeP[i] ? 1.0 / kMass : 0.0;
	std::vector<double> L0(L.edges.size()), B0(L.bend.size());
	for (std::size_t e = 0; e < L.edges.size(); ++e)
		L0[e] = (X0[L.edges[e][0]] - X0[L.edges[e][1]]).Length();
	for (std::size_t e = 0; e < L.bend.size(); ++e)
		B0[e] = (X0[L.bend[e][0]] - X0[L.bend[e][1]]).Length();
	const auto   ce = Colour(L.edges, N);
	const auto   cb = Colour(L.bend, N);
	const double bendAlpha = prm.bendCompliance / (h * h);
	const double self = prm.selfThickness;
	std::set<std::uint64_t> excl;
	std::vector<std::array<std::uint32_t, 2>> pairs;
	if (self > 0.0)
	{
		const std::vector<char> all(N, 1);
		for (const auto& pr : ClosePairs(X0, 1.5 * self, all, nullptr))   // authored neighbours never collide
			excl.insert((static_cast<std::uint64_t>(pr[0]) << 32) | pr[1]);
	}
	const DVec3       gvec(0.0, 0.0, -static_cast<double>(prm.gravity));
	const double      keep = std::exp(-kDamping * h);
	const std::size_t steps = static_cast<std::size_t>(static_cast<double>(prm.seconds) / h);
	std::vector<char> hit(N);
	std::vector<DVec3> corr(N);
	maxSpeedLast = 0.0;
	selfContacts = 0;
	auto relax = [&](const std::vector<std::array<std::uint32_t, 2>>& links, const std::vector<std::size_t>& group, const std::vector<double>& rest,
	                 double alpha) {
		for (std::size_t li : group)
		{
			const std::uint32_t a = links[li][0], b = links[li][1];
			const DVec3         d = P[a] - P[b];
			const double        ln = d.Length();
			const double        ws = w[a] + w[b];
			if (!(ws > 0.0) || !(ln > 1e-9))
				continue;
			const double dl = -(ln - rest[li]) / (ws + alpha);
			const DVec3  nrm = d * (1.0 / ln);
			P[a] += nrm * (w[a] * dl);
			P[b] += nrm * (-w[b] * dl);
		}
	};
	for (std::size_t step = 0; step < steps; ++step)
	{
		Xp = P;
		for (std::size_t i = 0; i < N; ++i)
		{
			if (freeP[i])
				V[i] += gvec * h;
			V[i] = V[i] * keep;
			P[i] += V[i] * h;
		}
		for (int it = 0; it < 2; ++it)
		{
			for (const auto& g : ce)
				relax(L.edges, g, L0, 0.0);
			if (it == 0)   // bend once per substep, stretch twice
				for (const auto& g : cb)
					relax(L.bend, g, B0, bendAlpha);
		}
		if (self > 0.0)
		{
			if (step % 8 == 0)
				pairs = ClosePairs(P, 2.5 * self, freeP, &excl);
			std::fill(corr.begin(), corr.end(), DVec3());
			bool any = false;
			for (const auto& pr : pairs)
			{
				const std::uint32_t a = pr[0], b = pr[1];
				const DVec3         dv = P[a] - P[b];
				const double        ln = dv.Length();
				if (!(ln < self) || !(ln > 1e-9))
					continue;
				const double ws = std::max(w[a] + w[b], 1e-12);
				const DVec3  cv = dv * ((self - ln) / ws / ln);
				corr[a] += cv * w[a];
				corr[b] += cv * (-w[b]);
				++selfContacts;
				any = true;
			}
			if (any)
				for (std::size_t i = 0; i < N; ++i)
					P[i] += corr[i];
		}
		std::fill(hit.begin(), hit.end(), static_cast<char>(0));
		for (const PosedCollider& c : prox)
			for (std::size_t i = 0; i < N; ++i)
			{
				if (!freeP[i])
					continue;
				const DVec3 dd = P[i] - c.c;
				if (!(std::fabs(dd.x) < c.reach && std::fabs(dd.y) < c.reach && std::fabs(dd.z) < c.reach))
					continue;
				DVec3        g;
				const double d = LozengeSd(P[i], c, g);
				if (d < prm.margin)
				{
					P[i] += g * (prm.margin - d);
					hit[i] = 1;
				}
			}
		for (std::size_t i = 0; i < N; ++i)
		{
			V[i] = (P[i] - Xp[i]) * (1.0 / h);
			if (hit[i])
				V[i] = V[i] * kContactKeep;
		}
		if (step % 60 == 0)
		{
			double m = 0.0;
			for (std::size_t i = 0; i < N; ++i)
				if (freeP[i])
					m = std::max(m, std::max(std::fabs(V[i].x), std::max(std::fabs(V[i].y), std::fabs(V[i].z))));
			maxSpeedLast = m;
		}
	}
	return P;
}

// ---------------------------------------------------------------- fit (Levenberg-Marquardt, prototype `Fitter`)
class Fitter
{
public:
	Fitter(const DrapeInput& in, const Skeleton& sk, const std::vector<DMat3>& baseD, const std::vector<char>& baseHas)
	    : m_in(in), m_sk(sk), m_D(baseD), m_has(baseHas)
	{
		const std::size_t n = sk.parent.size();
		m_fi.assign(n, -1);
		for (std::size_t f = 0; f < in.fitJoints.size(); ++f)
		{
			const int j = in.fitJoints[f];
			m_fi[static_cast<std::size_t>(j)] = static_cast<int>(f);
			if (!m_has[static_cast<std::size_t>(j)])
			{
				m_has[static_cast<std::size_t>(j)] = 1;
				m_D[static_cast<std::size_t>(j)] = DMat3();
			}
		}
		// fitted ancestors-or-self of every joint
		m_anc.resize(n);
		for (std::size_t j = 0; j < n; ++j)
			for (int k = static_cast<int>(j); k >= 0; k = sk.parent[static_cast<std::size_t>(k)])
				if (m_fi[static_cast<std::size_t>(k)] >= 0)
					m_anc[j].push_back(m_fi[static_cast<std::size_t>(k)]);
		// per particle: the fitted joints that move it (sorted)
		m_part.resize(in.positions.size());
		for (std::size_t i = 0; i < in.positions.size(); ++i)
		{
			std::set<int> s;
			for (int k = 0; k < 4; ++k)
			{
				const int j = in.joints[i][static_cast<std::size_t>(k)];
				if (j >= 0 && in.weights[i][static_cast<std::size_t>(k)] > 0.0)
					s.insert(m_anc[static_cast<std::size_t>(j)].begin(), m_anc[static_cast<std::size_t>(j)].end());
			}
			m_part[i].assign(s.begin(), s.end());
		}
	}

	const std::vector<int>& Affecting(std::size_t i) const { return m_part[i]; }
	const std::vector<DMat3>& D() const { return m_D; }
	const std::vector<char>& Has() const { return m_has; }

	void Evaluate(std::vector<DMat3>& G, std::vector<DVec3>& Tp, Skinned& s) const
	{
		m_sk.Fk(m_D, m_has, G, Tp);
		Skin(m_in, m_sk, G, Tp, s);
	}

	//! Per particle and affecting fitted joint: V = sum_k W_k (X_k - T_b) over the influences b moves.
	void Lever(const std::vector<DVec3>& Tp, const Skinned& s, std::vector<std::vector<DVec3>>& V) const
	{
		const std::size_t N = m_in.positions.size();
		V.assign(N, {});
		for (std::size_t i = 0; i < N; ++i)
		{
			const std::vector<int>& aff = m_part[i];
			V[i].assign(aff.size(), DVec3());
			for (int k = 0; k < 4; ++k)
			{
				const int    j = m_in.joints[i][static_cast<std::size_t>(k)];
				const double wk = m_in.weights[i][static_cast<std::size_t>(k)];
				if (j < 0 || !(wk > 0.0))
					continue;
				for (int f : m_anc[static_cast<std::size_t>(j)])
				{
					const std::size_t slot = static_cast<std::size_t>(std::lower_bound(aff.begin(), aff.end(), f) - aff.begin());
					const DVec3       Tb = Tp[static_cast<std::size_t>(m_in.fitJoints[static_cast<std::size_t>(f)])];
					V[i][slot] += (s.xk[i][static_cast<std::size_t>(k)] - Tb) * wk;
				}
			}
		}
	}

	void Apply(const std::vector<double>& delta, const std::vector<DMat3>& G)
	{
		for (std::size_t f = 0; f < m_in.fitJoints.size(); ++f)
		{
			const std::size_t j = static_cast<std::size_t>(m_in.fitJoints[f]);
			const int         p = m_sk.parent[j];
			const DMat3       Gp = p >= 0 ? G[static_cast<std::size_t>(p)] : DMat3();
			const DVec3       dv(delta[3 * f], delta[3 * f + 1], delta[3 * f + 2]);
			m_D[j] = Mul(Mul(Mul(T(Gp), ExpMap(dv)), Gp), m_D[j]);
		}
	}

	void SetD(const std::vector<DMat3>& D) { m_D = D; }

private:
	const DrapeInput&             m_in;
	const Skeleton&               m_sk;
	std::vector<DMat3>            m_D;
	std::vector<char>             m_has;
	std::vector<int>              m_fi;
	std::vector<std::vector<int>> m_anc;
	std::vector<std::vector<int>> m_part;
};

//! Solves A x = b (dense, partial pivoting); false when singular.
bool SolveDense(std::vector<double> A, std::vector<double> b, std::size_t n, std::vector<double>& x)
{
	for (std::size_t c = 0; c < n; ++c)
	{
		std::size_t piv = c;
		for (std::size_t r = c + 1; r < n; ++r)
			if (std::fabs(A[r * n + c]) > std::fabs(A[piv * n + c]))
				piv = r;
		if (!(std::fabs(A[piv * n + c]) > 1e-300))
			return false;
		if (piv != c)
		{
			for (std::size_t k = 0; k < n; ++k)
				std::swap(A[c * n + k], A[piv * n + k]);
			std::swap(b[c], b[piv]);
		}
		for (std::size_t r = c + 1; r < n; ++r)
		{
			const double f = A[r * n + c] / A[c * n + c];
			if (f == 0.0)
				continue;
			for (std::size_t k = c; k < n; ++k)
				A[r * n + k] -= f * A[c * n + k];
			b[r] -= f * b[c];
		}
	}
	x.assign(n, 0.0);
	for (std::size_t c = n; c-- > 0;)
	{
		double s = b[c];
		for (std::size_t k = c + 1; k < n; ++k)
			s -= A[c * n + k] * x[k];
		x[c] = s / A[c * n + c];
	}
	return true;
}

struct FitTerms
{
	const DrapeInput*                            in = nullptr;
	const std::vector<DVec3>*                    target = nullptr;
	const std::vector<std::array<std::uint32_t, 2>>* edges = nullptr;
	const std::vector<double>*                   L0 = nullptr;
	double                                       sw = 0.0;
	bool                                         stretchOnly = true;

	double Cost(const std::vector<DVec3>& x) const
	{
		double c = 0.0;
		for (std::size_t i = 0; i < x.size(); ++i)
		{
			const DVec3 d = x[i] - (*target)[i];
			c += d.Dot(d);
		}
		for (std::size_t e = 0; e < edges->size(); ++e)
		{
			const double ln = (x[(*edges)[e][0]] - x[(*edges)[e][1]]).Length();
			double       r = sw * (ln - (*L0)[e]);
			if (stretchOnly)
				r = std::max(r, 0.0);
			c += r * r;
		}
		return c;
	}
};

DrapeStats Stats(const std::vector<DVec3>& a, const std::vector<DVec3>& b, const std::vector<char>& mask)
{
	std::vector<double> d;
	for (std::size_t i = 0; i < a.size(); ++i)
		if (mask[i])
			d.push_back((a[i] - b[i]).Length() * 100.0);
	DrapeStats s;
	if (d.empty())
		return s;
	double sum = 0.0;
	for (double v : d)
		sum += v;
	s.meanCm = sum / static_cast<double>(d.size());
	std::sort(d.begin(), d.end());
	// numpy percentile (linear interpolation)
	const double pos = 0.95 * static_cast<double>(d.size() - 1);
	const std::size_t lo = static_cast<std::size_t>(std::floor(pos));
	const std::size_t hi = std::min(d.size() - 1, lo + 1);
	s.p95Cm = d[lo] + (d[hi] - d[lo]) * (pos - static_cast<double>(lo));
	s.maxCm = d.back();
	return s;
}

DrapeEdgeStats EdgeStats(const std::vector<DVec3>& X, const std::vector<std::array<std::uint32_t, 2>>& edges, const std::vector<double>& L0,
                         const std::vector<char>& edgeMask)
{
	std::vector<double> rel;
	for (std::size_t e = 0; e < edges.size(); ++e)
		if (edgeMask[e] && L0[e] >= 0.005)
			rel.push_back((X[edges[e][0]] - X[edges[e][1]]).Length() / L0[e] - 1.0);
	DrapeEdgeStats s;
	s.edges = static_cast<int>(rel.size());
	if (rel.empty())
		return s;
	std::vector<double> a;
	double              sum = 0.0, mx = -1e30, mn = 1e30;
	for (double r : rel)
	{
		a.push_back(std::fabs(r));
		sum += std::fabs(r);
		mx = std::max(mx, r);
		mn = std::min(mn, r);
		s.over5Pct += std::fabs(r) > 0.05 ? 1 : 0;
		s.over10Pct += std::fabs(r) > 0.10 ? 1 : 0;
	}
	std::sort(a.begin(), a.end());
	const double      pos = 0.95 * static_cast<double>(a.size() - 1);
	const std::size_t lo = static_cast<std::size_t>(std::floor(pos));
	const std::size_t hi = std::min(a.size() - 1, lo + 1);
	s.meanAbsPct = 100.0 * sum / static_cast<double>(a.size());
	s.p95AbsPct = 100.0 * (a[lo] + (a[hi] - a[lo]) * (pos - static_cast<double>(lo)));
	s.maxStretchPct = 100.0 * mx;
	s.maxCompressPct = -100.0 * mn;
	return s;
}

void Penetration(const std::vector<DVec3>& P, const std::vector<PosedCollider>& prox, const std::vector<char>& mask, double depth, int& count, double& worstCm)
{
	count = 0;
	worstCm = 0.0;
	for (const PosedCollider& c : prox)
		for (std::size_t i = 0; i < P.size(); ++i)
		{
			if (!mask[i])
				continue;
			DVec3        g;
			const double d = LozengeSd(P[i], c, g);
			if (d < -depth)
			{
				++count;
				worstCm = std::max(worstCm, -d * 100.0);
			}
		}
}

//! Edges passing through a triangle that shares no vertex with them (prototype self_intersections; Moller-Trumbore).
int SelfCrossings(const std::vector<DVec3>& P, const std::vector<std::array<std::uint32_t, 3>>& tris, const std::vector<std::array<std::uint32_t, 2>>& edges)
{
	const double cell = 0.03;
	std::unordered_map<std::int64_t, std::vector<std::uint32_t>> grid;
	auto c = [&](double v) { return static_cast<std::int64_t>(std::floor(v / cell)); };
	for (std::uint32_t t = 0; t < tris.size(); ++t)
	{
		DVec3 lo = P[tris[t][0]], hi = lo;
		for (int k = 1; k < 3; ++k)
		{
			const DVec3& p = P[tris[t][static_cast<std::size_t>(k)]];
			lo = DVec3(std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z));
			hi = DVec3(std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z));
		}
		for (std::int64_t x = c(lo.x); x <= c(hi.x); ++x)
			for (std::int64_t y = c(lo.y); y <= c(hi.y); ++y)
				for (std::int64_t z = c(lo.z); z <= c(hi.z); ++z)
					grid[CellKey(x, y, z)].push_back(t);
	}
	int                        crossing = 0;
	std::set<std::uint32_t>    cand;
	for (const auto& e : edges)
	{
		const DVec3 a = P[e[0]], b = P[e[1]];
		cand.clear();
		for (std::int64_t x = c(std::min(a.x, b.x)); x <= c(std::max(a.x, b.x)); ++x)
			for (std::int64_t y = c(std::min(a.y, b.y)); y <= c(std::max(a.y, b.y)); ++y)
				for (std::int64_t z = c(std::min(a.z, b.z)); z <= c(std::max(a.z, b.z)); ++z)
				{
					auto it = grid.find(CellKey(x, y, z));
					if (it != grid.end())
						cand.insert(it->second.begin(), it->second.end());
				}
		bool hit = false;
		for (std::uint32_t t : cand)
		{
			const auto& tr = tris[t];
			if (tr[0] == e[0] || tr[1] == e[0] || tr[2] == e[0] || tr[0] == e[1] || tr[1] == e[1] || tr[2] == e[1])
				continue;
			const DVec3  d = b - a;
			const DVec3  v0 = P[tr[0]], e1 = P[tr[1]] - v0, e2 = P[tr[2]] - v0;
			const DVec3  hv = d.Cross(e2);
			const double det = e1.Dot(hv);
			if (!(std::fabs(det) > 1e-12))
				continue;
			const double f = 1.0 / det;
			const DVec3  s = a - v0;
			const double u = f * s.Dot(hv);
			const DVec3  q = s.Cross(e1);
			const double v = f * d.Dot(q);
			const double tt = f * e2.Dot(q);
			if (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && tt >= 0.0 && tt <= 1.0)
			{
				hit = true;
				break;
			}
		}
		crossing += hit ? 1 : 0;
	}
	return crossing;
}

} // namespace

// ---------------------------------------------------------------- public helpers
void DrapeForwardKinematics(const DrapeInput& in, const std::map<int, DMat3>& localDelta, std::vector<DMat3>& outRot, std::vector<DVec3>& outPos)
{
	const Skeleton    sk(in);
	const std::size_t n = in.parent.size();
	std::vector<DMat3> D(n);
	std::vector<char>  has(n, 0);
	for (const auto& kv : in.poseIncrements)
	{
		const std::size_t j = static_cast<std::size_t>(kv.first);
		const int         p = in.parent[j];
		const DMat3       Bp = p >= 0 ? sk.B[static_cast<std::size_t>(p)] : DMat3();
		D[j] = Mul(Mul(T(Bp), DMat3::FromQuat(kv.second.Normalized())), Bp);
		has[j] = 1;
	}
	for (const auto& kv : localDelta)
	{
		const std::size_t j = static_cast<std::size_t>(kv.first);
		// relative = pre * r0 * delta  ->  pre' = pre * (r0 delta r0^T)
		const DMat3 conj = Mul(Mul(sk.r0[j], kv.second), T(sk.r0[j]));
		D[j] = has[j] ? Mul(D[j], conj) : conj;
		has[j] = 1;
	}
	sk.Fk(D, has, outRot, outPos);
}

std::vector<DVec3> DrapeSkin(const DrapeInput& in, const std::vector<DMat3>& rot, const std::vector<DVec3>& pos)
{
	const Skeleton sk(in);
	Skinned        s;
	Skin(in, sk, rot, pos, s);
	return s.x;
}

double DrapeLozengeDistance(const DVec3& p, const DVec3& center, const DMat3& rot, const DVec3& half, double radius)
{
	PosedCollider c;
	c.c = center;
	c.r = rot;
	c.h = half;
	c.radius = radius;
	DVec3 g;
	return LozengeSd(p, c, g);
}

Expected<DrapeResult> SolveDrape(const DrapeInput& in)
{
	const std::size_t N = in.positions.size();
	const std::size_t J = in.parent.size();
	if (in.bindPosition.size() != J || in.bindRotation.size() != J || in.joints.size() != N || in.weights.size() != N || in.fixed.size() != N ||
	    in.pinned.size() != N || in.measured.size() != N)
		return Error{ "MMD-DRAPE", "drape input sizes do not match" };
	for (std::size_t j = 0; j < J; ++j)
		if (in.parent[j] >= static_cast<int>(j))
			return Error{ "MMD-DRAPE", "drape skeleton is not ordered parents first" };
	if (in.fitJoints.empty())
		return Error{ "MMD-DRAPE", "no joint to fit" };
	for (int f : in.fitJoints)
		if (f < 0 || static_cast<std::size_t>(f) >= J)
			return Error{ "MMD-DRAPE", "fitted joint out of range" };
	for (const auto& t : in.triangles)
		for (std::uint32_t v : t)
			if (v >= N)
				return Error{ "MMD-DRAPE", "triangle index out of range" };
	if (!(in.params.substep > 0.0f))
		return Error{ "MMD-DRAPE", "substep must be > 0" };

	const Skeleton sk(in);
	// reference pose (pose increments only)
	std::vector<DMat3> Dpose(J);
	std::vector<char>  hasPose(J, 0);
	for (const auto& kv : in.poseIncrements)
	{
		const std::size_t j = static_cast<std::size_t>(kv.first);
		if (j >= J)
			return Error{ "MMD-DRAPE", "pose joint out of range" };
		const int   p = in.parent[j];
		const DMat3 Bp = p >= 0 ? sk.B[static_cast<std::size_t>(p)] : DMat3();
		Dpose[j] = Mul(Mul(T(Bp), DMat3::FromQuat(kv.second.Normalized())), Bp);
		hasPose[j] = 1;
	}
	std::vector<DMat3> G0;
	std::vector<DVec3> T0;
	sk.Fk(Dpose, hasPose, G0, T0);
	Skinned authored;
	Skin(in, sk, G0, T0, authored);
	const std::vector<PosedCollider> prox = PoseColliders(in, sk, G0, T0);
	const Links                      L = MeshLinks(in.triangles);
	std::vector<double>              L0(L.edges.size());
	for (std::size_t e = 0; e < L.edges.size(); ++e)
		L0[e] = (in.positions[L.edges[e][0]] - in.positions[L.edges[e][1]]).Length();
	std::vector<char> freeP(N);
	for (std::size_t i = 0; i < N; ++i)
		freeP[i] = in.fixed[i] ? 0 : 1;

	DrapeResult res;
	res.authored = authored.x;
	res.settled = Settle(in, authored.x, freeP, L, prox, res.settleMaxSpeed, res.selfContacts);
	for (const DVec3& p : res.settled)
		if (!Finite(p))
			return Error{ "MMD-DRAPE", "the settle produced non-finite positions" };

	// fit
	Fitter      fit(in, sk, Dpose, hasPose);
	FitTerms    terms;
	terms.in = &in;
	terms.target = &res.settled;
	terms.edges = &L.edges;
	terms.L0 = &L0;
	terms.sw = std::sqrt(std::max(0.0, static_cast<double>(in.params.edgeWeight)));
	terms.stretchOnly = in.params.stretchOnly;
	const std::size_t M = 3 * in.fitJoints.size();
	std::vector<DMat3> G;
	std::vector<DVec3> Tp;
	Skinned            cur;
	fit.Evaluate(G, Tp, cur);
	double              cost = terms.Cost(cur.x);
	double              prevCost = cost;
	double              mu = 1e-3;
	std::vector<std::vector<DVec3>> V;
	std::vector<double> A(M * M), g(M), delta;
	int                 iters = 0;
	for (int it = 0; it < 60; ++it)
	{
		fit.Lever(Tp, cur, V);
		std::fill(A.begin(), A.end(), 0.0);
		std::fill(g.begin(), g.end(), 0.0);
		// position term: J_i block for joint b = -[V_b]x ; J^T J block (b,c) = [V_b]x^T [V_c]x ; J^T r = V_b x r
		for (std::size_t i = 0; i < N; ++i)
		{
			const std::vector<int>& aff = fit.Affecting(i);
			if (aff.empty())
				continue;
			const DVec3 r = cur.x[i] - res.settled[i];
			for (std::size_t a = 0; a < aff.size(); ++a)
			{
				const DVec3  Va = V[i][a];
				const DVec3  gr = Va.Cross(r);
				const std::size_t ca = 3 * static_cast<std::size_t>(aff[a]);
				g[ca] += gr.x, g[ca + 1] += gr.y, g[ca + 2] += gr.z;
				// [Va]x^T [Vb]x = (Va.Vb) I - Vb Va^T
				for (std::size_t b = 0; b < aff.size(); ++b)
				{
					const DVec3       Vb = V[i][b];
					const std::size_t cb = 3 * static_cast<std::size_t>(aff[b]);
					const double      dot = Va.Dot(Vb);
					for (int p = 0; p < 3; ++p)
						for (int q = 0; q < 3; ++q)
							A[(ca + static_cast<std::size_t>(p)) * M + cb + static_cast<std::size_t>(q)] += (p == q ? dot : 0.0) - Vb[q] * Va[p];
				}
			}
		}
		// edge term: row block for joint f = sw * ((Va_f - Vb_f) x dh)
		std::vector<std::pair<int, DVec3>> row;
		for (std::size_t e = 0; e < L.edges.size(); ++e)
		{
			const std::uint32_t a = L.edges[e][0], b = L.edges[e][1];
			const DVec3         dvec = cur.x[a] - cur.x[b];
			const double        ln = dvec.Length();
			double              r2 = terms.sw * (ln - L0[e]);
			if (terms.stretchOnly && ln <= L0[e])
				continue;
			if (terms.stretchOnly)
				r2 = std::max(r2, 0.0);
			const DVec3 dh = dvec * (1.0 / std::max(ln, 1e-12));
			row.clear();
			const auto& fa = fit.Affecting(a);
			const auto& fb = fit.Affecting(b);
			std::size_t ia = 0, ib = 0;
			while (ia < fa.size() || ib < fb.size())
			{
				int   f;
				DVec3 d;
				if (ib >= fb.size() || (ia < fa.size() && fa[ia] < fb[ib]))
					f = fa[ia], d = V[a][ia], ++ia;
				else if (ia >= fa.size() || fb[ib] < fa[ia])
					f = fb[ib], d = -V[b][ib], ++ib;
				else
					f = fa[ia], d = V[a][ia] - V[b][ib], ++ia, ++ib;
				row.push_back({ f, d.Cross(dh) * terms.sw });
			}
			for (const auto& ra : row)
			{
				const std::size_t ca = 3 * static_cast<std::size_t>(ra.first);
				for (int p = 0; p < 3; ++p)
					g[ca + static_cast<std::size_t>(p)] += ra.second[p] * r2;
				for (const auto& rb : row)
				{
					const std::size_t cb = 3 * static_cast<std::size_t>(rb.first);
					for (int p = 0; p < 3; ++p)
						for (int q = 0; q < 3; ++q)
							A[(ca + static_cast<std::size_t>(p)) * M + cb + static_cast<std::size_t>(q)] += ra.second[p] * rb.second[q];
				}
			}
		}
		double c2 = cost;
		bool   accepted = false;
		while (true)
		{
			std::vector<double> Am = A, rhs(M);
			for (std::size_t k = 0; k < M; ++k)
			{
				Am[k * M + k] += mu * (A[k * M + k] + 1e-9);
				rhs[k] = -g[k];
			}
			const std::vector<DMat3> old = fit.D();
			if (SolveDense(Am, rhs, M, delta))
			{
				fit.Apply(delta, G);
				std::vector<DMat3> G2;
				std::vector<DVec3> T2;
				Skinned            s2;
				fit.Evaluate(G2, T2, s2);
				c2 = terms.Cost(s2.x);
				if (c2 < cost)
				{
					mu = std::max(mu / 3.0, 1e-7);
					G = G2, Tp = T2, cur = s2;
					accepted = true;
					break;
				}
				fit.SetD(old);
			}
			mu *= 4.0;
			if (mu > 1e6)
				break;
		}
		++iters;
		if (!accepted || (prevCost - c2) < 1e-10 * std::max(prevCost, 1e-12))
		{
			if (accepted)
				cost = c2;
			break;
		}
		prevCost = cost = c2;
	}
	res.lmIterations = iters;
	res.fitted = cur.x;
	for (const DVec3& p : res.fitted)
		if (!Finite(p))
			return Error{ "MMD-DRAPE", "the fit produced non-finite positions" };

	// joint-local deltas: relative (fitted) = D r0 ; relative (pose only) = Dpose r0 ; delta = (Dpose r0)^T (D r0)
	for (int f : in.fitJoints)
	{
		const std::size_t j = static_cast<std::size_t>(f);
		const DMat3       rel = Mul(fit.D()[j], sk.r0[j]);
		const DMat3       rel0 = hasPose[j] ? Mul(Dpose[j], sk.r0[j]) : sk.r0[j];
		const DMat3       dl = Mul(T(rel0), rel);
		DQuat             q = dl.ToQuat().Normalized();
		if (q.w < 0.0)
			q = -q;
		res.rotations.push_back({ f, q });
		res.jointDeg.push_back(AngleDeg(dl));
	}

	// metrics (reference pose)
	res.settledFromAuthored = Stats(res.settled, res.authored, in.measured);
	res.fitError = Stats(res.fitted, res.settled, in.measured);
	res.pinnedMoved = Stats(res.fitted, res.authored, in.pinned);
	res.fixedMoved = Stats(res.fitted, res.authored, in.fixed);
	std::vector<char> edgeMask(L.edges.size(), 0);
	for (std::size_t e = 0; e < L.edges.size(); ++e)
		edgeMask[e] = (!fit.Affecting(L.edges[e][0]).empty() || !fit.Affecting(L.edges[e][1]).empty()) ? 1 : 0;
	res.fittedEdges = EdgeStats(res.fitted, L.edges, L0, edgeMask);
	res.settledEdges = EdgeStats(res.settled, L.edges, L0, edgeMask);
	std::vector<char> pen(N);
	for (std::size_t i = 0; i < N; ++i)
		pen[i] = freeP[i] && in.measured[i];
	double dummy = 0.0;
	Penetration(res.fitted, prox, pen, 0.01, res.penetrationsFitted, res.penetrationFittedWorstCm);
	Penetration(res.authored, prox, pen, 0.01, res.penetrationsAuthored, dummy);
	{
		// the drape applied in the bind pose (no pose increments): what the cloth starts from in an A-pose
		DrapeInput bindIn = in;
		bindIn.poseIncrements.clear();
		std::map<int, DMat3> local;
		for (const auto& r : res.rotations)
			local[r.first] = DMat3::FromQuat(r.second);
		std::vector<DMat3> Gb;
		std::vector<DVec3> Tb;
		DrapeForwardKinematics(bindIn, local, Gb, Tb);
		const std::vector<DVec3> xb = DrapeSkin(bindIn, Gb, Tb);
		std::vector<DMat3> Gb0;
		std::vector<DVec3> Tb0;
		DrapeForwardKinematics(bindIn, {}, Gb0, Tb0);
		const std::vector<PosedCollider> proxBind = PoseColliders(bindIn, sk, Gb0, Tb0);
		Penetration(xb, proxBind, pen, 0.01, res.penetrationsBind, res.penetrationBindWorstCm);
		Penetration(DrapeSkin(bindIn, Gb0, Tb0), proxBind, pen, 0.01, res.penetrationsBindAuthored, dummy);
	}
	res.selfCrossingsSettled = SelfCrossings(res.settled, in.triangles, L.edges);
	res.selfCrossingsFitted = SelfCrossings(res.fitted, in.triangles, L.edges);
	return res;
}

// ---------------------------------------------------------------- converter glue
Expected<DrapeResult> SolveSheetDrape(const PhysicsPlan& plan, const PhysSheet& strip, const PhysSheet& part, const CeSkeleton& skel,
                                      const CeSkin& simSkin, IConvertListener* listener)
{
	(void)listener;
	DrapeResult empty;
	if (!strip.drape.enabled)
		return empty;
	DrapeInput in;
	in.params = strip.drape;
	std::map<std::string, int> byName;
	for (std::size_t j = 0; j < skel.joints.size(); ++j)
	{
		const CeJoint& cj = skel.joints[j];
		in.parent.push_back(cj.parent);
		in.bindPosition.push_back(DVec3(cj.bindPosition.x, cj.bindPosition.y, cj.bindPosition.z));
		in.bindRotation.push_back(DQuat(cj.bindRotation.x, cj.bindRotation.y, cj.bindRotation.z, cj.bindRotation.w));
		in.jointNames.push_back(cj.name);
		byName[cj.name] = static_cast<int>(j);
	}
	auto jointOfBone = [&](int b) { return b >= 0 && static_cast<std::size_t>(b) < skel.pmxBoneToJoint.size() ? skel.pmxBoneToJoint[static_cast<std::size_t>(b)] : -1; };
	std::set<int> partJoints, regionJoints, pinJoints;
	for (int b : part.pmxBones)
		partJoints.insert(jointOfBone(b));
	for (int b : part.pinBones)
		pinJoints.insert(jointOfBone(b));
	if (in.params.regions == "all")
		regionJoints = partJoints;
	else
		for (const SheetRowRun& run : strip.prow.runs)
			if (run.system == "vcloth" && run.mmdHinge)
				for (int k = run.first; k <= run.last && k < static_cast<int>(strip.columns.size()); ++k)
					for (int b : strip.columns[static_cast<std::size_t>(k)])
						if (partJoints.count(jointOfBone(b)))
							regionJoints.insert(jointOfBone(b));
	partJoints.erase(-1);
	regionJoints.erase(-1);
	pinJoints.erase(-1);
	for (int j : regionJoints)
		if (!(in.params.keepPinRows && pinJoints.count(j)))
			in.fitJoints.push_back(j);
	if (in.fitJoints.empty())
		return Error{ "MMD-DRAPE", "sheet '" + strip.key + "': Drape Regions '" + in.params.regions + "' has no joint to fit (no MMD-hinge vcloth run?)" };
	// sim mesh, its skinning (float weights of the sim skin), pins
	const std::size_t N = simSkin.positions.size();
	for (std::size_t i = 0; i < N; ++i)
	{
		const Vec3& p = simSkin.positions[i];
		in.positions.push_back(DVec3(p.x, p.y, p.z));
		std::array<int, 4>    jj = { -1, -1, -1, -1 };
		std::array<double, 4> ww = { 0, 0, 0, 0 };
		double                sum = 0.0;
		const cgf::IntSkinVertex& iv = simSkin.intVertices[simSkin.extToInt[i]];
		for (int k = 0; k < 4; ++k)
			if (iv.weights[k] > 0.0f)
			{
				jj[static_cast<std::size_t>(k)] = iv.boneIds[k];
				ww[static_cast<std::size_t>(k)] = iv.weights[k];
				sum += iv.weights[k];
			}
		double outside = 0.0, pinRows = 0.0, drapable = 0.0;
		for (int k = 0; k < 4; ++k)
		{
			if (jj[static_cast<std::size_t>(k)] < 0)
				continue;
			ww[static_cast<std::size_t>(k)] /= sum > 0.0 ? sum : 1.0;
			const int    j = jj[static_cast<std::size_t>(k)];
			const double w = ww[static_cast<std::size_t>(k)];
			if (!partJoints.count(j))
				outside += w;
			else if (pinJoints.count(j))
				pinRows += w;
			if (std::find(in.fitJoints.begin(), in.fitJoints.end(), j) != in.fitJoints.end())
				drapable += w;
			else
			{
				// a joint below a fitted joint (none in a strip's columns, but keep the rule general): moved by it
				for (int a = in.parent[static_cast<std::size_t>(j)]; a >= 0; a = in.parent[static_cast<std::size_t>(a)])
					if (std::find(in.fitJoints.begin(), in.fitJoints.end(), a) != in.fitJoints.end())
					{
						drapable += w;
						break;
					}
			}
		}
		in.joints.push_back(jj);
		in.weights.push_back(ww);
		const double thr = part.vcloth.pinThreshold;
		const bool   pinned = outside + pinRows >= thr;   // the converter's pin rule (Converter.cpp sim skin colour)
		const bool   fixed = (1.0 - drapable) >= thr || (in.params.keepPinRows ? pinned : outside >= thr);
		in.pinned.push_back(pinned ? 1 : 0);
		in.fixed.push_back(fixed ? 1 : 0);
		in.measured.push_back(fixed ? 0 : 1);
	}
	for (std::size_t t = 0; t + 2 < simSkin.indices.size(); t += 3)
		in.triangles.push_back({ simSkin.indices[t], simSkin.indices[t + 1], simSkin.indices[t + 2] });
	// reference pose
	if (in.params.pose == "armsdown")
	{
		for (int side = 0; side < 2; ++side)
		{
			const char* nm = side == 0 ? "Arm_L" : "Arm_R";
			auto        it = byName.find(nm);
			if (it == byName.end())
				return Error{ "MMD-DRAPE", std::string("Drape Pose armsdown needs the joint ") + nm + "; use Pose bind" };
			const double sx = side == 0 ? -1.0 : 1.0;
			// the arm turned down about the model's front axis by ArmsDownDeg, and 8 deg forward (prototype pose_dict)
			const DMat3 W = Mul(AxisRot(DVec3(0, 1, 0), sx * in.params.armsDownDeg), AxisRot(DVec3(1, 0, 0), -8.0));
			in.poseIncrements[it->second] = W.ToQuat().Normalized();
		}
	}
	// colliders: the CA_PROX of purpose 1 (what the VCloth sees)
	for (const ClothProxy& cp : ClothProxies(plan))
	{
		auto it = byName.find(cp.joint);
		if (it == byName.end())
			continue;
		DrapeCollider c;
		c.name = cp.name;
		c.joint = it->second;
		c.center = DVec3(cp.position.x, cp.position.y, cp.position.z);
		c.rotation = DQuat(cp.rotation.x, cp.rotation.y, cp.rotation.z, cp.rotation.w);
		c.half = DVec3(cp.params.x, cp.params.y, cp.params.z);
		c.radius = cp.params.w;
		in.colliders.push_back(c);
	}
	return SolveDrape(in);
}

std::string DrapeCdfFragment(const std::string& partKey, const DrapeResult& r, const CeSkeleton& skel)
{
	std::string x;
	for (const auto& kv : r.rotations)
	{
		const DQuat& q = kv.second;
		x += "  <MMDDrape Sheet=\"" + partKey + "\" Joint=\"" + skel.joints[static_cast<std::size_t>(kv.first)].name + "\" Rotation=\"" +
		     JsonWriter::FormatFloat(q.w) + "," + JsonWriter::FormatFloat(q.x) + "," + JsonWriter::FormatFloat(q.y) + "," +
		     JsonWriter::FormatFloat(q.z) + "\"/>\n";
	}
	return x;
}

} // namespace mmd
