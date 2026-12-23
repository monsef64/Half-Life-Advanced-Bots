// h_export.cpp - standard HL export points for a metamod plugin.
//
// Follows the metamod stub plugin pattern: GiveFnptrsToDll receives
// the engine function table (proxied by metamod) and engine globals.
// The operator new/delete definitions keep the plugin free of a hard
// libstdc++ dependency on Linux, as in the original SDK examples.
#include "engine_bot.h"

#include <string.h>

#ifndef WINAPI
#define WINAPI
#endif

namespace hlab {
enginefuncs_t g_engfuncs;
globalvars_t *gpGlobals = NULL;
} // namespace hlab

using namespace hlab;

// Avoid linking to libstdc++ for operator new/delete (stub pattern).
#if defined(linux) || defined(__linux__)
extern "C" void __cxa_pure_virtual(void) {}

void *operator new(size_t size)
{
	return malloc(size);
}

void *operator new[](size_t size)
{
	return malloc(size);
}

void operator delete(void *ptr)
{
	free(ptr);
}

void operator delete[](void *ptr)
{
	free(ptr);
}

// Sized delete (referenced when built as C++14 and above).
void operator delete(void *ptr, size_t)
{
	free(ptr);
}

void operator delete[](void *ptr, size_t)
{
	free(ptr);
}

void *operator new(size_t size, void *ptr)
{
	(void)size;
	return ptr;
}

void *operator new[](size_t size, void *ptr)
{
	(void)size;
	return ptr;
}
#endif

// do some setup operations here.
extern "C" void WINAPI GiveFnptrsToDll(enginefuncs_t *pengfuncsFromEngine, globalvars_t *pGlobals)
{
	memcpy(&g_engfuncs, pengfuncsFromEngine, sizeof(enginefuncs_t));
	gpGlobals = pGlobals;
}
