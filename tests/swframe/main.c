/* One short sequence from the software present path.
 * No BIOS, no game image, no display: two solid rectangles go through
 * GSDeviceSW, and the frontend callback must be handed each frame's
 * width, height, and a buffer of that picture. A zero-size or null
 * buffer fails, and so does a buffer whose pixels are not the colour
 * that was presented (PS2 ABGR in the texture, XRGB8888 to the frontend). */

#include <stdio.h>
#include <string.h>

#include "GS/Renderers/SW/GSDeviceSW.h"
#include "GS/Renderers/SW/GSTextureSW.h"

/* PS2 ABGR (R in byte 0) and the XRGB8888 the present conversion writes. */
#define SWFRAME_RED_ABGR   0x000000FFu
#define SWFRAME_RED_XRGB   0xFFFF0000u
#define SWFRAME_GREEN_ABGR 0x0000FF00u
#define SWFRAME_GREEN_XRGB 0xFF00FF00u

static unsigned s_width;
static unsigned s_height;
static size_t   s_pitch;
static int      s_calls;
static int      s_empty;
static u32      s_filled;
static u32      s_bad;
static u32      s_expect;

static void swframe_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}

/* No frontend framebuffer: the device allocates the frame itself. */
static bool swframe_env(unsigned cmd, void* data)
{
	(void)cmd;
	(void)data;
	return false;
}

static void swframe_video(const void* data, unsigned width, unsigned height, size_t pitch)
{
	const u8* base;
	unsigned y, x;

	s_calls++;
	s_width  = width;
	s_height = height;
	s_pitch  = pitch;
	s_filled = 0;
	s_bad    = 0;
	if (!data || width == 0 || height == 0 || pitch < (size_t)width * 4u)
	{
		s_empty = 1;
		return;
	}
	s_empty = 0;
	base = (const u8*)data;
	for (y = 0; y < height; y++)
	{
		const u8* row = base + (size_t)y * pitch;
		for (x = 0; x < width; x++)
		{
			u32 px;
			memcpy(&px, row + (size_t)x * 4u, 4);
			if (px != 0)
				s_filled++;
			if (px != s_expect)
				s_bad++;
		}
	}
}

retro_log_printf_t    log_cb      = swframe_log;
retro_environment_t   environ_cb  = swframe_env;
retro_video_refresh_t video_cb    = swframe_video;

void gs_device_init(gs_device* dev) { (void)dev; }
void gs_device_deinit(gs_device* dev) { (void)dev; }
void gs_device_acquire_window(gs_device* dev) { (void)dev; }
void gs_device_destroy_base(gs_device* dev) { (void)dev; }
void gs_device_features_init(gs_device_features* features) { (void)features; }

static int swframe_present(gs_device* dev, int width, int height, u32 abgr, u32 xrgb)
{
	const struct gs_device_ops* ops = &gs_device_sw_ops;
	gs_texture* tex;
	gs_texture_sw* sw;
	gs_rectf src, dst;
	int began;
	int y, x;

	s_expect = xrgb;
	s_calls  = 0;
	s_empty  = 1;
	s_filled = 0;
	s_bad    = 0;
	s_width  = 0;
	s_height = 0;
	s_pitch  = 0;

	tex = gs_texture_sw_create(GS_TEXTYPE_RENDER_TARGET, width, height, GS_TEX_COLOR);
	if (!tex)
	{
		printf("swframe: texture alloc failed\n");
		return 1;
	}
	sw = (gs_texture_sw*)tex;
	if (!sw->data)
	{
		printf("swframe: texture has no texels\n");
		tex->m_ops->free(tex);
		return 1;
	}
	for (y = 0; y < height; y++)
	{
		u8* row = sw->data + (size_t)y * (size_t)sw->pitch;
		for (x = 0; x < width; x++)
			memcpy(row + (size_t)x * 4u, &abgr, 4);
	}

	src.x = 0.0f;
	src.y = 0.0f;
	src.z = 1.0f;
	src.w = 1.0f;
	dst.x = 0.0f;
	dst.y = 0.0f;
	dst.z = (float)width;
	dst.w = (float)height;

	began = ops->begin_present(dev, false);
	ops->present_rect(dev, tex, &src, NULL, &dst);
	ops->end_present(dev);
	tex->m_ops->free(tex);

	if (began != GS_PRESENT_OK || s_calls != 1 || s_empty
		|| s_width != (unsigned)width || s_height != (unsigned)height
		|| s_filled == 0 || s_bad != 0)
	{
		printf("swframe: FAIL %dx%d began %d calls %d empty %d got %ux%u pitch %u filled %u bad %u\n",
			width, height, began, s_calls, s_empty, s_width, s_height,
			(unsigned)s_pitch, (unsigned)s_filled, (unsigned)s_bad);
		return 1;
	}
	printf("swframe: %ux%u pitch %u, %u pixels, buffer non-empty (0x%08x)\n",
		s_width, s_height, (unsigned)s_pitch, (unsigned)s_filled, (unsigned)xrgb);
	return 0;
}

int main(void)
{
	gs_device* dev = gs_device_new_sw();
	int failed;

	if (!dev)
	{
		printf("swframe: device alloc failed\n");
		return 1;
	}
	failed = swframe_present(dev, 64, 48, SWFRAME_RED_ABGR, SWFRAME_RED_XRGB);
	if (!failed)
		failed = swframe_present(dev, 32, 16, SWFRAME_GREEN_ABGR, SWFRAME_GREEN_XRGB);
	dev->m_ops->free(dev);
	return failed;
}
