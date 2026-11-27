// The CardputerZero's screen and keyboard (shared with Wake Zero): the LCD framebuffer, in whatever pixel format
// and orientation it reports, and the keyboard's evdev device.
#pragma once
#include <linux/fb.h>
#include <stddef.h>

#define W 320
#define H 170

typedef struct {
  int fd, xres, yres, bpp, line, rotate, swap;
  struct fb_bitfield r, g, b;
  unsigned char *map, *back;
  size_t size;
} Display;

int display_open(Display *d, const char *path, int rotate, int swap);   // rotate -1: guess from the panel's shape
void display_show(Display *d, const unsigned char *rgba);               // W x H RGBA, rows bottom first
void display_clear(Display *d);
int kbd_open(const char *want);                                         // -1 if there's no keyboard
