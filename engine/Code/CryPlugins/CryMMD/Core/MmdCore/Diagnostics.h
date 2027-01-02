// MmdCore - diagnostics, progress and error values.
//
// The library never prints, never exits and never throws across its API. Everything a caller may
// want to show goes through IConvertListener; failures come back as Error values.
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace mmd
{

enum class Severity
{
	Info,
	Warning,
	Error,
};

const char* SeverityName(Severity s);

struct Diagnostic
{
	Severity    severity = Severity::Info;
	std::string code;    //!< stable machine-readable id, e.g. "MMD-TEX-MISSING"
	std::string message; //!< human-readable, English, UTF-8
	std::string where;   //!< optional locator, e.g. "material:3", "bone:17"
};

//! Implemented by the caller (CLI, editor plugin, tests). Calls arrive on the converting thread.
class IConvertListener
{
public:
	virtual ~IConvertListener() = default;
	virtual void OnProgress(const char* stage, std::size_t done, std::size_t total) = 0;
	virtual void OnDiagnostic(const Diagnostic& d) = 0;
	//! Polled between steps; return true to abort the conversion.
	virtual bool IsCancelled() const { return false; }
};

//! Listener that keeps everything (used for the report and in tests).
class CollectingListener : public IConvertListener
{
public:
	void OnProgress(const char*, std::size_t, std::size_t) override {}
	void OnDiagnostic(const Diagnostic& d) override { diagnostics.push_back(d); }
	std::vector<Diagnostic> diagnostics;
};

struct Error
{
	std::string code;
	std::string message;
};

//! Minimal expected<T, Error>.
template<class T>
class Expected
{
public:
	Expected(T value) : m_value(std::move(value)), m_ok(true) {}
	Expected(Error error) : m_error(std::move(error)), m_ok(false) {}

	bool         Ok() const     { return m_ok; }
	explicit     operator bool() const { return m_ok; }
	T&           Value()        { return m_value; }
	const T&     Value() const  { return m_value; }
	const Error& GetError() const { return m_error; }

private:
	T     m_value{};
	Error m_error;
	bool  m_ok = false;
};

} // namespace mmd
