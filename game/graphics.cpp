#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <ctype.h>
#include <string>

#include "graphics.h"
#include "log.h"

Scene2D::Scene2D(int w, int h, int pixelDepth)
{
	this->width = w;
	this->height = h;
	this->depth = pixelDepth;
	
	this->frameBufferSize = this->width * this->height * this->depth;
}

bool Scene2D::Init(size_t memSize, int numFrameBuffers)
{
	int rc;
	
	this->video = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
	this->videoMem = NULL;

	if (this->video < 0)
	{
		DEBUGLOG << "Failed to open a video out handle: " << std::string(strerror(errno));
		return false;
	}
	
#ifdef GRAPHICS_USES_FONT
	// Load freetype
	rc = sceSysmoduleLoadModule(ORBIS_SYSMODULE_FREETYPE_OL);

	if (rc < 0)
	{
		DEBUGLOG << "Failed to load freetype: " << std::string(strerror(errno));
		return false;
	}

	// Initialize freetype
	rc = FT_Init_FreeType(&this->ftLib);

	if (rc != 0)
	{
		DEBUGLOG << "Failed to initialize freetype: " << std::string(strerror(errno));
		return false;
	}
#endif
	
	if(!initFlipQueue())
	{
		DEBUGLOG << "Failed to initialize flip queue: " << std::string(strerror(errno));
		return false;
	}
	
	if(!allocateVideoMem(memSize, 0x200000))
	{
		DEBUGLOG << "Failed to allocate video memory: " << std::string(strerror(errno));
		return false;
	}
	
	if(!allocateFrameBuffers(numFrameBuffers))
	{
		DEBUGLOG << "Failed to allocate frame buffers: " << std::string(strerror(errno));
		return false;
	}
	
	sceVideoOutSetFlipRate(this->video, 0);
	return true;
}

bool Scene2D::initFlipQueue()
{
	int rc = sceKernelCreateEqueue(&flipQueue, "homebrew flip queue");
	
	if(rc < 0)
		return false;
		
	sceVideoOutAddFlipEvent(flipQueue, this->video, 0);
	return true;
}

bool Scene2D::allocateFrameBuffers(int num)
{
	// Allocate frame buffers array
	this->frameBuffers = new char*[num];
	
	// Set the display buffers
	for(int i = 0; i < num; i++)
		this->frameBuffers[i] = this->allocateDisplayMem(frameBufferSize);

	// Set SRGB pixel format
	sceVideoOutSetBufferAttribute(&this->attr, 0x80000000, 1, 0, this->width, this->height, this->width);
	
	// Register the buffers to the video handle
	return (sceVideoOutRegisterBuffers(this->video, 0, (void **)this->frameBuffers, num, &this->attr) == 0);
}

char *Scene2D::allocateDisplayMem(size_t size)
{
	// Essentially just bump allocation
	char *allocatedPtr = (char *)videoMemSP;
	videoMemSP += size;

	return allocatedPtr;
}

bool Scene2D::allocateVideoMem(size_t size, int alignment)
{
	int rc;
	
	// Align the allocation size
	this->directMemAllocationSize = (size + alignment - 1) / alignment * alignment;
	
	// Allocate memory for display buffer
	rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), this->directMemAllocationSize, alignment, 3, &this->directMemOff);
	
	if(rc < 0)
	{
		this->directMemAllocationSize = 0;
		return false;
	}
	
	// Map the direct memory
	rc = sceKernelMapDirectMemory(&this->videoMem, this->directMemAllocationSize, 0x33, 0, this->directMemOff, alignment);
	
	if(rc < 0)
	{
		sceKernelReleaseDirectMemory(this->directMemOff, this->directMemAllocationSize);
		
		this->directMemOff = 0;
		this->directMemAllocationSize = 0;
		
		return false;
	}
	
	// Set the stack pointer to the beginning of the buffer
	this->videoMemSP = (uintptr_t)this->videoMem;
	return true;
}

void Scene2D::deallocateVideoMem()
{
	// Free the direct memory
	sceKernelReleaseDirectMemory(this->directMemOff, this->directMemAllocationSize);
	
	// Zero out meta data
	this->videoMem = 0;
	this->videoMemSP = 0;
	this->directMemOff = 0;
	this->directMemAllocationSize = 0;
	
	// Free the frame buffer array
	delete this->frameBuffers;
	this->frameBuffers = 0;
}

