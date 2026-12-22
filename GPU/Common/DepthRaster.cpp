#include "ppsspp_config.h"

#include <algorithm>
#include <cstring>
#include <cstdint>
#if PPSSPP_PLATFORM(ANDROID)
#include <sched.h>
#endif

#include "Common/Math/CrossSIMD.h"
#include "Common/MemoryUtil.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/TimeUtil.h"
#include "Core/MemMap.h"
#include "GPU/GPU.h"
#include "GPU/Common/DepthRaster.h"
#include "GPU/Common/IndexGenerator.h"
#include "GPU/Math3D.h"
#include "Common/Math/math_util.h"
#include "GPU/Common/VertexDecoderCommon.h"

DepthScissor DepthScissor::Tile(int tile, int numTiles) const {
	if (numTiles == 1) {
		return *this;
	}
	// First tiling algorithm: Split into vertical slices.
	int w = x2 - x1;
	int tileW = (w / numTiles) & ~3;  // Round to four pixels.

	// TODO: Should round x1 to four pixels as well! except the first one

	DepthScissor scissor;
	scissor.x1 = x1 + tileW * tile;
	scissor.x2 = (tile == numTiles - 1) ? x2 : (x1 + tileW * (tile + 1));
	scissor.y1 = y1;
	scissor.y2 = y2;
	return scissor;
}

// x1/x2 etc are the scissor rect.
static void DepthRasterRect(uint16_t *dest, int stride, const DepthScissor scissor, int v1x, int v1y, int v2x, int v2y, short depthValue, ZCompareMode compareMode) {
	// Swap coordinates if needed, we don't back-face-cull rects.
	// We also ignore the UV rotation here.
	if (v1x > v2x) {
		std::swap(v1x, v2x);
	}
	if (v1y > v2y) {
		std::swap(v1y, v2y);
	}

	if (v1x < scissor.x1) {
		v1x = scissor.x1;
	}
	if (v2x > scissor.x2) {
		v2x = scissor.x2 + 1;  // PSP scissors are inclusive
	}
	if (v1x >= v2x) {
		return;
	}

	if (v1y < scissor.y1) {
		v1y = scissor.y1;
	}
	if (v2y > scissor.y2) {
		v2y = scissor.y2 + 1;
	}
	if (v1y >= v2y) {
		return;
	}

	Vec8U16 valueX8 = Vec8U16::Splat(depthValue);
	for (int y = v1y; y < v2y; y++) {
		uint16_t *ptr = (uint16_t *)(dest + stride * y + v1x);
		int w = v2x - v1x;
		switch (compareMode) {
		case ZCompareMode::Always:
			if (depthValue == 0) {
				memset(ptr, 0, w * 2);
			} else {
				while (w >= 8) {
					valueX8.Store(ptr);
					ptr += 8;
					w -= 8;
				}
				// Non-simd trailer.
				while (w > 0) {
					*ptr++ = depthValue;
					w--;
				}
			}
			break;
		default:
			// TODO
			break;
		}
	}
}

alignas(16) static const int zero123[4] = {0, 1, 2, 3};

// One bits for the pixels of four that are left of the span, by the pixel it starts at.
alignas(16) static const uint16_t maskLeft[4][4] = {
	{ 0, 0, 0, 0 }, { 0xFFFF, 0, 0, 0 }, { 0xFFFF, 0xFFFF, 0, 0 }, { 0xFFFF, 0xFFFF, 0xFFFF, 0 },
};
// The same for the pixels right of the span, by the last pixel in it.
alignas(16) static const uint16_t maskRight[4][4] = {
	{ 0, 0xFFFF, 0xFFFF, 0xFFFF }, { 0, 0, 0xFFFF, 0xFFFF }, { 0, 0, 0, 0xFFFF }, { 0, 0, 0, 0 },
};

// Solves w + a * x >= 0 for x, row by row and exactly. For a > 0, x >= -Q() (the left side of a triangle), for a < 0,
// x <= Q() (the right side). Moving to the next row takes a few additions.
struct EdgeWalker {
	int q;
	int r;
	int dq;
	int dr;
	int d;

	void Init(int a, int w, int dw) {
		d = a < 0 ? -a : a;
		FloorDiv(w, &q, &r);
		FloorDiv(dw, &dq, &dr);
	}
	void NextRow() {
		q += dq;
		r += dr;
		const bool carry = r >= d;
		q += carry;
		r -= carry ? d : 0;
	}
	int Q() const { return q; }

private:
	void FloorDiv(int n, int *quot, int *rem) const {
		int quotient = n / d;
		int remainder = n - quotient * d;
		if (remainder < 0) {
			quotient--;
			remainder += d;
		}
		*quot = quotient;
		*rem = remainder;
	}
};

enum class TriangleStat {
	OK,
	NoPixels,
	SmallOrBackface,
};

constexpr int MIN_TWICE_TRI_AREA = 10;

template<ZCompareMode compareMode, bool lowQ>
static inline void DepthRasterFourPixels(uint16_t *ptr, int stride, Vec4F32 z, Vec4U16 maskInv) {
	// maskInv has 0xFFFF where we should preserve the contents of the depth buffer.
	Vec4U16 bufferValues = Vec4U16::Load(ptr);
	Vec4U16 shortZ = Vec4U16::FromVec4F32(z);

	// This switch is on a templated constant, so should collapse away.
	Vec4U16 writeVal;
	switch (compareMode) {
	case ZCompareMode::Greater:
		// To implement the greater/greater-than comparison, we can combine mask and max.
		// Unfortunately there's no unsigned max on SSE2, it's synthesized by xoring 0x8000 on input and output.
		// We use AndNot to zero out Z results, before doing Max with the buffer.
		writeVal = shortZ.AndNot(maskInv).Max(bufferValues);
		break;
	case ZCompareMode::Less:
		// This time, we OR the mask and use .Min.
		writeVal = (shortZ | maskInv).Min(bufferValues);
		break;
	case ZCompareMode::Always:  // UNTESTED
		// This could be replaced with a vblend operation.
		writeVal = ((bufferValues & maskInv) | shortZ.AndNot(maskInv));
		break;
	}
	writeVal.Store(ptr);
	if (lowQ) {
		writeVal.Store(ptr + stride);
	}
}

