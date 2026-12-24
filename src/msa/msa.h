// The MIPS MSA intrinsics x264's kernels (common/mips) use, on WebAssembly
// SIMD. Arguments are in the MSA manual's order: (ws, wt), with wd first where
// the instruction also reads it. Interleave and pack take the lower elements
// from wt.
#ifndef FFMPEG_WASM_MSA_H
#define FFMPEG_WASM_MSA_H

#include <stdint.h>
#include <wasm_simd128.h>

// aligned(1): the kernels load and store unaligned pointers through these.
#define MSA_VEC(elem, name) \
    typedef elem name __attribute__((vector_size(16), aligned(1), may_alias))
MSA_VEC(int8_t, v16i8);
MSA_VEC(uint8_t, v16u8);
MSA_VEC(int16_t, v8i16);
MSA_VEC(uint16_t, v8u16);
MSA_VEC(int32_t, v4i32);
MSA_VEC(uint32_t, v4u32);
MSA_VEC(int64_t, v2i64);
MSA_VEC(uint64_t, v2u64);

#define MSA_FN static inline __attribute__((always_inline, unused))
#define MSA_V(x) ((v128_t)(x))

// Fill and element access
MSA_FN v16i8 __msa_fill_b(int32_t a) { return (v16i8)wasm_i8x16_splat((int8_t)a); }
MSA_FN v8i16 __msa_fill_h(int32_t a) { return (v8i16)wasm_i16x8_splat((int16_t)a); }
MSA_FN v4i32 __msa_fill_w(int32_t a) { return (v4i32)wasm_i32x4_splat(a); }
MSA_FN v2i64 __msa_fill_d(int64_t a) { return (v2i64)wasm_i64x2_splat(a); }
#define __msa_ldi_b __msa_fill_b
#define __msa_ldi_h __msa_fill_h

#define MSA_ELEM(s, st, ut, sr, ur, vs, mask)                                              \
    MSA_FN sr __msa_copy_s_##s(vs a, uint32_t n) { return (st)a[n & mask]; }               \
    MSA_FN ur __msa_copy_u_##s(vs a, uint32_t n) { return (ut)a[n & mask]; }               \
    MSA_FN vs __msa_insert_##s(vs d, uint32_t n, sr v) { d[n & mask] = (st)v; return d; }  \
    MSA_FN vs __msa_insve_##s(vs d, uint32_t n, vs a) { d[n & mask] = a[0]; return d; }    \
    MSA_FN vs __msa_splati_##s(vs a, uint32_t n) { return a[n & mask] - (vs){0}; }
MSA_ELEM(b, int8_t, uint8_t, int32_t, uint32_t, v16i8, 15)
MSA_ELEM(h, int16_t, uint16_t, int32_t, uint32_t, v8i16, 7)
MSA_ELEM(w, int32_t, uint32_t, int32_t, uint32_t, v4i32, 3)
MSA_ELEM(d, int64_t, uint64_t, int64_t, uint64_t, v2i64, 1)

// Bitwise
MSA_FN v16u8 __msa_andi_b(v16u8 a, uint32_t n) { return a & (v16u8)__msa_fill_b((int32_t)n); }
MSA_FN v16u8 __msa_xori_b(v16u8 a, uint32_t n) { return a ^ (v16u8)__msa_fill_b((int32_t)n); }
MSA_FN v16u8 __msa_bmnz_v(v16u8 d, v16u8 s, v16u8 t) { return (v16u8)wasm_v128_bitselect(MSA_V(s), MSA_V(d), MSA_V(t)); }
MSA_FN int32_t __msa_test_bz_v(v16u8 a) { return !wasm_v128_any_true(MSA_V(a)); }

