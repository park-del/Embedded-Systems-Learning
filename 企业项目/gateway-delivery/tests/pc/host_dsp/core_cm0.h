/* Host-only CMSIS core declarations. No MCU instructions are executed here. */
#ifndef GW_HOST_DSP_CORE_H
#define GW_HOST_DSP_CORE_H
#include <stdint.h>
#define __STATIC_INLINE static inline
#define __STATIC_FORCEINLINE static inline
#define __ALIGNED(x)
#if defined(_MSC_VER)
#define __PACKED
static inline uint32_t __CLZ(uint32_t value)
{ uint32_t n=0; if(!value)return 32; while(!(value&0x80000000u)){n++;value<<=1;} return n; }
#else
#define __PACKED __attribute__((packed))
static inline uint32_t __CLZ(uint32_t value) { return value ? (uint32_t)__builtin_clz(value) : 32u; }
#endif
#endif
