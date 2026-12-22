#include "Common/CommonTypes.h"
#include "Common/Data/Convert/ColorConv.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GPUState.h"

#include "Common/Math/SIMDHeaders.h"

// Candidates for hand-writing
// (found using our custom Very Sleepy).
// GPU::P:_f_N:_s8_C:_8888_T:_u16__(24b)_040001BE  (5%+ of God of War execution)
// GPU::P:_f_N:_s8_C:_8888_T:_u16_W:_f_(1x)__(28b)_040007BE (1%+ of God of War execution)

// Tekken 6:
// (found using the vertex counter that's active in _DEBUG)
// [04000111] P: s16 C: 565 T: u8  (10b) (736949)    // Also in Midnight Club

// Wipeout Pure:
// [0400013f] P: s16 N: s8 C: 8888 T: f  (24b) (1495430)

// Flatout:
// [04000122] P: s16 N: s8 T: u16  (14b) (3901754)
// [04000116] P: s16 C: 5551 T: u16  (12b) (2225841)

// Test drive:
// [05000100] P: s16  (6b) (2827872)
// [050011ff] P: f N: f C: 8888 T: f I: u16  (36b) (3812112)

// Burnout Dominator:
// [04000122] P: s16 N: s8 T: u16  (14b) (1710813)
// [04000116] P: s16 C: 5551 T: u16  (12b) (7688298)

// This is the first GoW one.
void VtxDec_Tu16_C8888_Pfloat(const u8 *srcp, u8 *dstp, int count, const UVScale *uvScaleOffset) {
	struct GOWVTX {
		union {
			struct {
				u16 u;
				u16 v;
			};
			u32 packed_uv;
		};
		u32 packed_normal;
		u32 col;
		float x;
		float y;
		float z;
	};
	// NOTE: This might be different for different vertex formats.
	struct OutVTX {
		float u;
		float v;
		u32 packed_normal;
		uint32_t col;
		float x;
		float y;
		float z;
	};
	const GOWVTX *src = (const GOWVTX *)srcp;
	OutVTX *dst = (OutVTX *)dstp;
	float uscale = uvScaleOffset->uScale * (1.0f / 32768.0f);
	float vscale = uvScaleOffset->vScale * (1.0f / 32768);
	float uoff = uvScaleOffset->uOff;
	float voff = uvScaleOffset->vOff;

	u32 alpha = 0xFFFFFFFF;

#if PPSSPP_ARCH(SSE2)
	__m128 uvOff = _mm_setr_ps(uoff, voff, uoff, voff);
	__m128 uvScale = _mm_setr_ps(uscale, vscale, uscale, vscale);
	__m128i alphaMask = _mm_set1_epi32(0xFFFFFFFF);
	for (int i = 0; i < count; i++) {
		__m128i uv = _mm_set1_epi32(src[i].packed_uv);
		__m128 fuv = _mm_cvtepi32_ps(_mm_unpacklo_epi16(uv, _mm_setzero_si128()));
		__m128 finalUV = _mm_add_ps(_mm_mul_ps(fuv, uvScale), uvOff);
		u32 normal = src[i].packed_normal;
		__m128i colpos = _mm_loadu_si128((const __m128i *)&src[i].col);
		_mm_store_sd((double *)&dst[i].u, _mm_castps_pd(finalUV));
		dst[i].packed_normal = normal;
		_mm_storeu_si128((__m128i *)&dst[i].col, colpos);
		alphaMask = _mm_and_si128(alphaMask, colpos);
	}
	alpha = _mm_cvtsi128_si32(alphaMask);

#elif PPSSPP_ARCH(ARM_NEON)
	float32x2_t uvScale = vmul_f32(vld1_f32(&uvScaleOffset->uScale), vdup_n_f32(1.0f / 32768.0f));
	float32x2_t uvOff = vld1_f32(&uvScaleOffset->uOff);
	uint32x4_t alphaMask = vdupq_n_u32(0xFFFFFFFF);
	for (int i = 0; i < count; i++) {
		uint16x4_t uv = vld1_u16(&src[i].u);  // TODO: We only need the first two lanes, maybe there's a better way?
		uint32x2_t fuv = vget_low_u32(vmovl_u16(uv));  // Only using the first two lanes
		float32x2_t finalUV = vadd_f32(vmul_f32(vcvt_f32_u32(fuv), uvScale), uvOff);
		u32 normal = src[i].packed_normal;
		uint32x4_t colpos = vld1q_u32((const u32 *)&src[i].col);
		alphaMask = vandq_u32(alphaMask, colpos);
		vst1_f32(&dst[i].u, finalUV);
		dst[i].packed_normal = normal;
		vst1q_u32(&dst[i].col, colpos);
	}
	alpha = vgetq_lane_u32(alphaMask, 0);
#else
	for (int i = 0; i < count; i++) {
		float u = src[i].u * uscale + uoff;
		float v = src[i].v * vscale + voff;
		uint32_t color = src[i].col;
		alpha &= color;
		float x = src[i].x;
		float y = src[i].y;
		float z = src[i].z;
		dst[i].col = color;
		dst[i].packed_normal = src[i].packed_normal;
		dst[i].u = u;
		dst[i].v = v;
		dst[i].x = x;
		dst[i].y = y;
		dst[i].z = z;
	}
#endif
	gstate_c.vertexFullAlpha = (alpha >> 24) == 0xFF;
}