// Add, absolute difference, average
MSA_FN v8i16 __msa_adds_s_h(v8i16 a, v8i16 b) { return (v8i16)wasm_i16x8_add_sat(MSA_V(a), MSA_V(b)); }
MSA_FN v8i16 __msa_add_a_h(v8i16 a, v8i16 b) { return (v8i16)wasm_i16x8_add(wasm_i16x8_abs(MSA_V(a)), wasm_i16x8_abs(MSA_V(b))); }
MSA_FN v4i32 __msa_add_a_w(v4i32 a, v4i32 b) { return (v4i32)wasm_i32x4_add(wasm_i32x4_abs(MSA_V(a)), wasm_i32x4_abs(MSA_V(b))); }
MSA_FN v16u8 __msa_asub_u_b(v16u8 a, v16u8 b)
{
    return (v16u8)wasm_v128_or(wasm_u8x16_sub_sat(MSA_V(a), MSA_V(b)), wasm_u8x16_sub_sat(MSA_V(b), MSA_V(a)));
}
MSA_FN v8u16 __msa_asub_s_h(v8i16 a, v8i16 b)
{
    return (v8u16)wasm_i16x8_sub(wasm_i16x8_max(MSA_V(a), MSA_V(b)), wasm_i16x8_min(MSA_V(a), MSA_V(b)));
}
MSA_FN v8i16 __msa_ave_s_h(v8i16 a, v8i16 b) { return (a & b) + ((a ^ b) >> 1); }
MSA_FN v16u8 __msa_aver_u_b(v16u8 a, v16u8 b) { return (v16u8)wasm_u8x16_avgr(MSA_V(a), MSA_V(b)); }
MSA_FN v8u16 __msa_aver_u_h(v8u16 a, v8u16 b) { return (v8u16)wasm_u16x8_avgr(MSA_V(a), MSA_V(b)); }

// Minimum, maximum, compare
MSA_FN v8i16 __msa_min_s_h(v8i16 a, v8i16 b) { return (v8i16)wasm_i16x8_min(MSA_V(a), MSA_V(b)); }
MSA_FN v8i16 __msa_max_s_h(v8i16 a, v8i16 b) { return (v8i16)wasm_i16x8_max(MSA_V(a), MSA_V(b)); }
MSA_FN v8i16 __msa_maxi_s_h(v8i16 a, int32_t n) { return __msa_max_s_h(a, __msa_fill_h(n)); }
MSA_FN v16i8 __msa_ceq_b(v16i8 a, v16i8 b) { return (v16i8)(a == b); }
MSA_FN v8i16 __msa_ceqi_h(v8i16 a, int32_t n) { return (v8i16)(a == __msa_fill_h(n)); }
MSA_FN v16i8 __msa_clti_s_b(v16i8 a, int32_t n) { return (v16i8)(a < __msa_fill_b(n)); }
MSA_FN v8i16 __msa_clti_s_h(v8i16 a, int32_t n) { return (v8i16)(a < __msa_fill_h(n)); }
MSA_FN v8i16 __msa_clei_s_h(v8i16 a, int32_t n) { return (v8i16)(a <= __msa_fill_h(n)); }
MSA_FN v8i16 __msa_cle_u_h(v8u16 a, v8u16 b) { return (v8i16)(a <= b); }

// Clamp to n + 1 bits.
MSA_FN v8i16 __msa_sat_s_h(v8i16 a, uint32_t n)
{
    return __msa_max_s_h(__msa_min_s_h(a, __msa_fill_h((1 << n) - 1)), __msa_fill_h(-(1 << n)));
}
MSA_FN v4i32 __msa_sat_s_w(v4i32 a, uint32_t n)
{
    v128_t max = wasm_i32x4_splat((int32_t)((1u << n) - 1));
    return (v4i32)wasm_i32x4_max(wasm_i32x4_min(MSA_V(a), max), wasm_v128_not(max));
}
MSA_FN v8u16 __msa_sat_u_h(v8u16 a, uint32_t n)
{
    return (v8u16)wasm_u16x8_min(MSA_V(a), wasm_i16x8_splat((int16_t)((2u << n) - 1)));
}

// Shifts. srar rounds: it adds the last bit shifted out.
MSA_FN v8i16 __msa_srl_h(v8i16 a, v8i16 b) { return (v8i16)((v8u16)a >> ((v8u16)b & 15)); }
#define MSA_SRAR(s, vs, mask)                                                              \
    MSA_FN vs __msa_srar_##s(vs a, vs b)                                                   \
    {                                                                                      \
        vs n = b & mask;                                                                   \
        vs round = (a >> ((n - 1) & mask)) & 1 & (vs)(n != 0);                             \
        return (a >> n) + round;                                                           \
    }                                                                                      \
    MSA_FN vs __msa_srari_##s(vs a, uint32_t n) { return __msa_srar_##s(a, __msa_fill_##s((int32_t)n)); }
MSA_SRAR(h, v8i16, 15)
MSA_SRAR(w, v4i32, 31)
MSA_SRAR(d, v2i64, 63)

// Even (E) and odd (O) elements widened to the next size
#define MSA_E(w, a, bits) ((w)(a) << bits >> bits)
#define MSA_O(w, a, bits) ((w)(a) >> bits)
#define MSA_HADD(s, wide, narrow, bits) \
    MSA_FN wide __msa_hadd_##s(narrow a, narrow b) { return MSA_O(wide, a, bits) + MSA_E(wide, b, bits); }
