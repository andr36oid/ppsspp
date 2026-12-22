#pragma once

#include "GPU/Common/VertexDecoderCommon.h"

// These are useful on JIT-less platforms - they don't beat the jitted vertex decoders by much, but they
// will beat the function-call-stitched ones by a lot.

void VtxDec_Tu16_C8888_Pfloat(const u8 *srcp, u8 *dstp, int count, const UVScale *uvScaleOffset);
void VtxDec_Tu8_C5551_Ps16(const u8 *srcp, u8 *dstp, int count, const UVScale *uvScaleOffset);

// Returns nullptr if there's no handwritten ARM64 decoder for the format (a vertex type ID, see GetVertTypeID).
// normalsS8: 8-bit normals are kept as such in the output format.
JittedVertexDecoder GetHandwrittenDecoderArm64(u32 fmt, bool normalsS8, bool doubleTexCoords);