void VtxDec_Tu8_C5551_Ps16(const u8 *srcp, u8 *dstp, int count, const UVScale *uvScaleOffset) {
	struct GTAVTX {
		union {
			struct {
				u8 u;
				u8 v;
			};
			u16 uv;
		};
		u16 col;
		s16 x;
		s16 y;
		s16 z;
	};
	// NOTE: This might be different for different vertex formats.
	struct OutVTX {
		float u;
		float v;
		uint32_t col;
		float x;
		float y;
		float z;
	};
	const GTAVTX *src = (const GTAVTX *)srcp;
	OutVTX *dst = (OutVTX *)dstp;
	float uscale = uvScaleOffset->uScale * (1.0f / 128.0f);
	float vscale = uvScaleOffset->vScale * (1.0f / 128.0f);
	float uoff = uvScaleOffset->uOff;
	float voff = uvScaleOffset->vOff;

	uint64_t alpha = 0xFFFFFFFFFFFFFFFFULL;

#if PPSSPP_ARCH(SSE2)
	__m128 uvOff = _mm_setr_ps(uoff, voff, uoff, voff);
	__m128 uvScale = _mm_setr_ps(uscale, vscale, uscale, vscale);
	__m128 posScale = _mm_set1_ps(1.0f / 32768.0f);
	__m128i rmask = _mm_set1_epi32(0x001F);
	__m128i gmask = _mm_set1_epi32(0x03E0);
	__m128i bmask = _mm_set1_epi32(0x7c00);
	__m128i amask = _mm_set1_epi32(0x8000);
	__m128i lowbits = _mm_set1_epi32(0x00070707);

	// Two vertices at a time, we can share some calculations.
	// It's OK to accidentally decode an extra vertex.
	for (int i = 0; i < count; i += 2) {
		__m128i pos0 = _mm_loadl_epi64((const __m128i *) & src[i].x);
		__m128i pos1 = _mm_loadl_epi64((const __m128i *) & src[i + 1].x);
		// Translate UV, combined. TODO: Can possibly shuffle UV and col together here
		uint32_t uv0 = (uint32_t)src[i].uv | ((uint32_t)src[i + 1].uv << 16);
		uint64_t col0 = (uint64_t)src[i].col | ((uint64_t)src[i + 1].col << 32);
		__m128i pos0_32 = _mm_srai_epi32(_mm_unpacklo_epi16(pos0, pos0), 16);
		__m128i pos1_32 = _mm_srai_epi32(_mm_unpacklo_epi16(pos1, pos1), 16);
		__m128 pos0_ext = _mm_mul_ps(_mm_cvtepi32_ps(pos0_32), posScale);
		__m128 pos1_ext = _mm_mul_ps(_mm_cvtepi32_ps(pos1_32), posScale);

		__m128i uv8 = _mm_set1_epi32(uv0);
		__m128i uv16 = _mm_unpacklo_epi8(uv8, uv8);
		__m128i uv32 = _mm_srli_epi32(_mm_unpacklo_epi16(uv16, uv16), 24);
		__m128d uvf = _mm_castps_pd(_mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(uv32), uvScale), uvOff));
		alpha &= col0;

		// Combined RGBA
		__m128i col = _mm_set1_epi64x(col0);
		__m128i r = _mm_slli_epi32(_mm_and_si128(col, rmask), 8 - 5);
		__m128i g = _mm_slli_epi32(_mm_and_si128(col, gmask), 16 - 10);
		__m128i b = _mm_slli_epi32(_mm_and_si128(col, bmask), 24 - 15);
		__m128i a = _mm_srai_epi32(_mm_slli_epi32(_mm_and_si128(col, amask), 16), 7);
		col = _mm_or_si128(_mm_or_si128(r, g), b);
		col = _mm_or_si128(col, _mm_and_si128(_mm_srli_epi32(col, 5), lowbits));
		col = _mm_or_si128(col, a);

		// TODO: Mix into fewer stores.
		_mm_storeu_ps(&dst[i].x, pos0_ext);
		_mm_storeu_ps(&dst[i + 1].x, pos1_ext);
		_mm_storel_pd((double *)&dst[i].u, uvf);
		_mm_storeh_pd((double *)&dst[i + 1].u, uvf);
		dst[i].col = _mm_cvtsi128_si32(col);
		dst[i + 1].col = _mm_cvtsi128_si32(_mm_shuffle_epi32(col, _MM_SHUFFLE(1, 1, 1, 1)));
	}

	alpha = alpha & (alpha >> 32);