#define MSA_DOTP(s, wide, narrow, bits)                                                    \
    MSA_FN wide __msa_dotp_##s(narrow a, narrow b)                                         \
    {                                                                                      \
        return MSA_E(wide, a, bits) * MSA_E(wide, b, bits) + MSA_O(wide, a, bits) * MSA_O(wide, b, bits); \
    }                                                                                      \
    MSA_FN wide __msa_dpadd_##s(wide d, narrow a, narrow b) { return d + __msa_dotp_##s(a, b); }
MSA_HADD(s_h, v8i16, v16i8, 8)
MSA_HADD(u_h, v8u16, v16u8, 8)
MSA_HADD(s_w, v4i32, v8i16, 16)
MSA_HADD(u_w, v4u32, v8u16, 16)
MSA_HADD(s_d, v2i64, v4i32, 32)
MSA_HADD(u_d, v2u64, v4u32, 32)
MSA_DOTP(s_h, v8i16, v16i8, 8)
MSA_DOTP(u_h, v8u16, v16u8, 8)
MSA_DOTP(u_w, v4u32, v8u16, 16)
MSA_FN v4i32 __msa_dpadd_s_w(v4i32 d, v8i16 a, v8i16 b) { return d + (v4i32)wasm_i32x4_dot_i16x8(MSA_V(a), MSA_V(b)); }
MSA_FN v8i16 __msa_hsub_u_h(v16u8 a, v16u8 b) { return (v8i16)(MSA_O(v8u16, a, 8) - MSA_E(v8u16, b, 8)); }

// Interleave and pack
#define MSA_SHUF_B(a, b, ...) ((v16i8)__builtin_shufflevector((v16i8)(b), (v16i8)(a), __VA_ARGS__))
#define MSA_SHUF_H(a, b, ...) ((v8i16)__builtin_shufflevector((v8i16)(b), (v8i16)(a), __VA_ARGS__))
#define MSA_SHUF_W(a, b, ...) ((v4i32)__builtin_shufflevector((v4i32)(b), (v4i32)(a), __VA_ARGS__))
#define MSA_SHUF_D(a, b, ...) ((v2i64)__builtin_shufflevector((v2i64)(b), (v2i64)(a), __VA_ARGS__))
MSA_FN v16i8 __msa_ilvr_b(v16i8 a, v16i8 b) { return MSA_SHUF_B(a, b, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23); }
MSA_FN v16i8 __msa_ilvl_b(v16i8 a, v16i8 b) { return MSA_SHUF_B(a, b, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31); }
MSA_FN v16i8 __msa_ilvev_b(v16i8 a, v16i8 b) { return MSA_SHUF_B(a, b, 0, 16, 2, 18, 4, 20, 6, 22, 8, 24, 10, 26, 12, 28, 14, 30); }
MSA_FN v16i8 __msa_ilvod_b(v16i8 a, v16i8 b) { return MSA_SHUF_B(a, b, 1, 17, 3, 19, 5, 21, 7, 23, 9, 25, 11, 27, 13, 29, 15, 31); }
MSA_FN v16i8 __msa_pckev_b(v16i8 a, v16i8 b) { return MSA_SHUF_B(a, b, 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30); }
MSA_FN v16i8 __msa_pckod_b(v16i8 a, v16i8 b) { return MSA_SHUF_B(a, b, 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31); }
MSA_FN v8i16 __msa_ilvr_h(v8i16 a, v8i16 b) { return MSA_SHUF_H(a, b, 0, 8, 1, 9, 2, 10, 3, 11); }
MSA_FN v8i16 __msa_ilvl_h(v8i16 a, v8i16 b) { return MSA_SHUF_H(a, b, 4, 12, 5, 13, 6, 14, 7, 15); }
MSA_FN v8i16 __msa_ilvev_h(v8i16 a, v8i16 b) { return MSA_SHUF_H(a, b, 0, 8, 2, 10, 4, 12, 6, 14); }
MSA_FN v8i16 __msa_ilvod_h(v8i16 a, v8i16 b) { return MSA_SHUF_H(a, b, 1, 9, 3, 11, 5, 13, 7, 15); }
MSA_FN v8i16 __msa_pckev_h(v8i16 a, v8i16 b) { return MSA_SHUF_H(a, b, 0, 2, 4, 6, 8, 10, 12, 14); }
MSA_FN v8i16 __msa_pckod_h(v8i16 a, v8i16 b) { return MSA_SHUF_H(a, b, 1, 3, 5, 7, 9, 11, 13, 15); }
MSA_FN v4i32 __msa_ilvr_w(v4i32 a, v4i32 b) { return MSA_SHUF_W(a, b, 0, 4, 1, 5); }
MSA_FN v4i32 __msa_ilvl_w(v4i32 a, v4i32 b) { return MSA_SHUF_W(a, b, 2, 6, 3, 7); }
MSA_FN v4i32 __msa_ilvev_w(v4i32 a, v4i32 b) { return MSA_SHUF_W(a, b, 0, 4, 2, 6); }
MSA_FN v4i32 __msa_ilvod_w(v4i32 a, v4i32 b) { return MSA_SHUF_W(a, b, 1, 5, 3, 7); }
MSA_FN v4i32 __msa_pckev_w(v4i32 a, v4i32 b) { return MSA_SHUF_W(a, b, 0, 2, 4, 6); }
MSA_FN v2i64 __msa_ilvr_d(v2i64 a, v2i64 b) { return MSA_SHUF_D(a, b, 0, 2); }
MSA_FN v2i64 __msa_ilvl_d(v2i64 a, v2i64 b) { return MSA_SHUF_D(a, b, 1, 3); }
#define __msa_ilvev_d __msa_ilvr_d
#define __msa_ilvod_d __msa_ilvl_d
#define __msa_pckev_d __msa_ilvr_d
#define __msa_pckod_d __msa_ilvl_d