// A mix of ideas from Intel's sample and ryg's rasterizer blog series.
template<ZCompareMode compareMode, bool lowQ>
static void DepthRaster4Triangles(int stats[3], uint16_t *depthBuf, int stride, DepthScissor scissor, const int *tx, const int *ty, const float *tz) {
	// Triangle setup. This is done using SIMD, four triangles at a time.
	// 16x16->32 multiplications are doable on SSE2, which should be all we need.

	// We use 4x1 SIMD tiles for simplicity. 2x2 would be ideal but stores/loads get annoying.

	// NOTE: Triangles are stored in groups of 4.
	Vec4S32 x0 = Vec4S32::LoadAligned(tx);
	Vec4S32 y0 = Vec4S32::LoadAligned(ty);
	Vec4S32 x1 = Vec4S32::LoadAligned(tx + 4);
	Vec4S32 y1 = Vec4S32::LoadAligned(ty + 4);
	Vec4S32 x2 = Vec4S32::LoadAligned(tx + 8);
	Vec4S32 y2 = Vec4S32::LoadAligned(ty + 8);

	if (lowQ) {
		y0 &= Vec4S32::Splat(~1);
		y1 &= Vec4S32::Splat(~1);
		y2 &= Vec4S32::Splat(~1);
	}

	// FixupAfterMinMax is just 16->32 sign extension, in case the current platform (like SSE2) just has 16-bit min/max operations.
	Vec4S32 minX = x0.Min16(x1).Min16(x2).Max16(Vec4S32::Splat(scissor.x1)).FixupAfterMinMax();
	Vec4S32 maxX = x0.Max16(x1).Max16(x2).Min16(Vec4S32::Splat(scissor.x2)).FixupAfterMinMax();
	Vec4S32 minY = y0.Min16(y1).Min16(y2).Max16(Vec4S32::Splat(scissor.y1)).FixupAfterMinMax();
	Vec4S32 maxY = y0.Max16(y1).Max16(y2).Min16(Vec4S32::Splat(scissor.y2)).FixupAfterMinMax();

	Vec4S32 triArea = (x1 - x0).Mul16(y2 - y0) - (x2 - x0).Mul16(y1 - y0);

	// Edge setup
	Vec4S32 A12 = y1 - y2;
	Vec4S32 B12 = x2 - x1;
	Vec4S32 C12 = x1.Mul16(y2) - y1.Mul16(x2);

	Vec4S32 A20 = y2 - y0;
	Vec4S32 B20 = x0 - x2;
	Vec4S32 C20 = x2.Mul16(y0) - y2.Mul16(x0);

	Vec4S32 A01 = y0 - y1;
	Vec4S32 B01 = x1 - x0;
	Vec4S32 C01 = x0.Mul16(y1) - y0.Mul16(x1);

	constexpr int stepXSize = 4;
	constexpr int stepYSize = lowQ ? 2 : 1;

	constexpr int stepXShift = 2;
	constexpr int stepYShift = lowQ ? 1 : 0;

	// Step deltas
	Vec4S32 stepX20 = A20.Shl<stepXShift>();
	Vec4S32 stepY20 = B20.Shl<stepYShift>();
	Vec4S32 stepX01 = A01.Shl<stepXShift>();
	Vec4S32 stepY01 = B01.Shl<stepYShift>();

	// Prepare to interpolate Z
	Vec4F32 oneOverTriArea = Vec4F32FromS32(triArea).Recip();
	Vec4F32 zbase = Vec4F32::LoadAligned(tz);
	Vec4F32 z_20 = (Vec4F32::LoadAligned(tz + 4) - zbase) * oneOverTriArea;
	Vec4F32 z_01 = (Vec4F32::LoadAligned(tz + 8) - zbase) * oneOverTriArea;
	Vec4F32 zdx = z_20 * Vec4F32FromS32(stepX20) + z_01 * Vec4F32FromS32(stepX01);
	Vec4F32 zdy = z_20 * Vec4F32FromS32(stepY20) + z_01 * Vec4F32FromS32(stepY01);

	// Reading memory is cheaper than moving single lanes between register files.
	struct alignas(16) {
		int minX[4], maxX[4], minY[4], maxY[4], triArea[4];
		int A12[4], B12[4], C12[4], A20[4], B20[4], C20[4], A01[4], B01[4], C01[4];
		float zbase[4], z_20[4], z_01[4], zdx[4], zdy[4];
	} s;
	minX.StoreAligned(s.minX);
	maxX.StoreAligned(s.maxX);
	minY.StoreAligned(s.minY);
	maxY.StoreAligned(s.maxY);
	triArea.StoreAligned(s.triArea);
	A12.StoreAligned(s.A12);
	B12.StoreAligned(s.B12);
	C12.StoreAligned(s.C12);
	A20.StoreAligned(s.A20);
	B20.StoreAligned(s.B20);
	C20.StoreAligned(s.C20);
	A01.StoreAligned(s.A01);
	B01.StoreAligned(s.B01);
	C01.StoreAligned(s.C01);
	zbase.StoreAligned(s.zbase);
	z_20.StoreAligned(s.z_20);
	z_01.StoreAligned(s.z_01);
	zdx.StoreAligned(s.zdx);
	zdy.StoreAligned(s.zdy);

	// Shared setup is done, now loop per-triangle in the group of four.
	for (int t = 0; t < 4; t++) {
		// Check for bad triangle.
		if (s.maxX[t] <= s.minX[t] || s.maxY[t] <= s.minY[t]) {
			// No pixels, or outside screen.
			// Most of these are now gone in the initial pass, but not all since we cull
			// in 4-groups there.
			stats[(int)TriangleStat::NoPixels]++;
			continue;
		}

		if (s.triArea[t] < MIN_TWICE_TRI_AREA) {
			stats[(int)TriangleStat::SmallOrBackface]++;  // Or zero area.
			continue;
		}

		const int minXT = s.minX[t] & ~3;
		const int maxXT = s.maxX[t] & ~3;
		const int minYT = s.minY[t];
		const int maxYT = s.maxY[t];

		const int a12 = s.A12[t], a20 = s.A20[t], a01 = s.A01[t];
		const int b12 = s.B12[t], b20 = s.B20[t], b01 = s.B01[t];
		_dbg_assert_(a12 < 32767 && a12 > -32767);
		_dbg_assert_(a20 < 32767 && a20 > -32767);
		_dbg_assert_(a01 < 32767 && a01 > -32767);

		// The edge functions at the start of the first row.
		const int w0 = a12 * minXT + b12 * minYT + s.C12[t];
		const int w1 = a20 * minXT + b20 * minYT + s.C20[t];
		const int w2 = a01 * minXT + b01 * minYT + s.C01[t];

		const Vec4S32 fourX = Vec4S32::LoadAligned(zero123);
		const Vec4S32 w1_row = Vec4S32::Splat(a20).Mul16(fourX) + Vec4S32::Splat(w1);
		const Vec4S32 w2_row = Vec4S32::Splat(a01).Mul16(fourX) + Vec4S32::Splat(w2);
		Vec4F32 zrow = Vec4F32::Splat(s.zbase[t]) + Vec4F32FromS32(w1_row) * s.z_20[t] + Vec4F32FromS32(w2_row) * s.z_01[t];
		const Vec4F32 zdeltaX = Vec4F32::Splat(s.zdx[t]);
		const Vec4F32 zdeltaY = Vec4F32::Splat(s.zdy[t]);

		// The pixels of a row that are on or inside all edges are the ones between the left and the right edges. There
		// are one or two of each. A horizontal edge has all rows of the bounding box on its inner side.
		EdgeWalker left[2], right[2];
		int numLeft = 0, numRight = 0;
		auto addEdge = [&](int a, int w, int dw) {
			if (a > 0) {
				left[numLeft++].Init(a, w, dw);
			} else if (a < 0) {
				right[numRight++].Init(a, w, dw);
			}
		};
		addEdge(a12, w0, b12 << stepYShift);
		addEdge(a20, w1, b20 << stepYShift);
		addEdge(a01, w2, b01 << stepYShift);
		// With a real area, there is at least one of each.
		if (numLeft == 1)
			left[1] = left[0];
		if (numRight == 1)
			right[1] = right[0];

		const int lastX = maxXT - minXT + 3;
		uint16_t *rowPtr = depthBuf + stride * minYT + minXT;

		// Rasterize
		for (int y = minYT; y <= maxYT; y += stepYSize, rowPtr += stride * stepYSize, zrow += zdeltaY) {
			const int first = std::max(0, -std::min(left[0].Q(), left[1].Q()));
			const int last = std::min(lastX, std::min(right[0].Q(), right[1].Q()));
			left[0].NextRow();
			left[1].NextRow();
			right[0].NextRow();
			right[1].NextRow();
			if (first > last) {
				continue;
			}

			// Four pixels at a time. Z is stepped, not computed, so that the start of the span does not change its rounding.
			Vec4F32 zs = zrow;
			uint16_t *ptr = rowPtr + (first & ~3);
			uint16_t *lastPtr = rowPtr + (last & ~3);
			for (int i = first >> 2; i > 0; i--) {
				zs += zdeltaX;
			}

			Vec4U16 mask = Vec4U16::Load(maskLeft[first & 3]);
			if (ptr != lastPtr) {
				DepthRasterFourPixels<compareMode, lowQ>(ptr, stride, zs, mask);
				ptr += stepXSize;
				zs += zdeltaX;
				mask = Vec4U16::Zero();
				for (; ptr != lastPtr; ptr += stepXSize, zs += zdeltaX) {
					DepthRasterFourPixels<compareMode, lowQ>(ptr, stride, zs, mask);
				}
			}
			DepthRasterFourPixels<compareMode, lowQ>(ptr, stride, zs, mask | Vec4U16::Load(maskRight[last & 3]));
		}

		stats[(int)TriangleStat::OK]++;
	}
}