#elif PPSSPP_ARCH(ARM_NEON)

	float32x4_t uvScaleOff = vld1q_f32(&uvScaleOffset->uScale);
	float32x4_t uvScale = vmulq_f32(vcombine_f32(vget_low_f32(uvScaleOff), vget_low_f32(uvScaleOff)), vdupq_n_f32(1.0f / 128.0f));
	float32x4_t uvOffset = vcombine_f32(vget_high_f32(uvScaleOff), vget_high_f32(uvScaleOff));
	float32x4_t posScale = vdupq_n_f32(1.0f / 32768.0f);
	uint32x2_t rmask = vdup_n_u32(0x001F);
	uint32x2_t gmask = vdup_n_u32(0x03E0);
	uint32x2_t bmask = vdup_n_u32(0x7c00);
	uint32x2_t amask = vdup_n_u32(0x8000);
	uint32x2_t lowbits = vdup_n_u32(0x00070707);

	// Two vertices at a time, we can share some calculations.
	// It's OK to accidentally decode an extra vertex.
	// Doing four vertices at a time might be even better, can share more of the pesky color format conversion.
	// (andr36oid: the step is a lambda so draws under four vertices keep the original loop, see below.)
	auto decodePair = [&](int i) {
		int16x4_t pos0 = vld1_s16(&src[i].x);
		int16x4_t pos1 = vld1_s16(&src[i + 1].x);
		// Translate UV, combined. TODO: Can possibly shuffle UV and col together here
		uint32_t uv0 = (uint32_t)src[i].uv | ((uint32_t)src[i + 1].uv << 16);
		uint64_t col0 = (uint64_t)src[i].col | ((uint64_t)src[i + 1].col << 32);
		int32x4_t pos0_32 = vmovl_s16(pos0);
		int32x4_t pos1_32 = vmovl_s16(pos1);
		float32x4_t pos0_ext = vmulq_f32(vcvtq_f32_s32(pos0_32), posScale);
		float32x4_t pos1_ext = vmulq_f32(vcvtq_f32_s32(pos1_32), posScale);

		uint64x1_t uv8_one = vdup_n_u64(uv0);
		uint8x8_t uv8 = vreinterpret_u8_u64(uv8_one);
		uint16x4_t uv16 = vget_low_u16(vmovl_u8(uv8));
		uint32x4_t uv32 = vmovl_u16(uv16);
		float32x4_t uvf = vaddq_f32(vmulq_f32(vcvtq_f32_u32(uv32), uvScale), uvOffset);

		alpha &= col0;

		// Combined RGBA
		uint32x2_t col = vreinterpret_u32_u64(vdup_n_u64(col0));
		uint32x2_t r = vshl_n_u32(vand_u32(col, rmask), 8 - 5);
		uint32x2_t g = vshl_n_u32(vand_u32(col, gmask), 16 - 10);
		uint32x2_t b = vshl_n_u32(vand_u32(col, bmask), 24 - 15);
		int32x2_t a_shifted = vshr_n_s32(vreinterpret_s32_u32(vshl_n_u32(vand_u32(col, amask), 16)), 7);
		uint32x2_t a = vreinterpret_u32_s32(a_shifted);
		col = vorr_u32(vorr_u32(r, g), b);
		// andr36oid: replicate the top 3 bits of each channel into its low bits (>> 5, as RGBA5551ToRGBA8888 and the
		// SSE2 path do). It was << 5, which left the low bits empty and leaked bits into the next channel.
		col = vorr_u32(col, vand_u32(vshr_n_u32(col, 5), lowbits));
		col = vorr_u32(col, a);

		// TODO: Mix into fewer stores.
		vst1q_f32(&dst[i].x, pos0_ext);
		vst1q_f32(&dst[i + 1].x, pos1_ext);
		vst1_f32(&dst[i].u, vget_low_f32(uvf));
		vst1_f32(&dst[i + 1].u, vget_high_f32(uvf));
		dst[i].col = vget_lane_u32(col, 0);
		dst[i + 1].col = vget_lane_u32(col, 1);
	};

