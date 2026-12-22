// Copyright (c) 2015- PPSSPP Project and Dolphin Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

// Adapted from Dolphin.

// 16 bit Stereo

// These must be powers of 2.
#define MAX_BUFSIZE_DEFAULT (4096) // 2*64ms - had to double it for nVidia Shield which has huge buffers
#define MAX_BUFSIZE_EXTRA   (8192)

#define TARGET_BUFSIZE_MARGIN 512

#define TARGET_BUFSIZE_DEFAULT 1680 // 40 ms
#define TARGET_BUFSIZE_EXTRA 3360 // 80 ms

#define MAX_FREQ_SHIFT  600.0f  // how far off can we be from 44100 Hz
#define CONTROL_FACTOR  0.2f // in freq_shift per fifo size offset
#define CONTROL_AVG     32.0f

#include "ppsspp_config.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <atomic>

#include "Common/Common.h"
#include "Common/System/System.h"
#include "Common/Log.h"
#include "Common/Math/SIMDHeaders.h"
#include "Common/Math/CrossSIMD.h"
#include "Common/TimeUtil.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/HW/StereoResampler.h"
#include "Core/Util/AudioFormat.h"  // for clamp_u8
#include "Core/System.h"

StereoResampler::StereoResampler() noexcept
		: m_maxBufsize(MAX_BUFSIZE_DEFAULT)
	  , m_targetBufsize(TARGET_BUFSIZE_DEFAULT) {
	// Need to have space for the worst case in case it changes.
	m_buffer = new int16_t[MAX_BUFSIZE_EXTRA * 2]();

	// Some Android devices are v-synced to non-60Hz framerates. We simply timestretch audio to fit.
	// TODO: should only do this if auto frameskip is off?
	float refresh = System_GetPropertyFloat(SYSPROP_DISPLAY_REFRESH_RATE);

	// If framerate is "close"...
	if (refresh != 60.0f && refresh > 50.0f && refresh < 70.0f) {
		int input_sample_rate = (int)(44100 * (refresh / 60.0f));
		INFO_LOG(Log::Audio, "StereoResampler: Adjusting target sample rate to %dHz", input_sample_rate);
		m_input_sample_rate = input_sample_rate;
	}

	UpdateBufferSize();
	InitFilter();
}

StereoResampler::~StereoResampler() {
	delete[] m_buffer;
	m_buffer = nullptr;
}

void StereoResampler::UpdateBufferSize() {
	if (g_Config.bExtraAudioBuffering) {
		m_maxBufsize = MAX_BUFSIZE_EXTRA;
		m_targetBufsize = TARGET_BUFSIZE_EXTRA;
	} else {
		m_maxBufsize = MAX_BUFSIZE_DEFAULT;
		m_targetBufsize = TARGET_BUFSIZE_DEFAULT;

		int systemBufsize = System_GetPropertyInt(SYSPROP_AUDIO_FRAMES_PER_BUFFER);
		if (systemBufsize > 0 && m_targetBufsize < systemBufsize + TARGET_BUFSIZE_MARGIN) {
			m_targetBufsize = std::min(4096, systemBufsize + TARGET_BUFSIZE_MARGIN);
			if (m_targetBufsize * 2 > MAX_BUFSIZE_DEFAULT)
				m_maxBufsize = MAX_BUFSIZE_EXTRA;
		}
	}
}