void DecodeAndTransformForDepthRaster(float *dest, const float *worldviewproj, const void *vertexData, int indexLowerBound, int indexUpperBound, int vertexStride, int offset, u32 vertTypeID) {
	// TODO: Ditch skinned and morphed prims for now since we don't have a fast way to skin without running the full decoder.
	_dbg_assert_((vertTypeID & (GE_VTYPE_WEIGHT_MASK | GE_VTYPE_MORPHCOUNT_MASK)) == 0);

	Mat4F32 mat(worldviewproj);

	const u8 *startPtr = (const u8 *)vertexData + indexLowerBound * vertexStride;
	int count = indexUpperBound - indexLowerBound + 1;

	switch (vertTypeID & GE_VTYPE_POS_MASK) {
	case GE_VTYPE_POS_FLOAT:
		for (int i = 0; i < count; i++) {
			const float *data = (const float *)(startPtr + i * vertexStride + offset);
			Vec4F32::Load(data).AsVec3ByMatrix44(mat).Store(dest + i * 4);
		}
		break;
	case GE_VTYPE_POS_16BIT:
		for (int i = 0; i < count; i++) {
			const s16 *data = ((const s16 *)((const s8 *)startPtr + i * vertexStride + offset));
			Vec4F32::LoadConvertS16(data).Mul(1.0f / 32768.f).AsVec3ByMatrix44(mat).Store(dest + i * 4);
		}
		break;
	case GE_VTYPE_POS_8BIT:
		for (int i = 0; i < count; i++) {
			const s8 *data = (const s8 *)startPtr + i * vertexStride + offset;
			Vec4F32::LoadConvertS8(data).Mul(1.0f / 128.0f).AsVec3ByMatrix44(mat).Store(dest + i * 4);
		}
		break;
	}
}