#if PPSSPP_ARCH(ARM64)
	// andr36oid: four vertices per step (40 source bytes, 96 output bytes), same results bit for bit as the two-vertex
	// loop below, which still does the last 1 to 3 vertices (and with them its extra vertex for an odd count).
	// - Three loads read exactly the 40 bytes (the third overlaps the second), TBL sorts them into uv bytes,
	//   y/z pairs and x + colour, so no general-purpose register round trips.
	// - Positions: SCVTF with 15 fraction bits is the same as int->float then * (1/32768): both are exact for s16.
	// - UV: the same ucvtf, fmul, fadd per lane as below.
	// - Colour: per byte, (c5 << 3) + ((c5 << 3) >> 5), which equals the 32-bit formula below (the RGBA5551 fix);
	//   alpha byte 0xF8 + 7 = 0xFF.
	// - Stores: ST3 of 64-bit elements writes [u v] [col x] [y z] for two vertices.
	if (count >= 4) {
		int i = 0;
		// table indices into {bytes 0..15, 16..31, 24..39}: source byte b is index b below 32, b + 8 from 32 on
		static const uint8_t tblUV[8] = { 0, 1, 10, 11, 20, 21, 30, 31 };
		static const uint8_t tblYZ[16] = { 6, 7, 8, 9, 16, 17, 18, 19, 26, 27, 28, 29, 44, 45, 46, 47 };
		static const uint8_t tblXC[16] = { 4, 5, 14, 15, 24, 25, 42, 43, 2, 3, 12, 13, 22, 23, 40, 41 };
		static const int16_t shA[8] = { 3, -7, 3, -7, 3, -7, 3, -7 };
		static const int16_t shB[8] = { 6, -15, 6, -15, 6, -15, 6, -15 };
		const uint8x8_t idxUV = vld1_u8(tblUV);
		const uint8x16_t idxYZ = vld1q_u8(tblYZ);
		const uint8x16_t idxXC = vld1q_u8(tblXC);
		const int16x8_t shiftA = vld1q_s16(shA);
		const int16x8_t shiftB = vld1q_s16(shB);
		const uint16x8_t lowByte = vdupq_n_u16(0x00FF);
		const uint8x16_t topBits = vdupq_n_u8(0xF8);
		uint16x8_t alpha8 = vdupq_n_u16(0xFFFF);
		const u8 *s = srcp;
		float *d = (float *)dstp;
		for (; count - i >= 4; i += 4, s += 40, d += 24) {
			uint8x16x3_t in;
			in.val[0] = vld1q_u8(s);
			in.val[1] = vld1q_u8(s + 16);
			in.val[2] = vld1q_u8(s + 24);
			uint8x8_t uv8 = vqtbl3_u8(in, idxUV);
			int16x8_t yz16 = vreinterpretq_s16_u8(vqtbl3q_u8(in, idxYZ));
			uint16x8_t xc16 = vreinterpretq_u16_u8(vqtbl3q_u8(in, idxXC));

			uint16x8_t uv16 = vmovl_u8(uv8);
			float32x4_t uv01 = vaddq_f32(vmulq_f32(vcvtq_f32_u32(vmovl_u16(vget_low_u16(uv16))), uvScale), uvOffset);
			float32x4_t uv23 = vaddq_f32(vmulq_f32(vcvtq_f32_u32(vmovl_high_u16(uv16)), uvScale), uvOffset);
			float32x4_t yz01 = vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(yz16)), 15);
			float32x4_t yz23 = vcvtq_n_f32_s32(vmovl_high_s16(yz16), 15);
			float32x4_t x = vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(vreinterpretq_s16_u16(xc16))), 15);

			alpha8 = vandq_u16(alpha8, xc16);
			// [c0 c0 c1 c1 c2 c2 c3 c3]: the low half of each 32-bit lane makes bytes R, G, the high half B, A
			int16x8_t cc = vreinterpretq_s16_u16(vzip2q_u16(xc16, xc16));
			uint16x8_t a = vreinterpretq_u16_s16(vshlq_s16(cc, shiftA));  // c << 3 | c >> 7 (byte 0 of each half)
			uint16x8_t b = vreinterpretq_u16_s16(vshlq_s16(cc, shiftB));  // c << 6 | c >> 15 (byte 1 of each half)
			uint8x16_t t = vandq_u8(vreinterpretq_u8_u16(vbslq_u16(lowByte, a, b)), topBits);
			uint32x4_t col = vreinterpretq_u32_u8(vsraq_n_u8(t, t, 5));

			uint64x2x3_t o01, o23;
			o01.val[0] = vreinterpretq_u64_f32(uv01);
			o01.val[1] = vreinterpretq_u64_u32(vzip1q_u32(col, vreinterpretq_u32_f32(x)));
			o01.val[2] = vreinterpretq_u64_f32(yz01);
			o23.val[0] = vreinterpretq_u64_f32(uv23);
			o23.val[1] = vreinterpretq_u64_u32(vzip2q_u32(col, vreinterpretq_u32_f32(x)));
			o23.val[2] = vreinterpretq_u64_f32(yz23);
			vst3q_u64((uint64_t *)d, o01);
			vst3q_u64((uint64_t *)(d + 12), o23);
		}
		if (i == count) {
			// The two-vertex loop's last 16-byte position store reaches into the u of the vertex after the end,
			// with the vertex after the end's uv read as s16. Write the same.
			dst[i].u = (float)(int16_t)src[i].uv * (1.0f / 32768.0f);
		}
		// Only bit 15 of the AND of all colours counts in the end (alpha & alpha >> 32, then bit 15): fold the four
		// colour lanes (4..7) and clear bit 15 of alpha when any colour had it clear.
		uint64_t a64 = vgetq_lane_u64(vreinterpretq_u64_u16(alpha8), 1);
		a64 &= a64 >> 32;
		a64 &= a64 >> 16;
		alpha &= ~(uint64_t)(~a64 & 0x8000);
		for (; i < count; i += 2)
			decodePair(i);
	} else
