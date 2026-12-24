// SPDX-License-Identifier: GPL-2.0-only
/*
 * Overlay plane of the Verisilicon DC8200: shows YUV pictures as video decoders make them,
 * with colour conversion and scaling done by the display controller.
 *
 * Register use based on vs_dc_hw.c, which is:
 *   Copyright (C) 2020 VeriSilicon Holdings Co., Ltd.
 */

#include <linux/regmap.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_color_mgmt.h>
#include <drm/drm_crtc.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_plane.h>
#include <drm/drm_print.h>
#include <drm/drm_property.h>

#include "vs_crtc.h"
#include "vs_dc.h"
#include "vs_overlay_plane_regs.h"
#include "vs_plane.h"
#include "vs_primary_plane_regs.h"

/*
 * Source size / destination size, 16.16 fixed point. StarFive's driver allows enlarging up to
 * 3 times and shrinking up to 10 times; on the JH7110, enlarging 4 times and shrinking 15 times
 * were checked to show the picture correctly, without underflows.
 */
#define VSDC_OVL_MIN_SCALE	(DRM_PLANE_NO_SCALING / 4)
#define VSDC_OVL_MAX_SCALE	(DRM_PLANE_NO_SCALING * 15)

/*
 * The layers are numbered over both outputs: 0 and 1 belong to the first one, 2 and 3 to the
 * second one. Only the first of each pair can scale.
 */
static unsigned int vs_overlay_layer(unsigned int output)
{
	return output * 2;
}

/*
 * YUV to RGB, for components widened to 10 bits: c[] are the 9 matrix coefficients in 1/1024,
 * d[] the 3 offsets in the same unit, followed by the range Y and UV are limited to.
 */
struct vs_yuv2rgb {
	s16 c[9];
	s32 d[3];
	u16 y_min, y_max;
	u16 uv_min, uv_max;
};

static const struct vs_yuv2rgb vs_yuv2rgb_limited[] = {
	[DRM_COLOR_YCBCR_BT601] = {
		{ 1196, 0, 1640, 1196, -404, -836, 1196, 2076, 0 },
		{ -916224, 558336, -1139456 }, 64, 940, 64, 960
	},
	[DRM_COLOR_YCBCR_BT709] = {
		{ 1196, 0, 1844, 1196, -220, -548, 1196, 2172, 0 },
		{ -1020672, 316672, -1188608 }, 64, 940, 64, 960
	},
	[DRM_COLOR_YCBCR_BT2020] = {
		{ 1196, 0, 1724, 1196, -192, -668, 1196, 2200, 0 },
		{ -959232, 363776, -1202944 }, 64, 940, 64, 960
	},
};

static const struct vs_yuv2rgb vs_yuv2rgb_full[] = {
	[DRM_COLOR_YCBCR_BT601] = {
		{ 1024, 0, 1436, 1024, -352, -731, 1024, 1815, 0 },
		{ -735232, 554496, -929280 }, 0, 1023, 0, 1023
	},
	[DRM_COLOR_YCBCR_BT709] = {
		{ 1024, 0, 1613, 1024, -192, -479, 1024, 1900, 0 },
		{ -825856, 343552, -972800 }, 0, 1023, 0, 1023
	},
	[DRM_COLOR_YCBCR_BT2020] = {
		{ 1024, 0, 1510, 1024, -169, -585, 1024, 1927, 0 },
		{ -773120, 386048, -986624 }, 0, 1023, 0, 1023
	},
};

/*
 * Scaler filter of the vendor's driver: 17 phases of 9 taps, in 1/16384, two to a register
 * write. Only the two middle taps are used.
 */
#define VSDC_FILTER_PHASES	17
#define VSDC_FILTER_TAPS	9

static const u16 vs_filter_weight[VSDC_FILTER_PHASES] = {
	0x2000, 0x1c03, 0x181f, 0x1468, 0x10f0, 0x0dc7, 0x0af5, 0x087f, 0x0666,
	0x04a7, 0x033c, 0x021f, 0x0147, 0x00ad, 0x0048, 0x0011, 0x0000,
};

