/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Based on vs_dc_hw.h, which is:
 *   Copyright (C) 2023 VeriSilicon Holdings Co., Ltd.
 */

#ifndef _VS_OVERLAY_PLANE_REGS_H_
#define _VS_OVERLAY_PLANE_REGS_H_

#include <linux/bits.h>

/* n is the number of the overlay layer (0 - 3), not of the display output */

#define VSDC_OVL_CONFIG(n)			(0x1540 + 0x4 * (n))
#define VSDC_OVL_CONFIG_KEY_MASK		GENMASK(1, 0)
#define VSDC_OVL_CONFIG_ROT_MASK		GENMASK(4, 2)
#define VSDC_OVL_CONFIG_YUV_SPACE_MASK		GENMASK(7, 5)
#define VSDC_OVL_CONFIG_YUV_SPACE(v)		((v) << 5)
#define VSDC_OVL_CONFIG_TILE_MODE_MASK		GENMASK(12, 8)
#define VSDC_OVL_CONFIG_SWIZZLE_MASK		GENMASK(14, 13)
#define VSDC_OVL_CONFIG_SWIZZLE(v)		((v) << 13)
#define VSDC_OVL_CONFIG_UV_SWIZZLE_EN		BIT(15)
#define VSDC_OVL_CONFIG_FMT_MASK		GENMASK(20, 16)
#define VSDC_OVL_CONFIG_FMT(v)			((v) << 16)
#define VSDC_OVL_CONFIG_ROI_EN			BIT(22)
#define VSDC_OVL_CONFIG_FB_EN			BIT(24)
#define VSDC_OVL_CONFIG_CLEAR_EN		BIT(25)
#define VSDC_OVL_CONFIG_DEC_EN			BIT(27)
#define VSDC_OVL_CONFIG_DEGAMMA_EN		BIT(28)
#define VSDC_OVL_CONFIG_RGB2RGB_EN		BIT(29)
#define VSDC_OVL_CONFIG_YUV2RGB_EN		BIT(30)
#define VSDC_OVL_CONFIG_COMMIT			BIT(31)

#define VSDC_OVL_BLEND_CONFIG(n)		(0x1580 + 0x4 * (n))
#define VSDC_OVL_BLEND_CONFIG_BLEND_DISABLE	BIT(1)

#define VSDC_OVL_ADDRESS(n)			(0x15C0 + 0x4 * (n))
#define VSDC_OVL_STRIDE(n)			(0x1600 + 0x4 * (n))
#define VSDC_OVL_U_ADDRESS(n)			(0x1840 + 0x4 * (n))
#define VSDC_OVL_V_ADDRESS(n)			(0x1880 + 0x4 * (n))
#define VSDC_OVL_U_STRIDE(n)			(0x18C0 + 0x4 * (n))
#define VSDC_OVL_V_STRIDE(n)			(0x1900 + 0x4 * (n))

#define VSDC_OVL_TOP_LEFT(n)			(0x1640 + 0x4 * (n))
#define VSDC_OVL_BOTTOM_RIGHT(n)		(0x1680 + 0x4 * (n))
/* Fill with value generated with VSDC_MAKE_PLANE_POS(x, y) */

#define VSDC_OVL_SIZE(n)			(0x17C0 + 0x4 * (n))
/* Fill with value generated with VSDC_MAKE_PLANE_SIZE(w, h) */

#define VSDC_OVL_SCALE_FACTOR_X(n)		(0x1A40 + 0x4 * (n))
#define VSDC_OVL_SCALE_FACTOR_Y(n)		(0x1A80 + 0x4 * (n))
#define VSDC_OVL_H_FILTER_COEF_INDEX(n)		(0x1AC0 + 0x4 * (n))
#define VSDC_OVL_H_FILTER_COEF_DATA(n)		(0x1B00 + 0x4 * (n))
#define VSDC_OVL_V_FILTER_COEF_INDEX(n)		(0x1B40 + 0x4 * (n))
#define VSDC_OVL_V_FILTER_COEF_DATA(n)		(0x1B80 + 0x4 * (n))
#define VSDC_OVL_INIT_OFFSET(n)			(0x1BC0 + 0x4 * (n))
#define VSDC_OVL_INIT_OFFSET_DEFAULT		0x80008000

#define VSDC_OVL_SCALE_CONFIG(n)		(0x1C00 + 0x4 * (n))
/* 3 horizontal and 3 vertical filter taps, as the vendor's driver sets up */
#define VSDC_OVL_SCALE_CONFIG_TAPS_DEFAULT	0x33
#define VSDC_OVL_SCALE_CONFIG_SCALE_EN		BIT(8)

#define VSDC_OVL_WATER_MARK(n)			(0x1DC0 + 0x4 * (n))

#define VSDC_OVL_YUV2RGB_COEF0(n)		(0x1EC0 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEF1(n)		(0x1F00 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEF2(n)		(0x1F40 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEF3(n)		(0x1F80 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEF4(n)		(0x1FC0 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEFD0(n)		(0x2000 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEFD1(n)		(0x2040 + 0x4 * (n))
#define VSDC_OVL_YUV2RGB_COEFD2(n)		(0x2080 + 0x4 * (n))
#define VSDC_OVL_Y_CLAMP_BOUND(n)		(0x22C0 + 0x4 * (n))
#define VSDC_OVL_UV_CLAMP_BOUND(n)		(0x2300 + 0x4 * (n))
#define VSDC_MAKE_CLAMP_BOUND(min, max)		((min) | ((max) << 16))

#define VSDC_OVL_CONFIG_EX(n)			(0x2540 + 0x4 * (n))
#define VSDC_OVL_CONFIG_EX_ZPOS_MASK		GENMASK(2, 0)
#define VSDC_OVL_CONFIG_EX_ZPOS(v)		((v) << 0)
#define VSDC_OVL_CONFIG_EX_DISPLAY_ID_MASK	BIT(3)
#define VSDC_OVL_CONFIG_EX_DISPLAY_ID(v)	((v) << 3)

#endif /* _VS_OVERLAY_PLANE_REGS_H_ */
