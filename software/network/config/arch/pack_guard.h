/*
 * pack_guard.h - fail the build if a #pragma pack is left in force.
 *
 * lwIP wraps every protocol header struct in bpstruct.h / epstruct.h
 * (PACK_STRUCT_USE_INCLUDES). If epstruct.h does not restore the packing that
 * was active before, every class declared after the first lwIP header in a
 * translation unit gets a different layout than in a translation unit that
 * never saw lwIP (64-bit members aligned to 4 instead of 8).
 *
 * epstruct.h includes this file right after "#pragma pack(pop)". The probe
 * below uses a 64-bit member and the natural-alignment relation instead of a
 * fixed size, so it holds on every target ABI.
 *
 * Limits:
 *  - It runs once per translation unit (include guard), at the first lwIP
 *    epstruct.h include, and sees only the pack state at that point. A pack
 *    leaked by any other header, or introduced after that point, is not seen.
 *  - It fires for a translation unit that deliberately wraps an lwIP include
 *    in its own #pragma pack(push, n) with n < 8 (none does today).
 *  - It is skipped on 32-bit x86, where __alignof__ and the member alignment
 *    of long long disagree.
 */
#ifndef LWIP_PACK_GUARD_H
#define LWIP_PACK_GUARD_H

#if !defined(__i386__)

/* Quiet in pedantic C89/C++98 (-Wlong-long) where the diagnostic pragmas exist */
#if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 6))
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wlong-long"
__extension__ typedef unsigned long long lwip_pack_u64_t;
#pragma GCC diagnostic pop
#else
__extension__ typedef unsigned long long lwip_pack_u64_t;
#endif

struct lwip_pack_probe_t {
    char c;
    lwip_pack_u64_t v;
};

#define LWIP_PACK_PROBE_OK \
    (__builtin_offsetof(struct lwip_pack_probe_t, v) == __alignof__(lwip_pack_u64_t))

#if defined(__cplusplus) && (__cplusplus >= 201103L)
static_assert(LWIP_PACK_PROBE_OK, "stray #pragma pack in force after an lwIP header");
#elif defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
_Static_assert(LWIP_PACK_PROBE_OK, "stray #pragma pack in force after an lwIP header");
#else
typedef char lwip_pack_probe_check_t[LWIP_PACK_PROBE_OK ? 1 : -1];
#endif

#endif /* !__i386__ */
#endif /* LWIP_PACK_GUARD_H */