static u16 vs_filter_coef(unsigned int i)
{
	unsigned int phase = i / VSDC_FILTER_TAPS;

	if (phase >= VSDC_FILTER_PHASES)
		return 0;

	switch (i % VSDC_FILTER_TAPS) {
	case VSDC_FILTER_TAPS / 2 - 1:
		return vs_filter_weight[phase];
	case VSDC_FILTER_TAPS / 2:
		return 0x4000 - vs_filter_weight[phase];
	default:
		return 0;
	}
}

static void vs_overlay_load_filter(struct vs_dc *dc, unsigned int layer)
{
	unsigned int i;
	u32 val;

	regmap_write(dc->regs, VSDC_OVL_SCALE_CONFIG(layer),
		     VSDC_OVL_SCALE_CONFIG_TAPS_DEFAULT);
	regmap_write(dc->regs, VSDC_OVL_INIT_OFFSET(layer),
		     VSDC_OVL_INIT_OFFSET_DEFAULT);

	/* The index goes up by itself with every write */
	regmap_write(dc->regs, VSDC_OVL_H_FILTER_COEF_INDEX(layer), 0);
	regmap_write(dc->regs, VSDC_OVL_V_FILTER_COEF_INDEX(layer), 0);
	for (i = 0; i < VSDC_FILTER_PHASES * VSDC_FILTER_TAPS; i += 2) {
		val = vs_filter_coef(i) | (u32)vs_filter_coef(i + 1) << 16;
		regmap_write(dc->regs, VSDC_OVL_H_FILTER_COEF_DATA(layer), val);
		regmap_write(dc->regs, VSDC_OVL_V_FILTER_COEF_DATA(layer), val);
	}
}

static void vs_overlay_load_yuv2rgb(struct vs_dc *dc, unsigned int layer,
				    const struct vs_yuv2rgb *m)
{
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEF0(layer),
		     (u16)m->c[0] | (u32)(u16)m->c[1] << 16);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEF1(layer),
		     (u16)m->c[2] | (u32)(u16)m->c[3] << 16);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEF2(layer),
		     (u16)m->c[4] | (u32)(u16)m->c[5] << 16);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEF3(layer),
		     (u16)m->c[6] | (u32)(u16)m->c[7] << 16);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEF4(layer), (u16)m->c[8]);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEFD0(layer), m->d[0]);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEFD1(layer), m->d[1]);
	regmap_write(dc->regs, VSDC_OVL_YUV2RGB_COEFD2(layer), m->d[2]);
	regmap_write(dc->regs, VSDC_OVL_Y_CLAMP_BOUND(layer),
		     VSDC_MAKE_CLAMP_BOUND(m->y_min, m->y_max));
	regmap_write(dc->regs, VSDC_OVL_UV_CLAMP_BOUND(layer),
		     VSDC_MAKE_CLAMP_BOUND(m->uv_min, m->uv_max));
}

static int vs_overlay_plane_atomic_check(struct drm_plane *plane,
					 struct drm_atomic_commit *state)
{
	struct drm_plane_state *new_plane_state = drm_atomic_get_new_plane_state(state,
										 plane);
	struct vs_plane_state *new_vs_plane_state = to_vs_plane_state(new_plane_state);
	struct drm_crtc *crtc = new_plane_state->crtc;
	struct drm_crtc_state *crtc_state = NULL;
	int ret;

	if (crtc)
		crtc_state = drm_atomic_get_new_crtc_state(state, crtc);

	ret = drm_atomic_helper_check_plane_state(new_plane_state, crtc_state,
						  VSDC_OVL_MIN_SCALE,
						  VSDC_OVL_MAX_SCALE,
						  true, true);
	if (ret)
		return ret;

	if (!new_plane_state->visible)
		return 0;

	return drm_format_to_vs_format(new_plane_state->fb->format->format,
				       &new_vs_plane_state->format);
}

/*
 * With a colour key, the primary plane goes on top and is transparent where it has exactly that
 * colour. A window system paints the video's area with the key, so other windows and menus in
 * front of the video stay in front.
 */