void Scene2D::SetActiveFrameBuffer(int index)
{
	this->activeFrameBufferIdx = index;
}

void Scene2D::SubmitFlip(int frameID)
{
	sceVideoOutSubmitFlip(this->video, this->activeFrameBufferIdx, ORBIS_VIDEO_OUT_FLIP_VSYNC, frameID);
}

void Scene2D::FrameWait(int frameID)
{
	OrbisKernelEvent evt;
	int count;
	
	// If the video handle is not initialized, bail out. This is mostly a failsafe, this should never happen.
	if(this->video == 0)
		return;
		
	for(;;)
	{
		OrbisVideoOutFlipStatus flipStatus;
		
		// Get the flip status and check the arg for the given frame ID
		sceVideoOutGetFlipStatus(video, &flipStatus);
		
		if(flipStatus.flipArg == frameID)
			break;
			
		// Wait on next flip event
		if(sceKernelWaitEqueue(this->flipQueue, &evt, 1, &count, 0) != 0)
			break;
	}
}

void Scene2D::FrameBufferSwap()
{
	// Swap the frame buffer for some perf
	this->activeFrameBufferIdx = (this->activeFrameBufferIdx + 1) % 2;
}

void Scene2D::FrameBufferClear()
{
	// Clear the screen with a white frame buffer
	Color blank = { 255, 255, 255 };
	FrameBufferFill(blank);
}

#ifdef GRAPHICS_USES_FONT
bool Scene2D::InitFont(FT_Face *face, const char *fontPath, int fontSize)
{
	int rc;
	
	rc = FT_New_Face(this->ftLib, fontPath, 0, face);
	
	if(rc < 0)
		return false;

	rc = FT_Set_Pixel_Sizes(*face, 0, fontSize);
	
	if(rc < 0)
		return false;
	
	return true;
}
#endif

void Scene2D::FrameBufferFill(Color color)
{
	DrawRectangle(0, 0, this->width, this->height, color);
}

void Scene2D::DrawPixel(int x, int y, Color color)
{
	// Get pixel location based on pitch
	int pixel = (y * this->width) + x;
	
	// Encode to 24-bit color
	uint32_t encodedColor = 0x80000000 + (color.r << 16) + (color.g << 8) + color.b;
	
	// Draw to the frame buffer
	((uint32_t *)this->frameBuffers[this->activeFrameBufferIdx])[pixel] = encodedColor;
}

void Scene2D::DrawRectangle(int x, int y, int w, int h, Color color)
{
	// Clip to the frame so callers cannot write outside the buffer.
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > this->width) w = this->width - x;
	if (y + h > this->height) h = this->height - y;
	if (w <= 0 || h <= 0)
		return;

	uint32_t encodedColor = 0x80000000 + (color.r << 16) + (color.g << 8) + color.b;
	uint32_t *fb = (uint32_t *)this->frameBuffers[this->activeFrameBufferIdx];

	for (int yPos = y; yPos < y + h; yPos++)
	{
		uint32_t *row = fb + (yPos * this->width) + x;
		for (int i = 0; i < w; i++)
			row[i] = encodedColor;
	}
}

void Scene2D::BlendPixel(int x, int y, Color color, int a)
{
	if (x < 0 || y < 0 || x >= this->width || y >= this->height || a <= 0)
		return;
	uint32_t *p = (uint32_t *)this->frameBuffers[this->activeFrameBufferIdx] + y * this->width + x;
	if (a >= 255)
	{
		*p = 0x80000000u | ((uint32_t)color.r << 16) | ((uint32_t)color.g << 8) | color.b;
		return;
	}
	uint32_t d = *p;
	uint32_t dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
	uint32_t r = (dr * (255 - a) + color.r * a) / 255, g = (dg * (255 - a) + color.g * a) / 255, b = (db * (255 - a) + color.b * a) / 255;
	*p = 0x80000000u | (r << 16) | (g << 8) | b;
}

