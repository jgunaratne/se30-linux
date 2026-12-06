// SPDX-License-Identifier: GPL-2.0
/*
 * Linux on Basilisk II: the screen as a frame buffer device, for the frame
 * buffer console.
 *
 * Basilisk II starts a Mac in black and white. Mac OS would switch to more
 * colours through the emulator's video driver, by a call that only it can
 * make; the kernel takes the screen as the boot loader found it. One bit
 * per pixel, a set bit is black, rows from the top: the same layout as the
 * screen of a compact Mac, which macfb drives the same way.
 *
 * The frame buffer is ordinary memory to the CPU, and the emulator copies
 * what changes in it to its window on its own.
 */

#include <linux/errno.h>
#include <linux/fb.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/string.h>

#include <asm/basilisk.h>

static struct fb_info basilisk_fb;
static u32 basilisk_fb_palette[16];

/* Black and white are all there is, and they are where they are. */
static int basilisk_fb_setcolreg(unsigned int regno, unsigned int red,
				 unsigned int green, unsigned int blue,
				 unsigned int transp, struct fb_info *info)
{
	return regno >= info->cmap.len;
}

static const struct fb_ops basilisk_fb_ops = {
	.owner		= THIS_MODULE,
	FB_DEFAULT_IOMEM_OPS,
	.fb_setcolreg	= basilisk_fb_setcolreg,
};

static int __init basilisk_fb_init(void)
{
	const struct basilisk_screen *scr = &basilisk_screen;
	struct fb_info *info = &basilisk_fb;
	int err;

	if (fb_get_options("basiliskfb", NULL))
		return -ENODEV;
	if (!scr->base || scr->depth != 1) {
		pr_info("basiliskfb: no black and white screen\n");
		return -ENODEV;
	}

	info->fbops = &basilisk_fb_ops;
	info->screen_base = (char __iomem *)scr->base;
	info->pseudo_palette = basilisk_fb_palette;

	strscpy(info->fix.id, "Basilisk II");
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_MONO01;
	info->fix.accel = FB_ACCEL_NONE;
	info->fix.line_length = scr->rowbytes;
	info->fix.smem_start = scr->base;
	info->fix.smem_len = scr->rowbytes * scr->height;

	info->var.xres = scr->width;
	info->var.yres = scr->height;
	info->var.xres_virtual = scr->width;
	info->var.yres_virtual = scr->height;
	info->var.bits_per_pixel = 1;
	info->var.red.length = 1;
	info->var.green.length = 1;
	info->var.blue.length = 1;
	info->var.height = -1;
	info->var.width = -1;
	info->var.activate = FB_ACTIVATE_NOW;
	info->var.vmode = FB_VMODE_NONINTERLACED;

	err = fb_alloc_cmap(&info->cmap, 2, 0);
	if (err)
		return err;

	/* The console that draws on this screen by itself has to stop first. */
	basilisk_early_console_stop();
	err = register_framebuffer(info);
	if (err) {
		basilisk_early_console_resume();
		fb_dealloc_cmap(&info->cmap);
		return err;
	}

	fb_info(info, "%s frame buffer device, %ux%u\n", info->fix.id,
		scr->width, scr->height);
	return 0;
}
device_initcall(basilisk_fb_init);