void TransformPredecodedForDepthRaster(float *dest, const float *worldviewproj, const void *decodedVertexData, int vertexStride, int offset, int count) {
	Mat4F32 mat(worldviewproj);

	const u8 *startPtr = (const u8 *)decodedVertexData;
	// Decoded position format is always float3.
	for (int i = 0; i < count; i++) {
		const float *data = (const float *)(startPtr + i * vertexStride + offset);
		Vec4F32::Load(data).AsVec3ByMatrix44(mat).Store(dest + i * 4);
	}
}

void ConvertPredecodedThroughForDepthRaster(float *dest, const void *decodedVertexData, int vertexStride, int offset, int count) {
	const u8 *startPtr = (const u8 *)decodedVertexData;
	// Decoded position format is always float3.
	for (int i = 0; i < count; i++) {
		const float *data = (const float *)(startPtr + i * vertexStride + offset);
		// Just pass the position straight through - this is through mode!
		// A W of one makes projection a no-op, without branching.
		Vec4F32::Load(data).WithLane3One().Store(dest + i * 4);
	}
}

// Projects xyzw vertices in place. W becomes a mask instead: all ones if the vertex is behind one of the planes that we
// can't draw across.
static void ProjectForDepthRaster(float *verts, int count) {
	const Vec4F32 zero = Vec4F32::Zero();
	auto lessOrEqualZero = [&](Vec4F32 v) { return v.CompareLt(zero) | v.CompareEq(zero); };
	auto project = [&](float *v) {
		Vec4F32 x = Vec4F32::Load(v);
		Vec4F32 y = Vec4F32::Load(v + 4);
		Vec4F32 z = Vec4F32::Load(v + 8);
		Vec4F32 w = Vec4F32::Load(v + 12);
		Vec4F32::Transpose(x, y, z, w);
		Vec4F32 mask = Vec4F32::Splat(1.0f);
		const Vec4S32 behind = lessOrEqualZero(w) | lessOrEqualZero(z);
		const Vec4F32 recipW = w.Recip();
		x *= recipW;
		y *= recipW;
		z *= recipW;
		mask &= behind;
		Vec4F32::Transpose(x, y, z, mask);
		x.Store(v);
		y.Store(v + 4);
		z.Store(v + 8);
		mask.Store(v + 12);
	};
	int i = 0;
	for (; i + 4 <= count; i += 4) {
		project(verts + i * 4);
	}
	if (i < count) {
		// The vertices of the next draw follow.
		alignas(16) float temp[16]{};
		memcpy(temp, verts + i * 4, (count - i) * 4 * sizeof(float));
		project(temp);
		memcpy(verts + i * 4, temp, (count - i) * 4 * sizeof(float));
	}
}

// Handles the draw's indices from *next on until the output is full, and moves *next along.
static int DepthRasterClipIndexedRectangles(int *tx, int *ty, float *tz, const float *transformed, const uint16_t *indexBuffer, const DepthDraw &draw, int *next) {
	int outCount = 0;
	const int count = draw.vertexCount;
	int i = *next;
	// Store2 writes four values on some platforms.
	for (; i < count && outCount <= DEPTH_SCREENVERTS_CHUNK - 4; i += 2) {
		const float *verts[2] = {
			transformed + indexBuffer[i] * 4,
			transformed + indexBuffer[i + 1] * 4,
		};

		// Check if any vertex is behind the 0 plane.
		if (verts[0][3] < 0.0f || verts[1][3] < 0.0f) {
			// Ditch this rectangle.
			continue;
		}

		// These names are wrong .. until we transpose.
		// TODO: Maybe combine two rects here at a time. But hardly relevant for performance.
		Vec4F32 x = Vec4F32::Load(verts[0]);
		Vec4F32 y = Vec4F32::Load(verts[1]);
		Vec4F32 z = Vec4F32::Zero();
		Vec4F32 w = Vec4F32::Zero();
		Vec4F32::Transpose(x, y, z, w);
		// Now the names are accurate! Since we only have two vertices, the third and fourth member of each vector is zero
		// and will not be stored (well it will be stored, but it'll be overwritten by the next vertex).
		Vec4F32 recipW = w.Recip();

		x *= recipW;
		y *= recipW;
		z *= recipW;

		Vec4S32FromF32(x).Store2(tx + outCount);
		Vec4S32FromF32(y).Store2(ty + outCount);
		z.Clamp(0.0f, 65535.0f).Store2(tz + outCount);
		outCount += 2;
	}
	*next = i;
	return outCount;
}

#if PPSSPP_ARCH(ARM64_NEON)
// The tests of four triangles below, on a single one and without loading Z. False if the triangle does not keep its group
// of four from being skipped.
static inline bool TriangleMayBeVisible(const float *v0, const float *v1, const float *v2, int32x2_t scissorTopLeft, int32x2_t scissorBottomRight) {
	const float32x2_t p0 = vld1_f32(v0);
	const float32x2_t p1 = vld1_f32(v1);
	const float32x2_t p2 = vld1_f32(v2);
	const float32x2_t minF = vmin_f32(p0, vmin_f32(p1, p2));
	const float32x2_t maxF = vmax_f32(p0, vmax_f32(p1, p2));
	const int32x2_t minI = vcvt_s32_f32(minF);
	const int32x2_t maxI = vcvt_s32_f32(maxF);

	// Empty, or outside of the scissor rectangle (the guard band has been checked if it's inside of it).
	const uint32x2_t bad = vorr_u32(vceq_s32(minI, maxI), vorr_u32(vcle_s32(maxI, scissorTopLeft), vcge_s32(minI, scissorBottomRight)));

	// (x1 - x0) * (y2 - y0) and (y1 - y0) * (x2 - x0)
	const float32x2_t products = vmul_f32(vsub_f32(p1, p0), vrev64_f32(vsub_f32(p2, p0)));
	const float doubleTriArea = vget_lane_f32(products, 0) - vget_lane_f32(products, 1) - (float)MIN_TWICE_TRI_AREA;
	if (vget_lane_u64(vreinterpret_u64_u32(bad), 0) != 0) {
		// Not a number or infinite: let the full test decide.
		return !(doubleTriArea < 1e30f && doubleTriArea > -1e30f);
	}
	return !(doubleTriArea < 0.0f);
}
#endif