static void vs_overlay_set_colorkey(struct vs_dc *dc, unsigned int output, u32 colorkey)
{
	bool enable = colorkey & VSDC_COLORKEY_EN;

	regmap_clear_bits(dc->regs, VSDC_FB_CONFIG_EX(output), VSDC_FB_CONFIG_EX_COMMIT);

	if (enable) {
		regmap_write(dc->regs, VSDC_FB_COLOR_KEY(output),
			     colorkey & VSDC_COLORKEY_RGB_MASK);
		regmap_write(dc->regs, VSDC_FB_COLOR_KEY_HIGH(output),
			     colorkey & VSDC_COLORKEY_RGB_MASK);
	}
	regmap_update_bits(dc->regs, VSDC_FB_CONFIG(output), VSDC_FB_CONFIG_KEY_MASK,
			   enable ? VSDC_FB_CONFIG_KEY_EN : 0);
	regmap_update_bits(dc->regs, VSDC_FB_CONFIG_EX(output),
			   VSDC_FB_CONFIG_EX_ZPOS_MASK,
			   VSDC_FB_CONFIG_EX_ZPOS(enable ? 1 : 0));

	regmap_set_bits(dc->regs, VSDC_FB_CONFIG_EX(output), VSDC_FB_CONFIG_EX_COMMIT);
}

static void vs_overlay_plane_atomic_disable(struct drm_plane *plane,
					    struct drm_atomic_commit *atomic_state)
{
	struct drm_plane_state *old_state = drm_atomic_get_old_plane_state(atomic_state,
									   plane);
	struct drm_crtc *crtc = old_state->crtc;
	struct vs_crtc *vcrtc;
	unsigned int layer;
	struct vs_dc *dc;

	if (!crtc)
		return;

	vcrtc = drm_crtc_to_vs_crtc(crtc);
	layer = vs_overlay_layer(vcrtc->id);
	dc = vcrtc->dc;

	regmap_update_bits(dc->regs, VSDC_OVL_CONFIG(layer),
			   VSDC_OVL_CONFIG_FB_EN | VSDC_OVL_CONFIG_COMMIT, 0);
	regmap_set_bits(dc->regs, VSDC_OVL_CONFIG(layer), VSDC_OVL_CONFIG_COMMIT);

	if (to_vs_plane_state(old_state)->colorkey & VSDC_COLORKEY_EN)
		vs_overlay_set_colorkey(dc, vcrtc->id, 0);
}

/* Address of the first visible pixel; the visible part starts at an even pixel and line */
static u32 vs_overlay_address(struct drm_plane_state *state, unsigned int i)
{
	struct drm_framebuffer *fb = state->fb;
	const struct drm_format_info *info = fb->format;
	unsigned int x = round_down(state->src.x1 >> 16, 2);
	unsigned int y = round_down(state->src.y1 >> 16, 2);
	struct drm_gem_dma_object *obj = drm_fb_dma_get_gem_obj(fb, i);

	if (i) {
		x /= info->hsub;
		y /= info->vsub;
	}

	return lower_32_bits(obj->dma_addr + fb->offsets[i] + y * fb->pitches[i] +
			     x * info->cpp[i]);
}

static u32 vs_overlay_scale_factor(u32 src, u32 dst)
{
	if (src <= 1 || dst <= 1)
		return 1 << 16;

	return ((src - 1) << 16) / (dst - 1);
}

static void vs_overlay_plane_atomic_update(struct drm_plane *plane,
					   struct drm_atomic_commit *atomic_state)
{
	struct drm_plane_state *state = drm_atomic_get_new_plane_state(atomic_state,
								       plane);
	struct drm_plane_state *old_state = drm_atomic_get_old_plane_state(atomic_state,
									   plane);
	struct vs_plane_state *vs_state = to_vs_plane_state(state);
	struct drm_framebuffer *fb = state->fb;
	unsigned int layer, src_w, src_h, u, v;
	struct vs_crtc *vcrtc;
	struct vs_dc *dc;
	u32 config;

	if (!state->visible) {
		vs_overlay_plane_atomic_disable(plane, atomic_state);
		return;
	}

	vcrtc = drm_crtc_to_vs_crtc(state->crtc);
	layer = vs_overlay_layer(vcrtc->id);
	dc = vcrtc->dc;

	/* Without this, a vertical blank in between would show half of the new settings */
	regmap_clear_bits(dc->regs, VSDC_OVL_CONFIG(layer), VSDC_OVL_CONFIG_COMMIT);