#endif
	{
		for (int i = 0; i < count; i += 2)
			decodePair(i);
	}

	alpha = alpha & (alpha >> 32);

#else

	for (int i = 0; i < count; i++) {
		float u = src[i].u * uscale + uoff;
		float v = src[i].v * vscale + voff;
		alpha &= src[i].col;
		uint32_t color = RGBA5551ToRGBA8888(src[i].col);
		float x = src[i].x * (1.0f / 32768.0f);
		float y = src[i].y * (1.0f / 32768.0f);
		float z = src[i].z * (1.0f / 32768.0f);
		dst[i].col = color;
		dst[i].u = u;
		dst[i].v = v;
		dst[i].x = x;
		dst[i].y = y;
		dst[i].z = z;
	}

#endif

	gstate_c.vertexFullAlpha = (alpha >> 15) & 1;
}

#if PPSSPP_ARCH(ARM64) && PPSSPP_ARCH(ARM_NEON)

// andr36oid: static-geometry formats of WipEout Pure, four vertices per step. Every output byte, including the four
// bytes the 16-byte position store writes past the last vertex, and the alpha flag are the same as what the
// vertex decoder JIT (VertexDecoderArm64.cpp) writes for these formats:
// - prescaled UV is a fused multiply-add, like the JIT's FMLA
// - s16 positions and u8/u16 UV are fixed-point converts (exact), like the JIT's SCVTF/UCVTF with fraction bits
// - vertexFullAlpha is only ever cleared here, never set
enum class HWTex { FLOAT, U8, U16 };

template <HWTex tex, bool prescale>
static inline float32x2_t HWDecodeUV(const u8 *src, float32x2_t scale, float32x2_t offset) {
	float32x2_t uv;
	if constexpr (tex == HWTex::FLOAT) {
		uv = vld1_f32((const float *)src);
	} else if constexpr (tex == HWTex::U8) {
		uint8x8_t uv8 = vreinterpret_u8_u16(vld1_dup_u16((const uint16_t *)src));
		uv = vcvt_n_f32_u32(vget_low_u32(vmovl_u16(vget_low_u16(vmovl_u8(uv8)))), 7);
	} else {
		uint16x4_t uv16 = vreinterpret_u16_u32(vld1_dup_u32((const uint32_t *)src));
		uv = vcvt_n_f32_u32(vget_low_u32(vmovl_u16(uv16)), 15);
	}
	return prescale ? vfma_f32(offset, uv, scale) : uv;
}

