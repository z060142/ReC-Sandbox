// CrythonNative - precompiled header.
#pragma once

#include <CryCore/Project/CryModuleDefs.h>
#include <CryCore/Platform/platform.h>

#define CRY_USE_MFC
#include <CryCore/Platform/CryAtlMfc.h>

// Python/pybind11 must be included before any Qt header: Qt defines the macro
// `slots`, which collides with a struct member in CPython's object.h.
#include "PyCommon.h"

#include <EditorCommon.h>
#include <IEditor.h>
