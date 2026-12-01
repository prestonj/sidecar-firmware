// mac/shim/circle/types.h - Circle's integer names, for the Pi files sidecar-mac compiles unchanged (rec_pi.cpp)
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef uintptr_t uintptr;
typedef int boolean;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