// factor is a 0.12-bit fixed point number.
template<bool multiply>
inline void ClampBufferToS16(s16 *out, const s32 *in, size_t size, int factor) {
	if (multiply) {
		// Let's SIMD later. Unfortunately for s16 operations, SSE2 is very different and odd
		// so CrossSIMD won't be very useful.
		// LLVM autovec does an okay job with this on ARM64, it turns out.
		for (size_t i = 0; i < size; i++) {
			out[i] = clamp_s16((in[i] * factor) >> 12);
		}
	} else {
#ifdef _M_SSE
		// Size will always be 16-byte aligned as the hwBlockSize is.
		while (size >= 8) {
			__m128i in1 = _mm_loadu_si128((__m128i *)in);
			__m128i in2 = _mm_loadu_si128((__m128i *)(in + 4));
			__m128i packed = _mm_packs_epi32(in1, in2);  // pack with signed saturation, perfect.
			_mm_storeu_si128((__m128i *)out, packed);
			out += 8;
			in += 8;
			size -= 8;
		}
#elif PPSSPP_ARCH(ARM_NEON)
		// Dynamic shifts can only be left, but it's signed - negate to shift right.
		while (size >= 8) {
			int32x4_t in1 = vld1q_s32(in);
			int32x4_t in2 = vld1q_s32(in + 4);
			int16x4_t packed1 = vqmovn_s32(in1);
			int16x4_t packed2 = vqmovn_s32(in2);
			vst1_s16(out, packed1);
			vst1_s16(out + 4, packed2);
			out += 8;
			in += 8;
			size -= 8;
		}
#endif
		// This does the remainder if SIMD was used, otherwise it does it all.
		for (size_t i = 0; i < size; i++) {
			out[i] = clamp_s16(in[i]);
		}
	}
}

inline void ClampBufferToS16WithVolume(s16 *out, const s32 *in, size_t size, int volume) {
	// The last parameter to ClampBufferToS16 is no longer a shift, now it's a 12-bit multiplier.
	if (volume >= 4096) {
		ClampBufferToS16<false>(out, in, size, 0);
	} else if (volume <= 0) {
		memset(out, 0, size * sizeof(s16));
	} else {
		ClampBufferToS16<true>(out, in, size, volume);
	}
}

void StereoResampler::Clear() {
	memset(m_buffer, 0, m_maxBufsize * 2 * sizeof(int16_t));
}

// The PSP rate is converted with an 8-tap low-pass filter, at one of FILTER_PHASES positions between two frames. (Two-point
// interpolation dulls treble and, because the position drifts all the time, makes it flutter: side tones only 20 dB below a
// 10 kHz tone.) At position 0 a frame passes unchanged.
#define FILTER_TAPS   8
#define FILTER_BEFORE 3     // frames used before the read position
#define FILTER_AHEAD  4     // and after it
#define FILTER_PHASES 256
#define FILTER_ONE    16384

alignas(16) static s16 g_filter[FILTER_PHASES][FILTER_TAPS];

void StereoResampler::InitFilter() {
	auto bessel = [](double x) {
		double sum = 1.0, term = 1.0;
		for (int k = 1; k < 20; k++) {
			term *= (x / (2.0 * k)) * (x / (2.0 * k));
			sum += term;
		}
		return sum;
	};
	const double pi = 3.14159265358979323846;
	const double beta = 5.0;
	for (int p = 0; p < FILTER_PHASES; p++) {
		double c[FILTER_TAPS], total = 0.0;
		for (int i = 0; i < FILTER_TAPS; i++) {
			const double x = (double)(i - FILTER_BEFORE) - (double)p / FILTER_PHASES;
			const double w = x / (FILTER_TAPS / 2);
			const double sinc = fabs(x) < 1e-9 ? 1.0 : sin(pi * x) / (pi * x);
			c[i] = fabs(w) >= 1.0 ? 0.0 : sinc * bessel(beta * sqrt(1.0 - w * w));
			total += c[i];
		}
		int left = FILTER_ONE;
		for (int i = 0; i < FILTER_TAPS; i++) {
			g_filter[p][i] = (s16)lrint(c[i] / total * FILTER_ONE);
			left -= g_filter[p][i];
		}
		g_filter[p][p < FILTER_PHASES / 2 ? FILTER_BEFORE : FILTER_BEFORE + 1] += left;
	}
}