// Handles the draw's indices from *next on until the output is full, and moves *next along. Wants projected vertices.
static int DepthRasterClipIndexedTriangles(int *tx, int *ty, float *tz, const float *transformed, const uint16_t *indexBuffer, const DepthDraw &draw, const DepthScissor scissor, int *next, DepthRasterStats *stats) {
	int outCount = 0;

	int flipCull = 0;
	if (draw.cullEnabled && draw.cullMode == GE_CULL_CW) {
		flipCull = 3;
	}
	const bool cullEnabled = draw.cullEnabled;

	static const float zerovec[4] = {0.0f, 0.0f, 0.0f, 0.0f};

	int collected = 0;
	int planeCulled = 0;
	int boxCulled = 0;
	const float *verts[12];  // four triangles at a time!
	const int count = draw.vertexCount;

	// Not exactly the same guardband as on the real PSP, but good enough to prevent 16-bit overflow in raster.
	// This is slightly off-center since we are already in screen space, but whatever.
	Vec4S32 guardBandTopLeft = Vec4S32::Splat(-4096);
	Vec4S32 guardBandBottomRight = Vec4S32::Splat(4096);

	Vec4S32 scissorX1 = Vec4S32::Splat((float)scissor.x1);
	Vec4S32 scissorY1 = Vec4S32::Splat((float)scissor.y1);
	Vec4S32 scissorX2 = Vec4S32::Splat((float)scissor.x2);
	Vec4S32 scissorY2 = Vec4S32::Splat((float)scissor.y2);

	// See ProjectForDepthRaster.
	auto validTriangle = [](const float *v0, const float *v1, const float *v2) -> bool {
		u32 behind[3];
		memcpy(&behind[0], v0 + 3, sizeof(u32));
		memcpy(&behind[1], v1 + 3, sizeof(u32));
		memcpy(&behind[2], v2 + 3, sizeof(u32));
		return (behind[0] | behind[1] | behind[2]) == 0;
	};

#if PPSSPP_ARCH(ARM64_NEON)
	const int32x2_t scissorTopLeft = { scissor.x1, scissor.y1 };
	const int32x2_t scissorBottomRight = { scissor.x2, scissor.y2 };
	bool maybeVisible = false;
#endif

	int i = *next;
	// Four triangles, stored twice when culling is off, must still fit. No triangles are ever left collected here.
	for (; i < count && (collected != 0 || outCount <= DEPTH_SCREENVERTS_CHUNK - 24); i += 3) {
		// Collect valid triangles into buffer.
		const float *v0 = transformed + indexBuffer[i] * 4;
		const float *v1 = transformed + indexBuffer[i + (1 ^ flipCull)] * 4;
		const float *v2 = transformed + indexBuffer[i + (2 ^ flipCull)] * 4;
		// Don't collect triangle if any vertex is beyond the planes.
		if (validTriangle(v0, v1, v2)) {
#if PPSSPP_ARCH(ARM64_NEON)
			maybeVisible = maybeVisible || TriangleMayBeVisible(v0, v1, v2, scissorTopLeft, scissorBottomRight);
#endif
			verts[collected] = v0;
			verts[collected + 1] = v1;
			verts[collected + 2] = v2;
			collected += 3;
		} else {
			planeCulled++;
		}

		if (i >= count - 3 && collected != 12) {
			// Last iteration. Zero out any remaining triangles.
			for (int j = collected; j < 12; j++) {
				verts[j] = zerovec;
			}
			collected = 12;
		}

		if (collected != 12) {
			// Fetch more!
			continue;
		}

		collected = 0;

#if PPSSPP_ARCH(ARM64_NEON)
		if (!maybeVisible) {
			stats->earlySize += 4;
			continue;
		}
		maybeVisible = false;
#endif

		// These names are wrong .. until we transpose.
		Vec4F32 x0 = Vec4F32::Load(verts[0]);
		Vec4F32 x1 = Vec4F32::Load(verts[1]);
		Vec4F32 x2 = Vec4F32::Load(verts[2]);
		Vec4F32 y0 = Vec4F32::Load(verts[3]);
		Vec4F32 y1 = Vec4F32::Load(verts[4]);
		Vec4F32 y2 = Vec4F32::Load(verts[5]);
		Vec4F32 z0 = Vec4F32::Load(verts[6]);
		Vec4F32 z1 = Vec4F32::Load(verts[7]);
		Vec4F32 z2 = Vec4F32::Load(verts[8]);
		Vec4F32 w0 = Vec4F32::Load(verts[9]);
		Vec4F32 w1 = Vec4F32::Load(verts[10]);
		Vec4F32 w2 = Vec4F32::Load(verts[11]);

		Vec4F32::Transpose(x0, y0, z0, w0);
		Vec4F32::Transpose(x1, y1, z1, w1);
		Vec4F32::Transpose(x2, y2, z2, w2);

		// Now the names are accurate!

		// Check bounding box size. Cast to integer for crude rounding (and to approximately match the rasterizer).
		Vec4S32 minX = Vec4S32FromF32(x0.Min(x1.Min(x2)));
		Vec4S32 minY = Vec4S32FromF32(y0.Min(y1.Min(y2)));
		Vec4S32 maxX = Vec4S32FromF32(x0.Max(x1.Max(x2)));
		Vec4S32 maxY = Vec4S32FromF32(y0.Max(y1.Max(y2)));

		// If all are equal in any dimension, all four triangles are tiny nonsense and can be skipped early.
		Vec4S32 eqMask = minX.CompareEq(maxX) | minY.CompareEq(maxY);

		// Otherwise we just proceed to triangle setup with all four for now.
		// We could also save the computed boxes for later..
		// TODO: Merge into below checks? Though nice with an early out.
		if (!AnyZeroSignBit(eqMask)) {
			boxCulled += 4;
			continue;
		}

		// Create a mask to kill coordinates of triangles that poke outside the guardband (or are just empty).
		Vec4S32 inGuardBand =
			((minX.CompareGt(guardBandTopLeft) & maxX.CompareLt(guardBandBottomRight)) &
				(minY.CompareGt(guardBandTopLeft) & maxY.CompareLt(guardBandBottomRight))).AndNot(eqMask);

		// Create another mask to kill off-screen triangles. Not perfectly accurate.
		inGuardBand &= (maxX.CompareGt(scissorX1) & minX.CompareLt(scissorX2)) & (maxY.CompareGt(scissorY1) & minY.CompareLt(scissorY2));

		// It's enough to smash one coordinate to make future checks (like the tri area check) fail.
		x0 &= inGuardBand;
		x1 &= inGuardBand;
		x2 &= inGuardBand;

		// Floating point double triangle area. Can't be reused for the integer-snapped raster reliably (though may work...)
		// Still good for culling early and pretty cheap to compute.
		Vec4F32 doubleTriArea = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0) - Vec4F32::Splat((float)(MIN_TWICE_TRI_AREA));
		if (!AnyZeroSignBit(doubleTriArea)) {
			stats->earlySize += 4;
			continue;
		}

		// Note: If any triangle is outside the guardband, (just) its X coords get zeroed, and it'll later get rejected.
		Vec4S32FromF32(x0).Store(tx + outCount);
		Vec4S32FromF32(x1).Store(tx + outCount + 4);
		Vec4S32FromF32(x2).Store(tx + outCount + 8);
		Vec4S32FromF32(y0).Store(ty + outCount);
		Vec4S32FromF32(y1).Store(ty + outCount + 4);
		Vec4S32FromF32(y2).Store(ty + outCount + 8);
		z0.Store(tz + outCount);
		z1.Store(tz + outCount + 4);
		z2.Store(tz + outCount + 8);

#ifdef _DEBUG
		for (int i = 0; i < 12; i++) {
			_dbg_assert_(tx[outCount + i] < 32767);
			_dbg_assert_(tx[outCount + i] >= -32768);
			_dbg_assert_(tx[outCount + i] < 32767);
			_dbg_assert_(tx[outCount + i] >= -32768);
		}
#endif

		outCount += 12;

		if (!cullEnabled) {
			// If culling is off, store the triangles again, with the first two vertices swapped.
			(Vec4S32FromF32(x0) & inGuardBand).Store(tx + outCount);
			(Vec4S32FromF32(x2) & inGuardBand).Store(tx + outCount + 4);
			(Vec4S32FromF32(x1) & inGuardBand).Store(tx + outCount + 8);
			Vec4S32FromF32(y0).Store(ty + outCount);
			Vec4S32FromF32(y2).Store(ty + outCount + 4);
			Vec4S32FromF32(y1).Store(ty + outCount + 8);
			z0.Store(tz + outCount);
			z2.Store(tz + outCount + 4);
			z1.Store(tz + outCount + 8);

			outCount += 12;
		}
	}

	*next = i;
	stats->zCulled += planeCulled;
	stats->boxCulled += boxCulled;
	return outCount;
}

