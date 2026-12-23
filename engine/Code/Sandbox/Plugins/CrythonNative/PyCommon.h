// CrythonNative - pybind11 include shim and shared helpers.
//
// Include order matters:
//  * Qt defines the macro `slots`, which collides with a member of CPython's
//    PyType_Spec, so it is pushed away while Python headers are parsed.
//  * Sandbox Debug links python37_d.lib (a Py_DEBUG build). pybind11 #undefs
//    _DEBUG around <Python.h> unless Py_DEBUG is already defined, which would
//    silently select the release ABI. Defining Py_DEBUG here keeps both sides
//    on the same ABI. Profile/Release are unaffected.
#pragma once

#if defined(slots)
	#pragma push_macro("slots")
	#undef slots
	#define CRYTHON_RESTORE_QT_SLOTS
#endif

#if defined(_DEBUG) && !defined(Py_DEBUG)
	#define Py_DEBUG
#endif

// CryCommon's platform.h poisons strdup ("#define strdup dont_use_strdup")
// because of its memory manager. Editor plugins build with
// NOT_USE_CRY_MEMORY_MANAGER, so pybind11's strdup/free pairing is safe; the
// macro is lifted only while the pybind11 headers are parsed.
#pragma push_macro("strdup")
#undef strdup

#pragma warning(push)
#pragma warning(disable: 4100 4127 4244 4267 4459 4505 4522 4702 4800 4996)
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/functional.h>
#include <pybind11/operators.h>
#include <pybind11/eval.h>
#pragma warning(pop)

#pragma pop_macro("strdup")

#if defined(CRYTHON_RESTORE_QT_SLOTS)
	#pragma pop_macro("slots")
	#undef CRYTHON_RESTORE_QT_SLOTS
#endif

#include <stdexcept>
#include <string>
#include <thread>

namespace py = pybind11;

//////////////////////////////////////////////////////////////////////////
// CryStringT<char> (the engine's `string`) <-> Python str.
// Decoding is lenient (invalid UTF-8 is replaced) so engine data never comes
// back as bytes or raises UnicodeDecodeError.
namespace pybind11 {
namespace detail {
template<> struct type_caster<CryStringT<char>>
{
	PYBIND11_TYPE_CASTER(CryStringT<char>, const_name("str"));

	bool load(handle src, bool convert)
	{
		if (!src)
			return false;
		if (PyUnicode_Check(src.ptr()))
		{
			Py_ssize_t size = 0;
			const char* utf8 = PyUnicode_AsUTF8AndSize(src.ptr(), &size);
			if (!utf8)
			{
				PyErr_Clear();
				return false;
			}
			value = CryStringT<char>(utf8, static_cast<size_t>(size));
			return true;
		}
		if (convert && PyBytes_Check(src.ptr()))
		{
			value = CryStringT<char>(PyBytes_AsString(src.ptr()), static_cast<size_t>(PyBytes_Size(src.ptr())));
			return true;
		}
		if (convert && PyObject_HasAttrString(src.ptr(), "__fspath__"))
		{
			object path = reinterpret_steal<object>(PyOS_FSPath(src.ptr()));
			if (!path)
			{
				PyErr_Clear();
				return false;
			}
			return load(path, false);
		}
		return false;
	}

	static handle cast(const CryStringT<char>& src, return_value_policy, handle)
	{
		return PyUnicode_DecodeUTF8(src.c_str(), static_cast<Py_ssize_t>(src.size()), "replace");
	}
};
} // namespace detail
} // namespace pybind11

namespace CrythonNative
{
//////////////////////////////////////////////////////////////////////////
// Exceptions. Translated to Python by Module.cpp:
//   Error              -> CrythonNative.CrythonError (RuntimeError)
//   InvalidHandleError -> CrythonNative.InvalidHandleError (CrythonError)
//   WrongThreadError   -> CrythonNative.WrongThreadError (CrythonError)
//   NotReadyError      -> CrythonNative.NotReadyError (CrythonError)
struct Error : public std::runtime_error
{
	explicit Error(const std::string& message) : std::runtime_error(message) {}
	explicit Error(const char* message) : std::runtime_error(message) {}
};

//! The handle (entity id, object GUID, layer, ...) no longer resolves.
struct InvalidHandleError : public Error
{
	using Error::Error;
};

//! Engine / editor APIs were called from a thread other than the editor main thread.
struct WrongThreadError : public Error
{
	using Error::Error;
};

//! A system is not available yet (no level loaded, editor still starting, game mode, ...).
struct NotReadyError : public Error
{
	using Error::Error;
};

//////////////////////////////////////////////////////////////////////////
// Thread guard. The editor main thread id is recorded when the plugin loads
// (plugins are constructed on the main thread).
void SetMainThreadId(std::thread::id id);
bool IsMainThread();

//! Throws WrongThreadError unless running on the editor main thread.
void RequireMainThread(const char* szWhat);

inline py::str ToPyStr(const char* szText)
{
	if (!szText)
		szText = "";
	return py::reinterpret_steal<py::str>(PyUnicode_DecodeUTF8(szText, static_cast<Py_ssize_t>(strlen(szText)), "replace"));
}

//! Prints the active Python exception (traceback) to stderr, which Sandbox
//! routes to the editor console, and clears it.
void PrintPythonException(py::error_already_set& error, const char* szContext);

//! printf-style helper producing a std::string.
std::string Format(const char* szFormat, ...);

} // namespace CrythonNative

// Every engine/editor binding starts with this line.
#define CN_MAIN_THREAD() ::CrythonNative::RequireMainThread(__FUNCTION__)