// Slide: drop the n low bytes of s and fill from the low bytes of d.
#define __msa_sldi_b(d, s, n)                                                              \
    MSA_SHUF_B(d, s, (n) + 0, (n) + 1, (n) + 2, (n) + 3, (n) + 4, (n) + 5, (n) + 6, (n) + 7, \
               (n) + 8, (n) + 9, (n) + 10, (n) + 11, (n) + 12, (n) + 13, (n) + 14, (n) + 15)

// Two-register table lookup. A lane whose index has bit 6 or 7 set is zero.
MSA_FN v16i8 __msa_vshf_b(v16i8 m, v16i8 s, v16i8 t)
{
    v128_t index = wasm_v128_and(MSA_V(m), wasm_i8x16_splat((int8_t)0xdf));
    return (v16i8)wasm_v128_or(wasm_i8x16_swizzle(MSA_V(t), index),
                               wasm_i8x16_swizzle(MSA_V(s), wasm_i8x16_sub(index, wasm_i8x16_splat(16))));
}
MSA_FN v8i16 __msa_vshf_h(v8i16 m, v8i16 s, v8i16 t)
{
    v8i16 zero = (v8i16)((m & 0xc0) != 0);
    v8i16 bytes = (m & 15) * 0x202 + 0x100;
    return (v8i16)__msa_vshf_b((v16i8)bytes, (v16i8)s, (v16i8)t) & ~zero;
}

// Count of leading one bits
MSA_FN v8i16 __msa_nloc_h(v8i16 a)
{
    v8i16 r;
    for (int i = 0; i < 8; i++)
        r[i] = (int16_t)__builtin_clz(((uint32_t)(uint16_t)~a[i] << 16) | 0x8000);
    return r;
}
MSA_FN v2i64 __msa_nloc_d(v2i64 a)
{
    v2i64 r;
    for (int i = 0; i < 2; i++)
        r[i] = a[i] == -1 ? 64 : __builtin_clzll(~(uint64_t)a[i]);
    return r;
}

// Unaligned scalar access, in place of x264's MIPS assembly. The stores end in
// a semicolon, as x264's do, because some callers leave it off.
#define MSA_LOAD(elem, load) \
    MSA_FN elem load(const void *p) { elem v; __builtin_memcpy(&v, p, sizeof(v)); return v; }
#define MSA_STORE(elem, store) \
    MSA_FN void store(elem v, void *p) { __builtin_memcpy(p, &v, sizeof(v)); }
MSA_LOAD(uint32_t, msa_lw)
MSA_LOAD(uint64_t, msa_ld)
MSA_STORE(uint16_t, msa_sh)
MSA_STORE(uint32_t, msa_sw)
MSA_STORE(uint64_t, msa_sd)
#define LW(p) msa_lw(p)
#define LD(p) msa_ld(p)
#define SH(v, p) msa_sh((uint16_t)(v), p);
#define SW(v, p) msa_sw((uint32_t)(v), p);
#define SD(v, p) msa_sd((uint64_t)(v), p);

#endif
