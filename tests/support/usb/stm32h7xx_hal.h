#pragma once
// The USB middleware only needs CMSIS annotations in the native endpoint test.
#define __IO volatile
#define __PACKED __attribute__((packed))
#define __STATIC_INLINE static inline
#define UNUSED(x) ((void)(x))