// Rasterizes screen-space vertices.
static void DepthRasterScreenVerts(uint16_t *depth, int depthStride, const int *tx, const int *ty, const float *tz, int count, const DepthDraw &draw, const DepthScissor scissor, bool lowQ, DepthRasterStats *outStats) {
	// Prim should now be either TRIANGLES or RECTs.
	_dbg_assert_(draw.prim == GE_PRIM_RECTANGLES || draw.prim == GE_PRIM_TRIANGLES);

	switch (draw.prim) {
	case GE_PRIM_RECTANGLES:
		for (int i = 0; i < count; i += 2) {
			uint16_t z = (uint16_t)tz[i + 1];  // depth from second vertex
			// TODO: Should clip coordinates to the scissor rectangle.
			// We remove the subpixel information here.
			DepthRasterRect(depth, depthStride, scissor, tx[i], ty[i], tx[i + 1], ty[i + 1], z, draw.compareMode);
		}
		outStats->prims += count / 2;
		break;
	case GE_PRIM_TRIANGLES:
	{
		int stats[3]{};
		// Batches of 4 triangles, as output by the clip function.
		if (lowQ) {
			switch (draw.compareMode) {
			case ZCompareMode::Greater:
			{
				for (int i = 0; i < count; i += 12) {
					DepthRaster4Triangles<ZCompareMode::Greater, true>(stats, depth, depthStride, scissor, &tx[i], &ty[i], &tz[i]);
				}
				break;
			}
			case ZCompareMode::Less:
			{
				for (int i = 0; i < count; i += 12) {
					DepthRaster4Triangles<ZCompareMode::Less, true>(stats, depth, depthStride, scissor, &tx[i], &ty[i], &tz[i]);
				}
				break;
			}
			case ZCompareMode::Always:
			{
				for (int i = 0; i < count; i += 12) {
					DepthRaster4Triangles<ZCompareMode::Always, true>(stats, depth, depthStride, scissor, &tx[i], &ty[i], &tz[i]);
				}
				break;
			}
			}
		} else {
			switch (draw.compareMode) {
			case ZCompareMode::Greater:
			{
				for (int i = 0; i < count; i += 12) {
					DepthRaster4Triangles<ZCompareMode::Greater, false>(stats, depth, depthStride, scissor, &tx[i], &ty[i], &tz[i]);
				}
				break;
			}
			case ZCompareMode::Less:
			{
				for (int i = 0; i < count; i += 12) {
					DepthRaster4Triangles<ZCompareMode::Less, false>(stats, depth, depthStride, scissor, &tx[i], &ty[i], &tz[i]);
				}
				break;
			}
			case ZCompareMode::Always:
			{
				for (int i = 0; i < count; i += 12) {
					DepthRaster4Triangles<ZCompareMode::Always, false>(stats, depth, depthStride, scissor, &tx[i], &ty[i], &tz[i]);
				}
				break;
			}
			}
		}
		outStats->noPixels += stats[(int)TriangleStat::NoPixels];
		outStats->tooSmall += stats[(int)TriangleStat::SmallOrBackface];
		outStats->prims += stats[(int)TriangleStat::OK];
		break;
	}
	default:
		_dbg_assert_(false);
	}
}