static inline float32x4_t HWDecodePosS16(const u8 *src) {
	return vcvtq_n_f32_s32(vmovl_s16(vld1_s16((const int16_t *)src)), 15);
}

// [uv][8888 color][s8 normal][s16 position] -> [f32 uv][color][normal 0][f32 position], 28 bytes out.
template <HWTex tex, bool prescale>
static void VtxDec_T_C8888_Ns8_Ps16(const u8 *src, u8 *dst, int count, const UVScale *uvScaleOffset) {
	constexpr int colOff = tex == HWTex::FLOAT ? 8 : 4;
	constexpr int srcStride = colOff + 16;
	constexpr int dstStride = 28;
	const float32x2_t scale = vld1_f32(&uvScaleOffset->uScale);
	const float32x2_t offset = vld1_f32(&uvScaleOffset->uOff);
	const uint32x2_t normalMask = vcreate_u32(0x00FFFFFFFFFFFFFFULL);  // the normal's fourth byte is written as zero
	uint32x2_t alpha = vdup_n_u32(0xFFFFFFFF);
	auto one = [&](const u8 *s, u8 *d) {
		float32x2_t uv = HWDecodeUV<tex, prescale>(s, scale, offset);
		uint32x2_t cn = vld1_u32((const uint32_t *)(s + colOff));
		float32x4_t pos = HWDecodePosS16(s + colOff + 8);
		alpha = vand_u32(alpha, cn);
		vst1q_f32((float *)d, vcombine_f32(uv, vreinterpret_f32_u32(vand_u32(cn, normalMask))));
		vst1q_f32((float *)(d + 16), pos);
	};
	for (; count >= 4; count -= 4, src += 4 * srcStride, dst += 4 * dstStride) {
		__builtin_prefetch(src + 192);
		__builtin_prefetch(src + 256);
		float32x2_t uv0 = HWDecodeUV<tex, prescale>(src, scale, offset);
		float32x2_t uv1 = HWDecodeUV<tex, prescale>(src + srcStride, scale, offset);
		float32x2_t uv2 = HWDecodeUV<tex, prescale>(src + srcStride * 2, scale, offset);
		float32x2_t uv3 = HWDecodeUV<tex, prescale>(src + srcStride * 3, scale, offset);
		float32x4_t pos0 = HWDecodePosS16(src + colOff + 8);
		float32x4_t pos1 = HWDecodePosS16(src + srcStride + colOff + 8);
		float32x4_t pos2 = HWDecodePosS16(src + srcStride * 2 + colOff + 8);
		float32x4_t pos3 = HWDecodePosS16(src + srcStride * 3 + colOff + 8);
		uint32x2_t cn0 = vld1_u32((const uint32_t *)(src + colOff));
		uint32x2_t cn1 = vld1_u32((const uint32_t *)(src + srcStride + colOff));
		uint32x2_t cn2 = vld1_u32((const uint32_t *)(src + srcStride * 2 + colOff));
		uint32x2_t cn3 = vld1_u32((const uint32_t *)(src + srcStride * 3 + colOff));
		alpha = vand_u32(vand_u32(alpha, vand_u32(cn0, cn1)), vand_u32(cn2, cn3));
		vst1_f32((float *)dst, uv0);
		vst1_u32((uint32_t *)(dst + 8), vand_u32(cn0, normalMask));
		vst1q_f32((float *)(dst + 16), pos0);
		vst1_f32((float *)(dst + dstStride), uv1);
		vst1_u32((uint32_t *)(dst + dstStride + 8), vand_u32(cn1, normalMask));
		vst1q_f32((float *)(dst + dstStride + 16), pos1);
		vst1_f32((float *)(dst + dstStride * 2), uv2);
		vst1_u32((uint32_t *)(dst + dstStride * 2 + 8), vand_u32(cn2, normalMask));
		vst1q_f32((float *)(dst + dstStride * 2 + 16), pos2);
		vst1_f32((float *)(dst + dstStride * 3), uv3);
		vst1_u32((uint32_t *)(dst + dstStride * 3 + 8), vand_u32(cn3, normalMask));
		vst1q_f32((float *)(dst + dstStride * 3 + 16), pos3);
	}
	for (; count > 0; count--, src += srcStride, dst += dstStride)
		one(src, dst);
	if ((vget_lane_u32(alpha, 0) >> 24) != 0xFF)
		gstate_c.vertexFullAlpha = false;
}