	regmap_write(dc->regs, VSDC_OVL_ADDRESS(layer), vs_overlay_address(state, 0));
	regmap_write(dc->regs, VSDC_OVL_STRIDE(layer), fb->pitches[0]);
	if (fb->format->num_planes > 1) {
		u = 1;
		v = fb->format->num_planes > 2 ? 2 : 1;
		if (fb->format->format == DRM_FORMAT_YVU420)
			swap(u, v);
		regmap_write(dc->regs, VSDC_OVL_U_ADDRESS(layer), vs_overlay_address(state, u));
		regmap_write(dc->regs, VSDC_OVL_U_STRIDE(layer), fb->pitches[u]);
		regmap_write(dc->regs, VSDC_OVL_V_ADDRESS(layer), vs_overlay_address(state, v));
		regmap_write(dc->regs, VSDC_OVL_V_STRIDE(layer), fb->pitches[v]);
	}

	/* From the even pixel vs_overlay_address() starts at to the last one that is visible */
	src_w = DIV_ROUND_UP(state->src.x2, 1 << 16) - round_down(state->src.x1 >> 16, 2);
	src_h = DIV_ROUND_UP(state->src.y2, 1 << 16) - round_down(state->src.y1 >> 16, 2);
	regmap_write(dc->regs, VSDC_OVL_SIZE(layer), VSDC_MAKE_PLANE_SIZE(src_w, src_h));

	regmap_write(dc->regs, VSDC_OVL_TOP_LEFT(layer),
		     VSDC_MAKE_PLANE_POS(state->dst.x1, state->dst.y1));
	regmap_write(dc->regs, VSDC_OVL_BOTTOM_RIGHT(layer),
		     VSDC_MAKE_PLANE_POS(state->dst.x2, state->dst.y2));

	/* From the whole picture, so that it doesn't change size while it is partly off screen */
	regmap_write(dc->regs, VSDC_OVL_SCALE_FACTOR_X(layer),
		     vs_overlay_scale_factor(state->src_w >> 16, state->crtc_w));
	regmap_write(dc->regs, VSDC_OVL_SCALE_FACTOR_Y(layer),
		     vs_overlay_scale_factor(state->src_h >> 16, state->crtc_h));
	regmap_assign_bits(dc->regs, VSDC_OVL_SCALE_CONFIG(layer),
			   VSDC_OVL_SCALE_CONFIG_SCALE_EN,
			   state->src_w >> 16 != state->crtc_w ||
			   state->src_h >> 16 != state->crtc_h);

	regmap_write(dc->regs, VSDC_OVL_BLEND_CONFIG(layer),
		     VSDC_OVL_BLEND_CONFIG_BLEND_DISABLE);

	config = VSDC_OVL_CONFIG_FB_EN |
		 VSDC_OVL_CONFIG_FMT(vs_state->format.color) |
		 VSDC_OVL_CONFIG_SWIZZLE(vs_state->format.swizzle);
	if (vs_state->format.uv_swizzle)
		config |= VSDC_OVL_CONFIG_UV_SWIZZLE_EN;
	if (fb->format->is_yuv) {
		const struct vs_yuv2rgb *m =
			state->color_range == DRM_COLOR_YCBCR_FULL_RANGE ?
			vs_yuv2rgb_full : vs_yuv2rgb_limited;

		config |= VSDC_OVL_CONFIG_YUV2RGB_EN;
		vs_overlay_load_yuv2rgb(dc, layer, &m[state->color_encoding]);
	}
	regmap_write(dc->regs, VSDC_OVL_CONFIG(layer), config);

	regmap_write(dc->regs, VSDC_OVL_CONFIG_EX(layer),
		     VSDC_OVL_CONFIG_EX_ZPOS(vs_state->colorkey & VSDC_COLORKEY_EN ? 0 : 1) |
		     VSDC_OVL_CONFIG_EX_DISPLAY_ID(vcrtc->id));

	if (vs_state->colorkey != to_vs_plane_state(old_state)->colorkey || !old_state->visible)
		vs_overlay_set_colorkey(dc, vcrtc->id, vs_state->colorkey);

	regmap_set_bits(dc->regs, VSDC_OVL_CONFIG(layer), VSDC_OVL_CONFIG_COMMIT);
}

static const struct drm_plane_helper_funcs vs_overlay_plane_helper_funcs = {
	.atomic_check	= vs_overlay_plane_atomic_check,
	.atomic_update	= vs_overlay_plane_atomic_update,
	.atomic_disable	= vs_overlay_plane_atomic_disable,
};

