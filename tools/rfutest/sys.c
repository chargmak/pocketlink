#include "global.h"
#undef CpuSet
#undef CpuFastSet
void CpuSet(const void *src, void *dest, u32 control) {
    register const void *r0 asm("r0") = src; register void *r1 asm("r1") = dest; register u32 r2 asm("r2") = control;
    asm volatile("swi 0x0B" : "+r"(r0), "+r"(r1), "+r"(r2) :: "r3", "memory");
}
void CpuFastSet(const void *src, void *dest, u32 control) {
    register const void *r0 asm("r0") = src; register void *r1 asm("r1") = dest; register u32 r2 asm("r2") = control;
    asm volatile("swi 0x0C" : "+r"(r0), "+r"(r1), "+r"(r2) :: "r3", "memory");
}
void *memcpy(void *d, const void *s, unsigned n) { u8 *a = d; const u8 *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, unsigned n) { u8 *a = d; while (n--) *a++ = c; return d; }
s32 Div(s32 n, s32 d) { register s32 r0 asm("r0") = n; register s32 r1 asm("r1") = d; asm volatile("swi 0x06" : "+r"(r0), "+r"(r1) :: "r3", "memory"); return r0; }
