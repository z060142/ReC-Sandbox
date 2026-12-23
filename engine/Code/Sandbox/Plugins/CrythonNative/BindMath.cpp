// CrythonNative - CryMath value types: Vec3, Quat, Matrix34, AABB, ColorF.
//
// Every API that takes a Vec3 also accepts a tuple/list of three numbers, and
// Quat accepts (w, x, y, z). Angles in this API are degrees unless the name
// says radians.
#include "StdAfx.h"
#include "Bindings.h"

#include <cmath>

namespace CrythonNative
{
namespace
{
float ItemAsFloat(const py::sequence& seq, size_t index)
{
	return py::cast<float>(seq[index]);
}

Vec3 Vec3FromSequence(const py::sequence& seq)
{
	if (py::len(seq) != 3)
		throw py::value_error("Vec3 needs exactly 3 numbers");
	return Vec3(ItemAsFloat(seq, 0), ItemAsFloat(seq, 1), ItemAsFloat(seq, 2));
}

std::string FloatText(float value)
{
	return Format("%.6g", value);
}

// Works for Matrix34 (Matrix34H on SSE platforms) and Matrix34_tpl: strips
// scale by normalizing the basis columns before converting.
Quat RotationFromMatrix(const Matrix34& tm)
{
	const Vec3 x = tm.GetColumn0().GetNormalizedSafe(Vec3(1.0f, 0.0f, 0.0f));
	const Vec3 y = tm.GetColumn1().GetNormalizedSafe(Vec3(0.0f, 1.0f, 0.0f));
	const Vec3 z = tm.GetColumn2().GetNormalizedSafe(Vec3(0.0f, 0.0f, 1.0f));
	Matrix33 basis;
	basis.SetFromVectors(x, y, z);
	return Quat(basis).GetNormalized();
}
} // namespace

void RegisterMath(py::module_& m)
{
	//////////////////////////////////////////////////////////////////////////
	py::class_<Vec3>(m, "Vec3", "3D vector (Vec3_tpl<float>). Accepts any 3-sequence where a Vec3 is expected.")
		.def(py::init([]() { return Vec3(0.0f, 0.0f, 0.0f); }))
		.def(py::init([](float x, float y, float z) { return Vec3(x, y, z); }), py::arg("x"), py::arg("y"), py::arg("z"))
		.def(py::init(&Vec3FromSequence), py::arg("xyz"))
		.def_readwrite("x", &Vec3::x)
		.def_readwrite("y", &Vec3::y)
		.def_readwrite("z", &Vec3::z)
		.def("length", [](const Vec3& v) { return v.GetLength(); })
		.def("length_squared", [](const Vec3& v) { return v.GetLengthSquared(); })
		.def("normalized", [](const Vec3& v) { return v.GetNormalizedSafe(Vec3(0.0f, 0.0f, 0.0f)); })
		.def("dot", [](const Vec3& a, const Vec3& b) { return a.Dot(b); }, py::arg("other"))
		.def("cross", [](const Vec3& a, const Vec3& b) { return a.Cross(b); }, py::arg("other"))
		.def("distance", [](const Vec3& a, const Vec3& b) { return (a - b).GetLength(); }, py::arg("other"))
		.def("lerp", [](const Vec3& a, const Vec3& b, float t) { return a + (b - a) * t; }, py::arg("other"), py::arg("t"))
		.def("to_tuple", [](const Vec3& v) { return py::make_tuple(v.x, v.y, v.z); })
		.def(py::self + py::self)
		.def(py::self - py::self)
		.def(py::self += py::self)
		.def(py::self -= py::self)
		.def("__mul__", [](const Vec3& v, float s) { return v * s; })
		.def("__rmul__", [](const Vec3& v, float s) { return v * s; })
		.def("__truediv__", [](const Vec3& v, float s) { return v / s; })
		.def("__neg__", [](const Vec3& v) { return -v; })
		.def("__eq__", [](const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; })
		.def("__ne__", [](const Vec3& a, const Vec3& b) { return !(a.x == b.x && a.y == b.y && a.z == b.z); })
		.def("__len__", [](const Vec3&) { return 3; })
		.def("__getitem__", [](const Vec3& v, int i)
		{
			if (i < 0) i += 3;
			if (i < 0 || i > 2) throw py::index_error("Vec3 index out of range");
			return v[i];
		})
		.def("__setitem__", [](Vec3& v, int i, float value)
		{
			if (i < 0) i += 3;
			if (i < 0 || i > 2) throw py::index_error("Vec3 index out of range");
			v[i] = value;
		})
		.def("__iter__", [](const Vec3& v) { return py::iter(py::make_tuple(v.x, v.y, v.z)); })
		.def("__repr__", [](const Vec3& v) { return "Vec3(" + FloatText(v.x) + ", " + FloatText(v.y) + ", " + FloatText(v.z) + ")"; })
		.def(py::pickle([](const Vec3& v) { return py::make_tuple(v.x, v.y, v.z); },
		                [](py::tuple t) { return Vec3FromSequence(t); }));
	py::implicitly_convertible<py::tuple, Vec3>();
	py::implicitly_convertible<py::list, Vec3>();

	//////////////////////////////////////////////////////////////////////////
	py::class_<Quat>(m, "Quat", "Rotation quaternion (Quat_tpl<float>), components w, x, y, z.")
		.def(py::init([]() { return Quat(IDENTITY); }))
		.def(py::init([](float w, float x, float y, float z) { return Quat(w, x, y, z); }), py::arg("w"), py::arg("x"), py::arg("y"), py::arg("z"))
		.def(py::init([](const py::sequence& s)
		{
			if (py::len(s) != 4)
				throw py::value_error("Quat needs (w, x, y, z)");
			return Quat(ItemAsFloat(s, 0), ItemAsFloat(s, 1), ItemAsFloat(s, 2), ItemAsFloat(s, 3));
		}), py::arg("wxyz"))
		.def_readwrite("w", &Quat::w)
		.def_property("x", [](const Quat& q) { return q.v.x; }, [](Quat& q, float value) { q.v.x = value; })
		.def_property("y", [](const Quat& q) { return q.v.y; }, [](Quat& q, float value) { q.v.y = value; })
		.def_property("z", [](const Quat& q) { return q.v.z; }, [](Quat& q, float value) { q.v.z = value; })
		.def_static("identity", []() { return Quat(IDENTITY); })
		.def_static("from_euler", [](float x, float y, float z)
		{
			return Quat::CreateRotationXYZ(Ang3(DEG2RAD(x), DEG2RAD(y), DEG2RAD(z)));
		}, py::arg("x_deg"), py::arg("y_deg"), py::arg("z_deg"),
		"Rotation from XYZ Euler angles in degrees (CRYENGINE convention: x=pitch, y=roll, z=yaw).")
		.def_static("from_euler_radians", [](float x, float y, float z) { return Quat::CreateRotationXYZ(Ang3(x, y, z)); },
		            py::arg("x"), py::arg("y"), py::arg("z"))
		.def_static("from_axis_angle", [](const Vec3& axis, float degrees)
		{
			return Quat::CreateRotationAA(DEG2RAD(degrees), axis.GetNormalizedSafe(Vec3(0.0f, 0.0f, 1.0f)));
		}, py::arg("axis"), py::arg("degrees"))
		.def_static("from_direction", [](const Vec3& direction)
		{
			return Quat::CreateRotationVDir(direction.GetNormalizedSafe(Vec3(0.0f, 1.0f, 0.0f)));
		}, py::arg("direction"), "Rotation whose forward (+Y) axis points along `direction` (no roll).")
		.def_static("slerp", [](const Quat& a, const Quat& b, float t) { return Quat::CreateSlerp(a, b, t); },
		            py::arg("a"), py::arg("b"), py::arg("t"))
		.def("to_euler", [](const Quat& q)
		{
			const Ang3 angles = Ang3::GetAnglesXYZ(q);
			return Vec3(RAD2DEG(angles.x), RAD2DEG(angles.y), RAD2DEG(angles.z));
		}, "XYZ Euler angles in degrees as Vec3(x, y, z).")
		.def("to_euler_radians", [](const Quat& q)
		{
			const Ang3 angles = Ang3::GetAnglesXYZ(q);
			return Vec3(angles.x, angles.y, angles.z);
		})
		.def("normalized", [](const Quat& q) { return q.GetNormalized(); })
		.def("inverted", [](const Quat& q) { return q.GetInverted(); })
		.def_property_readonly("forward", [](const Quat& q) { return q.GetColumn1(); }, "Local +Y axis in world space.")
		.def_property_readonly("right", [](const Quat& q) { return q.GetColumn0(); }, "Local +X axis in world space.")
		.def_property_readonly("up", [](const Quat& q) { return q.GetColumn2(); }, "Local +Z axis in world space.")
		.def("rotate", [](const Quat& q, const Vec3& v) { return q * v; }, py::arg("vector"))
		.def("__mul__", [](const Quat& a, const Quat& b) { return a * b; })
		.def("__mul__", [](const Quat& q, const Vec3& v) { return q * v; })
		.def("to_tuple", [](const Quat& q) { return py::make_tuple(q.w, q.v.x, q.v.y, q.v.z); })
		.def("__iter__", [](const Quat& q) { return py::iter(py::make_tuple(q.w, q.v.x, q.v.y, q.v.z)); })
		.def("__eq__", [](const Quat& a, const Quat& b) { return a.w == b.w && a.v.x == b.v.x && a.v.y == b.v.y && a.v.z == b.v.z; })
		.def("__repr__", [](const Quat& q)
		{
			return "Quat(" + FloatText(q.w) + ", " + FloatText(q.v.x) + ", " + FloatText(q.v.y) + ", " + FloatText(q.v.z) + ")";
		})
		.def(py::pickle([](const Quat& q) { return py::make_tuple(q.w, q.v.x, q.v.y, q.v.z); },
		                [](py::tuple t) { return Quat(t[0].cast<float>(), t[1].cast<float>(), t[2].cast<float>(), t[3].cast<float>()); }));
	py::implicitly_convertible<py::tuple, Quat>();
	py::implicitly_convertible<py::list, Quat>();

	//////////////////////////////////////////////////////////////////////////
	py::class_<Matrix34>(m, "Matrix34", "3x4 affine transform (rotation/scale + translation).")
		.def(py::init([]() { return Matrix34(IDENTITY); }))
		.def_static("identity", []() { return Matrix34(IDENTITY); })
		.def_static("from_trs", [](const Vec3& pos, const Quat& rot, const Vec3& scale)
		{
			return Matrix34::Create(scale, rot, pos);
		}, py::arg("position"), py::arg("rotation") = Quat(IDENTITY), py::arg("scale") = Vec3(1.0f, 1.0f, 1.0f))
		.def_property("translation", [](const Matrix34& tm) { return tm.GetTranslation(); },
		              [](Matrix34& tm, const Vec3& pos) { tm.SetTranslation(pos); })
		.def_property_readonly("rotation", &RotationFromMatrix)
		.def_property_readonly("scale", [](const Matrix34& tm)
		{
			return Vec3(tm.GetColumn0().GetLength(), tm.GetColumn1().GetLength(), tm.GetColumn2().GetLength());
		})
		.def("column", [](const Matrix34& tm, int index)
		{
			if (index < 0 || index > 3) throw py::index_error("Matrix34 column index is 0..3");
			return tm.GetColumn(index);
		}, py::arg("index"))
		.def("get", [](const Matrix34& tm, int row, int column)
		{
			if (row < 0 || row > 2 || column < 0 || column > 3) throw py::index_error("Matrix34 element is (0..2, 0..3)");
			return tm(row, column);
		}, py::arg("row"), py::arg("column"))
		.def("set", [](Matrix34& tm, int row, int column, float value)
		{
			if (row < 0 || row > 2 || column < 0 || column > 3) throw py::index_error("Matrix34 element is (0..2, 0..3)");
			tm(row, column) = value;
		}, py::arg("row"), py::arg("column"), py::arg("value"))
		.def("inverted", [](const Matrix34& tm) { return tm.GetInverted(); })
		.def("transform_point", [](const Matrix34& tm, const Vec3& p) { return tm.TransformPoint(p); }, py::arg("point"))
		.def("transform_vector", [](const Matrix34& tm, const Vec3& v) { return tm.TransformVector(v); }, py::arg("vector"))
		.def("__mul__", [](const Matrix34& a, const Matrix34& b) { return a * b; })
		.def("to_rows", [](const Matrix34& tm)
		{
			py::list rows;
			for (int r = 0; r < 3; ++r)
				rows.append(py::make_tuple(tm(r, 0), tm(r, 1), tm(r, 2), tm(r, 3)));
			return rows;
		})
		.def("__repr__", [](const Matrix34& tm)
		{
			const Vec3 t = tm.GetTranslation();
			return "Matrix34(translation=(" + FloatText(t.x) + ", " + FloatText(t.y) + ", " + FloatText(t.z) + "))";
		});

	//////////////////////////////////////////////////////////////////////////
	py::class_<AABB>(m, "AABB", "Axis-aligned bounding box.")
		.def(py::init([]() { AABB box; box.Reset(); return box; }))
		.def(py::init([](const Vec3& mn, const Vec3& mx) { return AABB(mn, mx); }), py::arg("min"), py::arg("max"))
		.def_readwrite("min", &AABB::min)
		.def_readwrite("max", &AABB::max)
		.def_property_readonly("center", [](const AABB& box) { return box.GetCenter(); })
		.def_property_readonly("size", [](const AABB& box) { return box.GetSize(); })
		.def_property_readonly("radius", [](const AABB& box) { return box.GetRadius(); })
		.def("is_empty", [](const AABB& box) { return box.IsReset() || box.IsEmpty(); })
		.def("contains", [](const AABB& box, const Vec3& p) { return box.IsContainPoint(p); }, py::arg("point"))
		.def("expanded", [](const AABB& box, const Vec3& p) { AABB out = box; out.Add(p); return out; }, py::arg("point"))
		.def("merged", [](const AABB& box, const AABB& other) { AABB out = box; out.Add(other); return out; }, py::arg("other"))
		.def("__repr__", [](const AABB& box)
		{
			return "AABB(min=(" + FloatText(box.min.x) + ", " + FloatText(box.min.y) + ", " + FloatText(box.min.z) +
			       "), max=(" + FloatText(box.max.x) + ", " + FloatText(box.max.y) + ", " + FloatText(box.max.z) + "))";
		});

	//////////////////////////////////////////////////////////////////////////
	py::class_<ColorF>(m, "ColorF", "Linear RGBA color, components 0..1.")
		.def(py::init([]() { return ColorF(1.0f, 1.0f, 1.0f, 1.0f); }))
		.def(py::init([](float r, float g, float b, float a) { return ColorF(r, g, b, a); }),
		     py::arg("r"), py::arg("g"), py::arg("b"), py::arg("a") = 1.0f)
		.def(py::init([](const py::sequence& s)
		{
			const size_t n = py::len(s);
			if (n != 3 && n != 4)
				throw py::value_error("ColorF needs (r, g, b) or (r, g, b, a)");
			return ColorF(ItemAsFloat(s, 0), ItemAsFloat(s, 1), ItemAsFloat(s, 2), n == 4 ? ItemAsFloat(s, 3) : 1.0f);
		}), py::arg("rgba"))
		.def_readwrite("r", &ColorF::r)
		.def_readwrite("g", &ColorF::g)
		.def_readwrite("b", &ColorF::b)
		.def_readwrite("a", &ColorF::a)
		.def("to_tuple", [](const ColorF& c) { return py::make_tuple(c.r, c.g, c.b, c.a); })
		.def("__iter__", [](const ColorF& c) { return py::iter(py::make_tuple(c.r, c.g, c.b, c.a)); })
		.def("__repr__", [](const ColorF& c)
		{
			return "ColorF(" + FloatText(c.r) + ", " + FloatText(c.g) + ", " + FloatText(c.b) + ", " + FloatText(c.a) + ")";
		});
	py::implicitly_convertible<py::tuple, ColorF>();
	py::implicitly_convertible<py::list, ColorF>();
}

} // namespace CrythonNative