void DepthRasterDraw(uint16_t *depth, float *transformed, const uint16_t *indices, const DepthDraw &draw, bool lowQ, DepthScreenVerts *screen, DepthRasterStats *stats, bool collectTimes) {
	const DepthScissor scissor = draw.scissor.Tile(0, 1);
	if (draw.prim == GE_PRIM_TRIANGLES) {
		TimeCollector collectStat(&stats->msCull, collectTimes);
		ProjectForDepthRaster(transformed, draw.numVertices);
	}
	int next = 0;
	while (next < draw.vertexCount) {
		int count = 0;
		{
			TimeCollector collectStat(&stats->msCull, collectTimes);
			switch (draw.prim) {
			case GE_PRIM_RECTANGLES:
				count = DepthRasterClipIndexedRectangles(screen->x, screen->y, screen->z, transformed, indices, draw, &next);
				break;
			case GE_PRIM_TRIANGLES:
				count = DepthRasterClipIndexedTriangles(screen->x, screen->y, screen->z, transformed, indices, draw, scissor, &next, stats);
				break;
			default:
				_dbg_assert_(false);
				return;
			}
		}
		{
			TimeCollector collectStat(&stats->msRasterize, collectTimes);
			DepthRasterScreenVerts(depth, draw.depthStride, screen->x, screen->y, screen->z, count, draw, scissor, lowQ, stats);
		}
	}
}

void DepthRasterStats::MoveToGPUStats() {
	gpuStats.numDepthRasterPrims += prims;
	gpuStats.numDepthRasterNoPixels += noPixels;
	gpuStats.numDepthRasterTooSmall += tooSmall;
	gpuStats.numDepthRasterEarlySize += earlySize;
	gpuStats.numDepthRasterZCulled += zCulled;
	gpuStats.numDepthEarlyBoxCulled += boxCulled;
	gpuStats.msPrepareDepth += msPrepare;
	gpuStats.msCullDepth += msCull;
	gpuStats.msRasterizeDepth += msRasterize;
	*this = DepthRasterStats{};
}

enum {
	// One draw has less than 65536 vertices and less than 65536 indices. The index generator may write a bit more.
	THREAD_TRANSFORMED_BYTES = 65536 * 4 * sizeof(float),
	THREAD_INDICES_BYTES = (65536 + 64) * sizeof(uint16_t),
};

static inline void CPURelax() {
#if PPSSPP_ARCH(SSE2)
	_mm_pause();
#elif PPSSPP_ARCH(ARM64)
	__asm__ volatile("yield");
#endif
}

void DepthRasterThread::Batch::Clear() {
	jobs.clear();
	verts.clear();
	inds.clear();
	transformed.clear();
	indices.clear();
	work = 0;
}

DepthRasterThread::DepthRasterThread() {
	transformed_ = (float *)AllocateMemoryPages(THREAD_TRANSFORMED_BYTES, MEM_PROT_READ | MEM_PROT_WRITE);
	indices_ = (uint16_t *)AllocateMemoryPages(THREAD_INDICES_BYTES, MEM_PROT_READ | MEM_PROT_WRITE);
	thread_ = std::thread([this] { Run(); });
}

DepthRasterThread::~DepthRasterThread() {
	{
		std::lock_guard<std::mutex> guard(lock_);
		quit_ = true;
	}
	workCv_.notify_one();
	thread_.join();
	FreeMemoryPages(transformed_, THREAD_TRANSFORMED_BYTES);
	FreeMemoryPages(indices_, THREAD_INDICES_BYTES);
}

static int GenerateIndices(uint16_t *dest, const DepthRasterThread::Inds *inds, int count) {
	IndexGenerator indexGen;
	indexGen.Setup(dest);
	for (int i = 0; i < count; i++) {
		const DepthRasterThread::Inds &di = inds[i];
		switch (di.indexType) {
		case GE_VTYPE_IDX_NONE >> GE_VTYPE_IDX_SHIFT:
			indexGen.AddPrim(di.prim, di.vertexCount, di.indexOffset, di.clockwise);
			break;
		case GE_VTYPE_IDX_8BIT >> GE_VTYPE_IDX_SHIFT:
			indexGen.TranslatePrim(di.prim, di.vertexCount, (const u8 *)di.inds, di.indexOffset, di.clockwise);
			break;
		case GE_VTYPE_IDX_16BIT >> GE_VTYPE_IDX_SHIFT:
			indexGen.TranslatePrim(di.prim, di.vertexCount, (const u16_le *)di.inds, di.indexOffset, di.clockwise);
			break;
		case GE_VTYPE_IDX_32BIT >> GE_VTYPE_IDX_SHIFT:
			indexGen.TranslatePrim(di.prim, di.vertexCount, (const u32_le *)di.inds, di.indexOffset, di.clockwise);
			break;
		}
	}
	return indexGen.VertexCount();
}

static void TransformJob(float *dest, const DepthRasterThread::Job &job, const DepthRasterThread::Verts *verts) {
	for (int i = 0; i < job.numVerts; i++) {
		const DepthRasterThread::Verts &dv = verts[i];
		DecodeAndTransformForDepthRaster(dest, job.worldviewproj, dv.verts, dv.lowerBound, dv.upperBound, job.vertexStride, job.posOffset, job.vertTypeID);
		dest += (dv.upperBound - dv.lowerBound + 1) * 4;
	}
}

// On the thread, or on the GE side while the thread does not draw. Must not wait for anything: the other side may be
// waiting for the end of this.
void DepthRasterThread::Draw(Batch &batch) {
	for (const Job &job : batch.jobs) {
		float *transformed;
		const uint16_t *indices;
		if (job.raw) {
			TimeCollector collectStat(&stats_.msPrepare, batch.collectTimes);
			TransformJob(transformed_, job, batch.verts.data() + job.firstVerts);
			GenerateIndices(indices_, batch.inds.data() + job.firstInds, job.numInds);
			transformed = transformed_;
			indices = indices_;
		} else {
			transformed = batch.transformed.data() + job.draw.vertexOffset * 4;
			indices = batch.indices.data() + job.draw.indexOffset;
		}
		DepthRasterDraw((uint16_t *)Memory::GetPointerWriteUnchecked(job.draw.depthAddr), transformed, indices, job.draw, batch.lowQ, &screen_, &stats_, batch.collectTimes);
	}
	batch.Clear();
}