// Writes count output frames, starting at indexR (in samples, as m_indexR) plus frac / 65536 frames. Moves both along.
// Needs FILTER_AHEAD frames in the buffer after the last position read.
void StereoResampler::Render(s16 *out, int count, u32 &indexR, u32 &frac, u32 ratio) const {
	const u32 mask = m_maxBufsize * 2 - 1;
	s16 wrapped[FILTER_TAPS * 2];
	for (int n = 0; n < count; n++) {
		const u32 first = (indexR - FILTER_BEFORE * 2) & mask;
		const s16 *in = m_buffer + first;
		if (first + FILTER_TAPS * 2 > mask + 1) {
			for (u32 i = 0; i < FILTER_TAPS * 2; i++)
				wrapped[i] = m_buffer[(first + i) & mask];
			in = wrapped;
		}
		const s16 *f = g_filter[frac >> 8];
#if PPSSPP_ARCH(ARM64_NEON)
		const int16x8x2_t x = vld2q_s16(in);
		const int16x8_t c = vld1q_s16(f);
		const int32x4_t l = vmlal_high_s16(vmull_s16(vget_low_s16(x.val[0]), vget_low_s16(c)), x.val[0], c);
		const int32x4_t r = vmlal_high_s16(vmull_s16(vget_low_s16(x.val[1]), vget_low_s16(c)), x.val[1], c);
		const int32x4_t lr = vpaddq_s32(l, r);
		vst1_lane_s32((int32_t *)(out + n * 2), vreinterpret_s32_s16(vqrshrn_n_s32(vpaddq_s32(lr, lr), 14)), 0);
#else
		int l = FILTER_ONE / 2, r = FILTER_ONE / 2;
		for (int i = 0; i < FILTER_TAPS; i++) {
			l += in[i * 2] * f[i];
			r += in[i * 2 + 1] * f[i];
		}
		out[n * 2] = clamp_s16(l >> 14);
		out[n * 2 + 1] = clamp_s16(r >> 14);
#endif
		frac += ratio;
		indexR += 2 * (frac >> 16);
		frac &= 0xffff;
	}
}

// Filling in for a slow game (AudioStretch). At full speed nothing here touches the sound. When the ring buffer runs low,
// the read position jumps back by one "lag" (15 to 30 ms, where the sound just played looks most like the sound about to be
// played) under a short cross-fade, so that much sound is heard twice instead of a gap. The pitch stays.
// If the emulator delivers nothing at all, the sound fades out, waits for a refill, and fades back in.
#define STRETCH_LAG_MIN    660     // frames, 15 ms
#define STRETCH_LAG_MAX    1320    // 30 ms
#define STRETCH_FADE       256     // cross-fade, 5.8 ms
#define STRETCH_FADE_MIN   32
#define STRETCH_SPARE      (FILTER_AHEAD + 8)   // frames in the buffer the cross-fade does not use
#define STRETCH_CMP        512     // frames compared: those up to the end of the cross-fade
#define STRETCH_DECIMATE   4
#define STRETCH_MARGIN     1024    // room the emulator thread may fill while we look
#define STRETCH_LOW        300     // jump back when a request would leave less than this
#define STRETCH_STARVED    0.060   // seconds without a new frame: fade out
#define STRETCH_STOPPED    0.250   // seconds without a request: the output was off, start afresh
#define STRETCH_RAMP       441.0f  // in 10 ms

