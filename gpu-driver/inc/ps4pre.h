/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* mingw-w64 kernel build: what the ReactOS / MIT WDDM headers expect */
#pragma once
#define __REACTOS__ 1
#ifndef APIENTRY
#define APIENTRY __stdcall
#endif
#include <specstrings.h>
#define _Pre_opt_bytecap_(x)