void DepthRasterThread::Run() {
	SetCurrentThreadName("DepthRaster");
#if PPSSPP_PLATFORM(ANDROID)
	// The system may have put the thread that created this one on a single core, which would be inherited.
	cpu_set_t allCores;
	memset(&allCores, 0xFF, sizeof(allCores));
	sched_setaffinity(0, sizeof(allCores), &allCores);
#endif
	std::unique_lock<std::mutex> guard(lock_);
	while (!quit_) {
		u32 number;
		if (!Take(&number)) {
			threadSleeping_ = true;
			workCv_.wait(guard);
			threadSleeping_ = false;
			continue;
		}
		guard.unlock();
		Draw(batches_[number % NUM_BATCHES]);
		guard.lock();
		completed_ = number + 1;
		if (geSleeping_ && (s32)(number + 1 - geWaitsFor_) >= 0) {
			doneCv_.notify_one();
		}
	}
}

// With lock_ held. Gives out the next batch, unless there is none or the one before it is still being drawn: the order
// of the draws matters for the result.
bool DepthRasterThread::Take(u32 *number) {
	if (taken_ == submitted_ || taken_ != completed_)
		return false;
	*number = taken_++;
	return true;
}

DepthRasterThread::Batch &DepthRasterThread::Add(bool lowQ, bool collectTimes) {
	if (Current().work >= PUBLISH_WORK)
		Publish();
	Batch &batch = Current();
	batch.lowQ = lowQ;
	batch.collectTimes = collectTimes;
	return batch;
}

void DepthRasterThread::Added() {
	Batch &batch = Current();
	const DepthDraw &draw = batch.jobs.back().draw;
	batch.work += draw.vertexCount;

	// The raster writes four pixels at a time, and in low quality one row more than asked for.
	u32 from = draw.depthAddr & 0x001FFFFF;
	u32 to = from + ((draw.scissor.y2 + 2) * draw.depthStride + draw.scissor.x2 + 4) * 2;
	if (to > 0x00200000) {
		// Continues in the next mirror of VRAM.
		from = 0;
		to = 0x00200000;
	}
	writesFrom_ = std::min(writesFrom_, from);
	writesTo_ = std::max(writesTo_, to);
}

void DepthRasterThread::Detach() {
	Batch &batch = Current();
	for (Job &job : batch.jobs) {
		if (!job.raw)
			continue;
		job.draw.vertexOffset = (int)(batch.transformed.size() / 4);
		job.draw.indexOffset = (int)batch.indices.size();
		batch.transformed.resize(batch.transformed.size() + (job.anyIndex ? 65536 : job.draw.numVertices) * 4);
		TransformJob(batch.transformed.data() + job.draw.vertexOffset * 4, job, batch.verts.data() + job.firstVerts);
		batch.indices.resize(batch.indices.size() + job.draw.vertexCount + 64);
		const uint16_t *indices = batch.indices.data() + job.draw.indexOffset;
		const int count = GenerateIndices(batch.indices.data() + job.draw.indexOffset, batch.inds.data() + job.firstInds, job.numInds);
		if (!job.anyIndex && count > 0 && *std::max_element(indices, indices + count) >= job.draw.numVertices) {
			// Somebody changed the indices since the draw. Whatever comes out, don't read past the end.
			batch.transformed.resize((job.draw.vertexOffset + 65536) * 4);
		}
		job.raw = false;
	}
}

void DepthRasterThread::Publish() {
	bool wake;
	{
		std::lock_guard<std::mutex> guard(lock_);
		submitted_ = submitted_ + 1;
		wake = threadSleeping_;
	}
	if (wake) {
		workCv_.notify_one();
	}
	// The next batch to fill must be free.
	WaitFor(submitted_ - (NUM_BATCHES - 1));
}

void DepthRasterThread::Wait() {
	if (writesFrom_ >= writesTo_)
		return;
	WaitFor(submitted_.load(std::memory_order_relaxed));
	// The rest is small, or a single draw. Waking the thread for it would take longer.
	Draw(Current());
	writesFrom_ = 0xFFFFFFFF;
	writesTo_ = 0;
	stats_.MoveToGPUStats();
}

void DepthRasterThread::WaitFor(u32 count) {
	auto reached = [&] { return (s32)(completed_.load(std::memory_order_acquire) - count) >= 0; };
	if (reached())
		return;
	const double spinEnd = time_now_d() + SPIN_US * 0.000001;
	do {
		for (int i = 0; i < 32; i++) {
			if (reached())
				return;
			CPURelax();
		}
	} while (time_now_d() < spinEnd);

	std::unique_lock<std::mutex> guard(lock_);
	while (!reached()) {
		u32 number;
		if (Take(&number)) {
			// The thread is not at it: it is still waking up, there is no free core for it, or something is wrong with
			// it. Don't wait for it then, draw here.
			guard.unlock();
			Draw(batches_[number % NUM_BATCHES]);
			guard.lock();
			completed_ = number + 1;
			continue;
		}
		// The thread is in the middle of a batch, which takes well below a millisecond of processor time. It normally
		// goes on with the next ones. Look again now and then in case it doesn't.
		geWaitsFor_ = count;
		geSleeping_ = true;
		doneCv_.wait_for(guard, std::chrono::milliseconds(CHECK_MS));
		geSleeping_ = false;
	}
	if (taken_ != submitted_ && threadSleeping_) {
		workCv_.notify_one();
	}
}

void DepthRasterThread::WaitIfOverlapping(u32 addr, u32 bytes) {
	if (!Memory::IsVRAMAddress(addr))
		return;
	const u32 from = addr & 0x001FFFFF;
	if (from < writesTo_ && from + bytes > writesFrom_)
		Wait();
}