// [uv][s8 normal][s16 position] -> [f32 uv][normal 0][f32 position], 24 bytes out.
template <HWTex tex, bool prescale>
static void VtxDec_T_Ns8_Ps16(const u8 *src, u8 *dst, int count, const UVScale *uvScaleOffset) {
	constexpr int nrmOff = tex == HWTex::FLOAT ? 8 : 2;
	constexpr int srcStride = nrmOff + 10 + (tex == HWTex::FLOAT ? 2 : 0);
	constexpr int dstStride = 24;
	const float32x2_t scale = vld1_f32(&uvScaleOffset->uScale);
	const float32x2_t offset = vld1_f32(&uvScaleOffset->uOff);
	for (; count >= 2; count -= 2, src += 2 * srcStride, dst += 2 * dstStride) {
		__builtin_prefetch(src + 192);
		float32x2_t uv0 = HWDecodeUV<tex, prescale>(src, scale, offset);
		float32x2_t uv1 = HWDecodeUV<tex, prescale>(src + srcStride, scale, offset);
		float32x4_t pos0 = HWDecodePosS16(src + nrmOff + 4);
		float32x4_t pos1 = HWDecodePosS16(src + srcStride + nrmOff + 4);
		uint32_t n0, n1;
		memcpy(&n0, src + nrmOff, 4);
		memcpy(&n1, src + srcStride + nrmOff, 4);
		n0 &= 0x00FFFFFF;
		n1 &= 0x00FFFFFF;
		vst1_f32((float *)dst, uv0);
		memcpy(dst + 8, &n0, 4);
		vst1q_f32((float *)(dst + 12), pos0);
		vst1_f32((float *)(dst + dstStride), uv1);
		memcpy(dst + dstStride + 8, &n1, 4);
		vst1q_f32((float *)(dst + dstStride + 12), pos1);
	}
	if (count) {
		uint32_t n;
		memcpy(&n, src + nrmOff, 4);
		n &= 0x00FFFFFF;
		float32x2_t uv = HWDecodeUV<tex, prescale>(src, scale, offset);
		float32x4_t pos = HWDecodePosS16(src + nrmOff + 4);
		vst1_f32((float *)dst, uv);
		memcpy(dst + 8, &n, 4);
		vst1q_f32((float *)(dst + 12), pos);
	}
}

// [u16 uv][8888 color][f32 normal][f32 position], 32 -> 36 bytes. All but the UV is copied.
template <bool prescale>
static void VtxDec_Tu16_C8888_Nfloat_Pfloat(const u8 *src, u8 *dst, int count, const UVScale *uvScaleOffset) {
	const float32x2_t scale = vld1_f32(&uvScaleOffset->uScale);
	const float32x2_t offset = vld1_f32(&uvScaleOffset->uOff);
	uint32x4_t alpha = vdupq_n_u32(0xFFFFFFFF);
	for (; count > 0; count--, src += 32, dst += 36) {
		float32x2_t uv = HWDecodeUV<HWTex::U16, prescale>(src, scale, offset);
		uint32x4_t a = vld1q_u32((const uint32_t *)(src + 4));
		uint32x4_t b = vld1q_u32((const uint32_t *)(src + 16));
		alpha = vandq_u32(alpha, a);
		vst1_f32((float *)dst, uv);
		vst1q_u32((uint32_t *)(dst + 8), a);
		vst1q_u32((uint32_t *)(dst + 20), b);
	}
	if ((vgetq_lane_u32(alpha, 0) >> 24) != 0xFF)
		gstate_c.vertexFullAlpha = false;
}