// Returns the lag to jump back by, and how alike both places are (0 to 1). All positions are in frames.
int StereoResampler::FindStretchLag(u32 readFrame, int fade, float *likeness) const {
	const int D = STRETCH_DECIMATE;
	const int cmpLen = STRETCH_CMP / D;
	const int lagMin = STRETCH_LAG_MIN / D;
	const int lagMax = STRETCH_LAG_MAX / D;
	const u32 frameMask = m_maxBufsize - 1;
	// Mono, decimated: the STRETCH_CMP frames up to the end of the cross-fade, and the longest lag before them.
	// Scaled to 11 bits, so that sums of products fit in 32 bits (and the compiler can use NEON for them).
	int wide[(STRETCH_LAG_MAX + STRETCH_CMP) / STRETCH_DECIMATE];
	s16 x[(STRETCH_LAG_MAX + STRETCH_CMP) / STRETCH_DECIMATE];
	const int total = lagMax + cmpLen;
	const u32 start = readFrame + fade - total * D;
	int peak = 1;
	for (int i = 0; i < total; i++) {
		int sum = 0;
		for (int j = 0; j < D; j++) {
			const u32 f = (start + i * D + j) & frameMask;
			sum += m_buffer[f * 2] + m_buffer[f * 2 + 1];
		}
		wide[i] = sum;
		peak = std::max(peak, abs(sum));
	}
	const int scale = (2047 << 12) / peak;   // peak is at most 2^18
	for (int i = 0; i < total; i++)
		x[i] = (s16)(((s64)wide[i] * scale) >> 12);

	auto product = [](const s16 *p, const s16 *q, int n) {
		int sum = 0;
		for (int i = 0; i < n; i++)
			sum += p[i] * q[i];
		return sum;
	};
	const s16 *ref = x + lagMax;
	const float refEnergy = (float)product(ref, ref, cmpLen) + 1.0f;
	int energy = product(ref - lagMin, ref - lagMin, cmpLen);
	float best = -2.0f;
	int bestLag = lagMin;
	for (int lag = lagMin; lag <= lagMax; lag++) {
		const s16 *cand = ref - lag;
		const float score = (float)product(ref, cand, cmpLen) / sqrtf(refEnergy * ((float)energy + 1.0f));
		if (score > best) {
			best = score;
			bestLag = lag;
		}
		// Slide the energy window one step back in time.
		if (lag < lagMax)
			energy += cand[-1] * cand[-1] - cand[cmpLen - 1] * cand[cmpLen - 1];
	}
	*likeness = std::max(best, 0.0f);
	// Refine to one frame at the full rate, on the part that is cross-faded.
	s64 bestDot = INT64_MIN;
	int fine = bestLag * D;
	for (int lag = bestLag * D - (D - 1); lag <= bestLag * D + (D - 1); lag++) {
		s64 dot = 0;
		for (int i = 0; i < fade; i++) {
			const u32 a = ((readFrame + i) & frameMask) * 2;
			const u32 b = ((readFrame + i - lag) & frameMask) * 2;
			dot += (s64)(m_buffer[a] + m_buffer[a + 1]) * (m_buffer[b] + m_buffer[b + 1]);
		}
		if (dot > bestDot) {
			bestDot = dot;
			fine = lag;
		}
	}
	return fine;
}

