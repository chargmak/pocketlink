#ifndef GLOBAL_H
#define GLOBAL_H
#define MODERN 1
#include "gba/types.h"
#include "gba/defines.h"
#include "gba/io_reg.h"
#include "gba/syscall.h"
#include "gba/macro.h"
typedef void (*IntrFunc)(void);
#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define NAKED __attribute__((naked))
#define asm_unified(x) asm(".syntax unified\n" x "\n.syntax divided")
#endif