static int vs_overlay_plane_set_property(struct drm_plane *plane,
					 struct drm_plane_state *state,
					 struct drm_property *property, u64 val)
{
	struct vs_dc *dc = drm_device_to_vs_dc(plane->dev);

	if (property != dc->colorkey_property)
		return -EINVAL;

	to_vs_plane_state(state)->colorkey = val;
	return 0;
}

static int vs_overlay_plane_get_property(struct drm_plane *plane,
					 const struct drm_plane_state *state,
					 struct drm_property *property, u64 *val)
{
	struct vs_dc *dc = drm_device_to_vs_dc(plane->dev);

	if (property != dc->colorkey_property)
		return -EINVAL;

	*val = container_of_const(state, struct vs_plane_state, base)->colorkey;
	return 0;
}

static const struct drm_plane_funcs vs_overlay_plane_funcs = {
	.atomic_create_state	= vs_plane_create_state,
	.atomic_destroy_state	= vs_plane_destroy_state,
	.atomic_duplicate_state	= vs_plane_duplicate_state,
	.atomic_get_property	= vs_overlay_plane_get_property,
	.atomic_set_property	= vs_overlay_plane_set_property,
	.disable_plane		= drm_atomic_helper_disable_plane,
	.update_plane		= drm_atomic_helper_update_plane,
};

static const u32 vs_overlay_plane_formats[] = {
	DRM_FORMAT_NV12,
	DRM_FORMAT_NV21,
	DRM_FORMAT_YUV420,
	DRM_FORMAT_YVU420,
	DRM_FORMAT_NV16,
	DRM_FORMAT_NV61,
	DRM_FORMAT_YUYV,
	DRM_FORMAT_YVYU,
	DRM_FORMAT_UYVY,
	DRM_FORMAT_VYUY,
	DRM_FORMAT_P010,
	DRM_FORMAT_XRGB8888,
	DRM_FORMAT_XBGR8888,
	DRM_FORMAT_RGB565,
};

static const u64 vs_overlay_plane_modifiers[] = {
	DRM_FORMAT_MOD_LINEAR,
	DRM_FORMAT_MOD_INVALID, /* sentinel */
};

struct drm_plane *vs_overlay_plane_init(struct drm_device *drm_dev, struct vs_dc *dc,
					struct vs_crtc *vcrtc)
{
	struct drm_plane *plane;
	int ret;

	plane = drmm_universal_plane_alloc(drm_dev, struct drm_plane, dev,
					   drm_crtc_mask(&vcrtc->base),
					   &vs_overlay_plane_funcs,
					   vs_overlay_plane_formats,
					   ARRAY_SIZE(vs_overlay_plane_formats),
					   vs_overlay_plane_modifiers,
					   DRM_PLANE_TYPE_OVERLAY,
					   NULL);
	if (IS_ERR(plane))
		return plane;

	drm_plane_helper_add(plane, &vs_overlay_plane_helper_funcs);

	ret = drm_plane_create_color_properties(plane,
						BIT(DRM_COLOR_YCBCR_BT601) |
						BIT(DRM_COLOR_YCBCR_BT709) |
						BIT(DRM_COLOR_YCBCR_BT2020),
						BIT(DRM_COLOR_YCBCR_LIMITED_RANGE) |
						BIT(DRM_COLOR_YCBCR_FULL_RANGE),
						DRM_COLOR_YCBCR_BT709,
						DRM_COLOR_YCBCR_LIMITED_RANGE);
	if (ret)
		return ERR_PTR(ret);

	/* Bits 23-0: the colour as XRGB8888, bit 24: use it (as in rcar-du) */
	if (!dc->colorkey_property)
		dc->colorkey_property =
			drm_property_create_range(drm_dev, 0, "colorkey", 0,
						  VSDC_COLORKEY_EN | VSDC_COLORKEY_RGB_MASK);
	if (!dc->colorkey_property)
		return ERR_PTR(-ENOMEM);
	drm_object_attach_property(&plane->base, dc->colorkey_property, 0);

	vs_overlay_load_filter(dc, vs_overlay_layer(vcrtc->id));

	return plane;
}