// Executed from sound stream thread, pulling sound out of the buffer.
unsigned int StereoResampler::Mix(short *samples, unsigned int numSamples, bool consider_framelimit, int sample_rate) {
	if (!samples)
		return 0;

	// The emulator thread only ever adds, so it's fine to work with the state from here on.
	const u32 INDEX_MASK = (m_maxBufsize * 2 - 1);
	u32 indexR = m_indexR.load();
	const u32 indexW = m_indexW.load();
	auto framesLeft = [&]() { return (int)(((indexW - indexR) & INDEX_MASK) / 2); };
	lastBufSize_ = framesLeft();

	// Drift prevention mechanism: keep the (lowpass filtered) buffer level around the target by adjusting the speed.
	// Note that the speed of adjustment here does not take the buffer size into
	// account. Since this is called once per "output frame", the frame size
	// will affect how fast this algorithm reacts, which can't be a good thing.
	m_numLeftI = ((float)lastBufSize_ + m_numLeftI * (CONTROL_AVG - 1.0f)) / CONTROL_AVG;
	float offset = (m_numLeftI - (float)m_targetBufsize) * CONTROL_FACTOR;
	if (offset > MAX_FREQ_SHIFT) offset = MAX_FREQ_SHIFT;
	if (offset < -MAX_FREQ_SHIFT) offset = -MAX_FREQ_SHIFT;
	output_sample_rate_ = (float)(m_input_sample_rate + offset);
	const u32 ratio = (u32)(65536.0 * output_sample_rate_ / (double)sample_rate);
	ratio_ = ratio;

	const bool stretch = g_Config.bAudioStretch && !PSP_CoreParameter().fastForward;
	if (!stretch) {
		fadeLeft_ = 0;
		muted_ = false;
		gain_ = 1.0f;
	}
	// By the clock, not by frames played: some outputs (Bluetooth) ask for 80 ms at once.
	const double now = time_now_d();
	if (indexW != lastIndexW_) {
		lastIndexW_ = indexW;
		lastNewTime_ = now;
	}
	if (stretch && now - lastMixTime_ > STRETCH_STOPPED) {
		// The screen was off, or the app in the background. What is left from before must not be heard: skip it, and wait for
		// a full target of new sound, so that the first jump back stays within that.
		indexR = indexW;
		muted_ = true;
		gain_ = 0.0f;
		fadeLeft_ = 0;
		restart_ = true;
	} else if (stretch && now - lastNewTime_ > STRETCH_STARVED) {
		muted_ = true;
	} else if (muted_ && framesLeft() >= (restart_ ? m_targetBufsize : m_targetBufsize / 2)) {
		muted_ = false;
		restart_ = false;
	}
	lastMixTime_ = now;

	int done = 0;
	while (done < (int)numSamples) {
		s16 *out = samples + done * 2;
		int run = (int)numSamples - done;
		if (muted_ && gain_ <= 0.0f) {
			memset(out, 0, run * 2 * sizeof(s16));
			break;
		}
		const int left = framesLeft();
		const int need = (int)(((u64)run * ratio + m_frac) >> 16) + FILTER_AHEAD + 1;
		const bool low = stretch && fadeLeft_ == 0 && left - need < STRETCH_LOW && left >= STRETCH_FADE_MIN + STRETCH_SPARE;
		const bool room = left + STRETCH_LAG_MAX + STRETCH_MARGIN < m_maxBufsize;
		if (low && room) {
			fadeLen_ = std::min(STRETCH_FADE, left - STRETCH_SPARE);
			fadeLeft_ = fadeLen_;
			fadeLag_ = FindStretchLag(indexR / 2, fadeLen_, &fadeLikeness_);
			indexR -= fadeLag_ * 2;
			stretchCount_++;
			continue;
		}

		// Up to where the buffer is empty, the cross-fade ends or the request is filled.
		if (low)
			run = std::min(run, (int)(((u64)(left - STRETCH_LOW) << 16) / ratio));   // a big request: play some first, to make room
		else if (left < need)
			run = left <= FILTER_AHEAD ? 0 : std::min(run, (int)((((u64)(left - FILTER_AHEAD) << 16) - m_frac + ratio - 1) / ratio));
		if (run <= 0) {
			// Ran out!
			if (!muted_)
				underrunCount_++;
			fadeLeft_ = 0;
			if (stretch) {
				// Let the last value die away.
				muted_ = true;
				const float gain = gain_;
				run = (int)numSamples - done;
				for (int i = 0; i < run; i++) {
					gain_ = std::max(gain_ - 1.0f / STRETCH_RAMP, 0.0f);
					const float g = gain > 0.0f ? gain_ / gain : 0.0f;
					out[i * 2] = (s16)((float)lastOut_[0] * g);
					out[i * 2 + 1] = (s16)((float)lastOut_[1] * g);
				}
				done += run;
				lastOut_[0] = samples[done * 2 - 2];
				lastOut_[1] = samples[done * 2 - 1];
				continue;
			}
			// Padding with the last value to reduce clicking
			for (int i = done; i < (int)numSamples; i++) {
				samples[i * 2] = lastOut_[0];
				samples[i * 2 + 1] = lastOut_[1];
			}
			break;
		}
		if (fadeLeft_ > 0) {
			// The place we jumped back to fades in, the one we left fades out.
			run = std::min(run, fadeLeft_);
			s16 old[STRETCH_FADE * 2];
			u32 oldIndex = indexR + fadeLag_ * 2;
			u32 oldFrac = m_frac;
			Render(old, run, oldIndex, oldFrac, ratio);
			Render(out, run, indexR, m_frac, ratio);
			for (int i = 0; i < run; i++) {
				const float t = ((float)(fadeLen_ - fadeLeft_ + i) + 0.5f) / (float)fadeLen_;
				// Keeps the loudness, whether the two are alike or not.
				const float g = 1.0f / sqrtf(1.0f - 2.0f * t * (1.0f - t) * (1.0f - fadeLikeness_));
				out[i * 2] = clamp_s16((int)(((1.0f - t) * old[i * 2] + t * out[i * 2]) * g));
				out[i * 2 + 1] = clamp_s16((int)(((1.0f - t) * old[i * 2 + 1] + t * out[i * 2 + 1]) * g));
			}
			fadeLeft_ -= run;
		} else {
			Render(out, run, indexR, m_frac, ratio);
		}
		if (muted_ || gain_ < 1.0f) {
			const float step = muted_ ? -1.0f / STRETCH_RAMP : 1.0f / STRETCH_RAMP;
			for (int i = 0; i < run; i++) {
				gain_ = std::min(std::max(gain_ + step, 0.0f), 1.0f);
				out[i * 2] = (s16)((float)out[i * 2] * gain_);
				out[i * 2 + 1] = (s16)((float)out[i * 2 + 1] * gain_);
			}
		}
		done += run;
		lastOut_[0] = samples[done * 2 - 2];
		lastOut_[1] = samples[done * 2 - 1];
		// Let's not count the underrun padding here.
		outputSampleCount_ += run;
	}

	// Flush cached variable
	m_indexR.store(indexR);

	return numSamples;
}