void Scene2D::BlendRectangle(int x, int y, int w, int h, Color color, int a)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > this->width) w = this->width - x;
	if (y + h > this->height) h = this->height - y;
	if (w <= 0 || h <= 0 || a <= 0)
		return;
	if (a >= 255) { DrawRectangle(x, y, w, h, color); return; }
	uint32_t *fb = (uint32_t *)this->frameBuffers[this->activeFrameBufferIdx];
	uint32_t ia = 255 - a, cr = color.r * a, cg = color.g * a, cb = color.b * a;
	for (int yy = y; yy < y + h; yy++)
	{
		uint32_t *row = fb + yy * this->width + x;
		for (int i = 0; i < w; i++)
		{
			uint32_t d = row[i];
			uint32_t r = (((d >> 16) & 255) * ia + cr) / 255, g = (((d >> 8) & 255) * ia + cg) / 255, b = ((d & 255) * ia + cb) / 255;
			row[i] = 0x80000000u | (r << 16) | (g << 8) | b;
		}
	}
}

void Scene2D::BlitScaled(const uint32_t *src, int sw, int sh, int scale)
{
	if (scale < 1 || sw * scale > this->width || sh * scale > this->height)
		return;

	uint32_t *fb = (uint32_t *)this->frameBuffers[this->activeFrameBufferIdx];

	for (int y = 0; y < sh; y++)
	{
		uint32_t *row0 = fb + (y * scale) * this->width;
		const uint32_t *in = src + y * sw;

		for (int x = 0; x < sw; x++)
		{
			uint32_t v = in[x];
			for (int k = 0; k < scale; k++)
				row0[x * scale + k] = v;
		}

		for (int r = 1; r < scale; r++)
			memcpy(row0 + r * this->width, row0, sizeof(uint32_t) * sw * scale);
	}
}

// Smooth (bilinear) upscale by an integer factor. Avoids the blocky look of simply repeating pixels.
static inline uint32_t lerpPx(uint32_t a, uint32_t b, uint32_t w) // w = 0..256 weight of b
{
	uint32_t rb = ((((a & 0x00FF00FFu) * (256u - w)) + ((b & 0x00FF00FFu) * w)) >> 8) & 0x00FF00FFu;
	uint32_t g = ((((a & 0x0000FF00u) * (256u - w)) + ((b & 0x0000FF00u) * w)) >> 8) & 0x0000FF00u;
	return 0x80000000u | rb | g;
}

void Scene2D::BlitSmooth(const uint32_t *src, int sw, int sh, int scale)
{
	if (scale < 1 || sw * scale > this->width || sh * scale > this->height)
		return;

	static uint32_t *hbuf = nullptr;
	static int hcap = 0;
	int dw = sw * scale, dh = sh * scale;
	if (hcap < dw * sh)
	{
		free(hbuf);
		hbuf = (uint32_t *)malloc(sizeof(uint32_t) * dw * sh);
		hcap = hbuf ? dw * sh : 0;
		if (!hbuf) return;
	}
	uint32_t *fb = (uint32_t *)this->frameBuffers[this->activeFrameBufferIdx];

	// Per sub-pixel phase: which neighbour to blend with and how much.
	int nb[8], wt[8];
	for (int k = 0; k < scale && k < 8; k++)
	{
		float pos = (k + 0.5f) / scale - 0.5f;
		nb[k] = pos < 0 ? -1 : 1;
		wt[k] = (int)((pos < 0 ? -pos : pos) * 256.0f);
	}

	// Horizontal pass into hbuf.
	for (int y = 0; y < sh; y++)
	{
		const uint32_t *in = src + y * sw;
		uint32_t *out = hbuf + y * dw;
		for (int x = 0; x < sw; x++)
		{
			uint32_t c = in[x];
			for (int k = 0; k < scale; k++)
			{
				int xn = x + nb[k];
				if (xn < 0) xn = 0;
				if (xn >= sw) xn = sw - 1;
				out[x * scale + k] = lerpPx(c, in[xn], wt[k]);
			}
		}
	}
	// Vertical pass straight into the frame buffer.
	for (int y = 0; y < sh; y++)
		for (int k = 0; k < scale; k++)
		{
			int yn = y + nb[k];
			if (yn < 0) yn = 0;
			if (yn >= sh) yn = sh - 1;
			const uint32_t *r0 = hbuf + y * dw, *r1 = hbuf + yn * dw;
			uint32_t *dst = fb + (y * scale + k) * this->width;
			int w = wt[k];
			for (int x = 0; x < dw; x++) dst[x] = lerpPx(r0[x], r1[x], w);
		}
}