// Through mode: [u16 uv][8888 color][s16 x, s16 y, u16 z][pad], 16 -> 24 bytes, tracking the UV bounds.
static void VtxDec_Through_Tu16_C8888_Ps16(const u8 *src, u8 *dst, int count, const UVScale *uvScaleOffset) {
	uint16x4_t minUV = vreinterpret_u16_u32(vdup_n_u32(gstate_c.vertBounds.minU | (gstate_c.vertBounds.minV << 16)));
	uint16x4_t maxUV = vreinterpret_u16_u32(vdup_n_u32(gstate_c.vertBounds.maxU | (gstate_c.vertBounds.maxV << 16)));
	uint32x4_t alpha = vdupq_n_u32(0xFFFFFFFF);
	const uint32x4_t zLane = { 0, 0, 0xFFFFFFFF, 0 };
	for (; count > 0; count--, src += 16, dst += 24) {
		uint32x4_t v = vld1q_u32((const uint32_t *)src);  // [uv][color][x y][z pad]
		uint16x4_t uv16 = vreinterpret_u16_u32(vdup_laneq_u32(v, 0));
		uint32x2_t col = vdup_laneq_u32(v, 1);
		uint16x4_t xyz = vreinterpret_u16_u32(vget_high_u32(v));
		minUV = vmin_u16(minUV, uv16);
		maxUV = vmax_u16(maxUV, uv16);
		alpha = vandq_u32(alpha, v);
		// x and y are signed, z is unsigned.
		uint32x4_t pos = vbslq_u32(zLane, vmovl_u16(xyz), vreinterpretq_u32_s32(vmovl_s16(vreinterpret_s16_u16(xyz))));
		float32x4_t fpos = vcvtq_f32_s32(vreinterpretq_s32_u32(pos));
		vst1_f32((float *)dst, vcvt_f32_u32(vget_low_u32(vmovl_u16(uv16))));
		vst1_lane_u32((uint32_t *)(dst + 8), col, 0);
		vst1_f32((float *)(dst + 12), vget_low_f32(fpos));
		vst1q_lane_f32((float *)(dst + 20), fpos, 2);
	}
	gstate_c.vertBounds.minU = vget_lane_u16(minUV, 0);
	gstate_c.vertBounds.minV = vget_lane_u16(minUV, 1);
	gstate_c.vertBounds.maxU = vget_lane_u16(maxUV, 0);
	gstate_c.vertBounds.maxV = vget_lane_u16(maxUV, 1);
	if ((vgetq_lane_u32(alpha, 1) >> 24) != 0xFF)
		gstate_c.vertexFullAlpha = false;
}

JittedVertexDecoder GetHandwrittenDecoderArm64(u32 fmt, bool normalsS8, bool doubleTexCoords) {
	const int uvGenMode = (fmt >> 24) & 3;
	const bool prescale = uvGenMode == GE_TEXMAP_TEXTURE_COORDS || uvGenMode == GE_TEXMAP_UNKNOWN;
	// Without weights the skinning flag has no effect, and the index format never matters to the decoder.
	switch (fmt & ~(0x07000000 | GE_VTYPE_IDX_MASK)) {
	case GE_VTYPE_TC_FLOAT | GE_VTYPE_COL_8888 | GE_VTYPE_NRM_8BIT | GE_VTYPE_POS_16BIT:
		if (!normalsS8)
			return nullptr;
		return prescale ? &VtxDec_T_C8888_Ns8_Ps16<HWTex::FLOAT, true> : &VtxDec_T_C8888_Ns8_Ps16<HWTex::FLOAT, false>;
	case GE_VTYPE_TC_8BIT | GE_VTYPE_COL_8888 | GE_VTYPE_NRM_8BIT | GE_VTYPE_POS_16BIT:
		if (!normalsS8)
			return nullptr;
		return prescale ? &VtxDec_T_C8888_Ns8_Ps16<HWTex::U8, true> : &VtxDec_T_C8888_Ns8_Ps16<HWTex::U8, false>;
	case GE_VTYPE_TC_FLOAT | GE_VTYPE_NRM_8BIT | GE_VTYPE_POS_16BIT:
		if (!normalsS8)
			return nullptr;
		return prescale ? &VtxDec_T_Ns8_Ps16<HWTex::FLOAT, true> : &VtxDec_T_Ns8_Ps16<HWTex::FLOAT, false>;
	case GE_VTYPE_TC_8BIT | GE_VTYPE_NRM_8BIT | GE_VTYPE_POS_16BIT:
		if (!normalsS8)
			return nullptr;
		return prescale ? &VtxDec_T_Ns8_Ps16<HWTex::U8, true> : &VtxDec_T_Ns8_Ps16<HWTex::U8, false>;
	case GE_VTYPE_TC_16BIT | GE_VTYPE_COL_8888 | GE_VTYPE_NRM_FLOAT | GE_VTYPE_POS_FLOAT:
		if (doubleTexCoords)
			return nullptr;
		return prescale ? &VtxDec_Tu16_C8888_Nfloat_Pfloat<true> : &VtxDec_Tu16_C8888_Nfloat_Pfloat<false>;
	case GE_VTYPE_THROUGH | GE_VTYPE_TC_16BIT | GE_VTYPE_COL_8888 | GE_VTYPE_POS_16BIT:
		return doubleTexCoords ? nullptr : &VtxDec_Through_Tu16_C8888_Ps16;
	default:
		return nullptr;
	}
}

#endif