// Executes on the emulator thread, pushing sound into the buffer.
void StereoResampler::PushSamples(const s32 *samples, unsigned int numSamples, float multiplier) {
	inputSampleCount_ += numSamples;

	UpdateBufferSize();
	const int INDEX_MASK = (m_maxBufsize * 2 - 1);
	// Cache access in non-volatile variable
	// indexR isn't allowed to cache in the audio throttling loop as it
	// needs to get updates to not deadlock.
	u32 indexW = m_indexW.load();

	u32 cap = m_maxBufsize * 2;
	// If fast-forwarding, no need to fill up the entire buffer, just screws up timing after releasing the fast-forward button.
	if (PSP_CoreParameter().fastForward) {
		cap = m_targetBufsize * 2;
	}

	// Check if we have enough free space
	// indexW == m_indexR results in empty buffer, so indexR must always be smaller than indexW
	if (numSamples * 2 + ((indexW - m_indexR.load()) & INDEX_MASK) >= cap) {
		if (!PSP_CoreParameter().fastForward) {
			overrunCount_++;
		}
		// TODO: "Timestretch" by doing a windowed overlap with existing buffer content?
		return;
	}

	// 12-bit volume.
	int volume = (int)(multiplier * 4096.0f);

	// Check if we need to roll over to the start of the buffer during the copy.
	unsigned int indexW_left_samples = m_maxBufsize * 2 - (indexW & INDEX_MASK);
	if (numSamples * 2 > indexW_left_samples) {
		ClampBufferToS16WithVolume(&m_buffer[indexW & INDEX_MASK], samples, indexW_left_samples, volume);
		ClampBufferToS16WithVolume(&m_buffer[0], samples + indexW_left_samples, numSamples * 2 - indexW_left_samples, volume);
	} else {
		ClampBufferToS16WithVolume(&m_buffer[indexW & INDEX_MASK], samples, numSamples * 2, volume);
	}

	m_indexW += numSamples * 2;
	lastPushSize_ = numSamples;
}

void StereoResampler::GetAudioDebugStats(char *buf, size_t bufSize) {
	double elapsed = time_now_d() - startTime_;

	double effective_input_sample_rate = (double)inputSampleCount_ / elapsed;
	double effective_output_sample_rate = (double)outputSampleCount_ / elapsed;
	snprintf(buf, bufSize,
		"Audio buffer: %d/%d (target: %d)\n"
		"Filtered: %0.2f\n"
		"Underruns: %d\n"
		"Overruns: %d\n"
		"Stretched: %d\n"
		"Sample rate: %d (input: %d)\n"
		"Effective input sample rate: %0.2f\n"
		"Effective output sample rate: %0.2f\n"
		"Push size: %d\n"
		"Ratio: %0.6f\n",
		lastBufSize_,
		m_maxBufsize,
		m_targetBufsize,
		m_numLeftI,
		underrunCountTotal_,
		overrunCountTotal_,
		stretchCount_,
		(int)output_sample_rate_,
		m_input_sample_rate,
		effective_input_sample_rate,
		effective_output_sample_rate,
		lastPushSize_,
		(float)ratio_ / 65536.0f);
	underrunCountTotal_ += underrunCount_;
	overrunCountTotal_ += overrunCount_;
	underrunCount_ = 0;
	overrunCount_ = 0;

	// Use this to remove the bias from the startup.
	// if (elapsed > 3.0) {
		//ResetStatCounters();
	// }
}

void StereoResampler::ResetStatCounters() {
	underrunCount_ = 0;
	overrunCount_ = 0;
	underrunCountTotal_ = 0;
	overrunCountTotal_ = 0;
	inputSampleCount_ = 0;
	outputSampleCount_ = 0;
	startTime_ = time_now_d();
}
