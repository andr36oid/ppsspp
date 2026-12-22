#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"

struct DepthScreenVertex {
	int x;
	int y;
	int z;
};

// X11.h, sigh.
#ifdef Always
#undef Always
#endif

// We only need to support these three modes.
enum class ZCompareMode : u8 {
	Greater,  // Most common
	Less,  // Less common
	Always,  // Mostly used for clears
};

struct DepthScissor {
	u16 x1;
	u16 y1;
	u16 x2;
	u16 y2;

	DepthScissor Tile(int tile, int numTiles) const;
};

struct DepthDraw {
	u32 depthAddr;
	u16 depthStride;
	u8 cullMode;
	GEPrimitiveType prim;
	ZCompareMode compareMode;
	bool cullEnabled;
	DepthScissor scissor;
	int vertexOffset;
	int indexOffset;
	int vertexCount;  // Number of indices, really.
	int numVertices;
};

// Specialized, very limited depth-only rasterizer.
// Meant to run in parallel with hardware rendering, in games that read back the depth buffer
// for effects like lens flare.
// So, we can be quite inaccurate without any issues, and skip a lot of functionality.

struct TransformedVertex;

// Counters for the debug overlay. The raster thread keeps its own, they are added to gpuStats when the GE side waits.
struct DepthRasterStats {
	int prims;
	int noPixels;
	int tooSmall;
	int earlySize;
	int zCulled;
	int boxCulled;
	double msPrepare;
	double msCull;
	double msRasterize;

	void MoveToGPUStats();
};

enum {
	// Triangles are clipped and rasterized in chunks of this many screen vertices (a multiple of 24: four triangles,
	// twice when both sides are drawn), so that the screen vertices stay in the L1 cache.
	DEPTH_SCREENVERTS_CHUNK = 24 * 32,
};

struct DepthScreenVerts {
	alignas(16) int x[DEPTH_SCREENVERTS_CHUNK];
	alignas(16) int y[DEPTH_SCREENVERTS_CHUNK];
	alignas(16) float z[DEPTH_SCREENVERTS_CHUNK];
};

void DecodeAndTransformForDepthRaster(float *dest, const float *worldviewproj, const void *vertexData, int indexLowerBound, int indexUpperBound, int vertexStride, int offset, u32 vertTypeID);
void TransformPredecodedForDepthRaster(float *dest, const float *worldviewproj, const void *decodedVertexData, int vertexStride, int offset, int count);
void ConvertPredecodedThroughForDepthRaster(float *dest, const void *decodedVertexData, int vertexStride, int offset, int count);

// Projects (in place), clips and rasterizes one queued draw.
void DepthRasterDraw(uint16_t *depth, float *transformed, const uint16_t *indices, const DepthDraw &draw, bool lowQ, DepthScreenVerts *screen, DepthRasterStats *stats, bool collectTimes);

// The depth raster on a thread of its own (compat flag SoftwareRasterDepthThread, setting DepthRasterThread).
//
// The GE side (the emulation thread, or the GE thread when that is on; never both at a time) queues draws, and the
// thread draws them while the GE side goes on. Before anything looks at the depth buffer, the GE side waits until
// everything queued is drawn: where the synchronous raster would have drawn its queue (END, DrawSync, ListSync, block
// transfers, copies and readbacks, display), and where the emulator itself reads or writes memory that is being drawn
// to. So what a game finds in the depth buffer after the GE has reported anything is the same as with the synchronous
// raster. One that looks earlier than that would see a half drawn buffer, like on the PSP.
//
// Waiting never depends on the thread being there: what it has not begun with when the GE side has to wait, the GE side
// draws itself (see WaitFor).
//
// Vertices and indices in PSP memory are queued as pointers and read by the thread. The PSP's GE does the same: a game
// may not touch them until the GE has reported that it is done with them, and every such report waits here.
class DepthRasterThread {
public:
	struct Verts {
		const void *verts;
		u16 lowerBound;
		u16 upperBound;
	};
	struct Inds {
		const void *inds;
		u32 vertexCount;
		int indexOffset;
		u8 indexType;
		u8 prim;
		bool clockwise;
	};
	struct Job {
		DepthDraw draw;
		// True: the vertices and indices are in PSP memory, see verts and inds of the batch.
		// False: draw.vertexOffset and draw.indexOffset are positions in transformed and indices of the batch.
		bool raw;
		// Vertices were left out because there were too many, so indices may point anywhere.
		bool anyIndex;
		int firstVerts;
		int numVerts;
		int firstInds;
		int numInds;
		int vertexStride;
		int posOffset;
		u32 vertTypeID;
		float worldviewproj[16];
	};
	struct Batch {
		std::vector<Job> jobs;
		std::vector<Verts> verts;
		std::vector<Inds> inds;
		std::vector<float> transformed;
		std::vector<uint16_t> indices;
		int work = 0;  // Indices to go through.
		bool lowQ = false;
		bool collectTimes = false;

		void Clear();
	};

	DepthRasterThread();
	~DepthRasterThread();

	// GE side, all of it.

	// Returns the batch to add a draw to: the data and one job. Then call Added. The draws before it may go to the
	// thread here, the new one stays with the GE side until the next call.
	Batch &Add(bool lowQ, bool collectTimes);
	void Added();

	// Draws that the thread doesn't have yet no longer refer to PSP memory on return.
	void Detach();
	// Everything queued is drawn on return.
	void Wait();
	// Before the GE side itself reads or writes PSP memory: waits if queued draws write there.
	void BeforeAccess(u32 addr, u32 bytes) {
		if (writesFrom_ < writesTo_)
			WaitIfOverlapping(addr, bytes);
	}

private:
	enum {
		NUM_BATCHES = 32,
		PUBLISH_WORK = 1500,  // A wake-up costs about as much as drawing this many indices, so don't hand over less.
		SPIN_US = 60,
		CHECK_MS = 2,
	};

	Batch &Current() { return batches_[submitted_.load(std::memory_order_relaxed) % NUM_BATCHES]; }
	void Run();
	bool Take(u32 *number);
	void Draw(Batch &batch);
	void Publish();
	void WaitFor(u32 count);
	void WaitIfOverlapping(u32 addr, u32 bytes);

	Batch batches_[NUM_BATCHES];
	// The counters are only written with lock_ held.
	std::atomic<u32> submitted_{0};  // Batches handed over by the GE side.
	std::atomic<u32> completed_{0};  // Batches that are drawn.
	u32 taken_ = 0;  // Batches that somebody has begun with. Batches are drawn one after the other, see Take.

	// VRAM offsets that the draws queued since the last wait write to. GE side only.
	u32 writesFrom_ = 0xFFFFFFFF;
	u32 writesTo_ = 0;

	std::mutex lock_;
	std::condition_variable workCv_;
	std::condition_variable doneCv_;
	bool threadSleeping_ = false;
	bool geSleeping_ = false;
	u32 geWaitsFor_ = 0;
	bool quit_ = false;

	// Used by whoever draws: the thread, or the GE side while the thread does not.
	float *transformed_;
	uint16_t *indices_;
	DepthScreenVerts screen_;
	DepthRasterStats stats_{};

	std::thread thread_;
};
