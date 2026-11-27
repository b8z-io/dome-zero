// The CardputerZero's screen and keyboard (from Wake Zero).
#include "device.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

// ------------------------------------------------------------------------------------------------ display

int display_open(Display *d, const char *path, int rotate, int swap) {
  memset(d, 0, sizeof *d);
  d->fd = open(path, O_RDWR);
  if (d->fd < 0) { fprintf(stderr, "wake: can't open %s: %s\n", path, strerror(errno)); return -1; }
  struct fb_var_screeninfo v;
  struct fb_fix_screeninfo fx;
  if (ioctl(d->fd, FBIOGET_VSCREENINFO, &v) < 0 || ioctl(d->fd, FBIOGET_FSCREENINFO, &fx) < 0) {
    fprintf(stderr, "wake: %s isn't a framebuffer\n", path);
    return -1;
  }
  d->xres = v.xres; d->yres = v.yres; d->bpp = v.bits_per_pixel; d->line = fx.line_length;
  d->r = v.red; d->g = v.green; d->b = v.blue;
  d->size = (size_t)fx.line_length * v.yres;
  // A portrait panel (170 x 320) needs the picture turned; --rotate overrides the guess.
  d->rotate = rotate >= 0 ? rotate : (d->xres < d->yres ? 90 : 0);
  d->swap = swap;
  d->map = mmap(NULL, d->size, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, 0);
  if (d->map == MAP_FAILED) d->map = NULL;   // fall back to write()
  d->back = calloc(1, d->size);
  fprintf(stderr, "wake: %s is %dx%d, %d bpp (rgb %d/%d/%d at %d/%d/%d), rotate %d%s\n", path, d->xres, d->yres, d->bpp,
          d->r.length, d->g.length, d->b.length, d->r.offset, d->g.offset, d->b.offset, d->rotate, d->swap ? ", swapped bytes" : "");
  return 0;
}

static inline unsigned pack_px(const Display *d, const unsigned char *p) {
  return ((unsigned)(p[0] >> (8 - d->r.length)) << d->r.offset) | ((unsigned)(p[1] >> (8 - d->g.length)) << d->g.offset) |
         ((unsigned)(p[2] >> (8 - d->b.length)) << d->b.offset);
}

// rgba: W x H, rows bottom first.
void display_show(Display *d, const unsigned char *rgba) {
  const int bytes = d->bpp / 8;
  for (int y = 0; y < H; y++) {
    const unsigned char *src = rgba + 4 * (H - 1 - y) * W;
    for (int x = 0; x < W; x++, src += 4) {
      int fx, fy;
      switch (d->rotate) {
        case 90: fx = H - 1 - y; fy = x; break;
        case 180: fx = W - 1 - x; fy = H - 1 - y; break;
        case 270: fx = y; fy = W - 1 - x; break;
        default: fx = x; fy = y;
      }
      if (fx >= d->xres || fy >= d->yres) continue;
      unsigned char *o = d->back + fy * d->line + fx * bytes;
      const unsigned v = pack_px(d, src);
      if (bytes == 2) {
        if (d->swap) { o[0] = v >> 8; o[1] = v; } else { o[0] = v; o[1] = v >> 8; }
      } else if (bytes == 4) {
        o[0] = v; o[1] = v >> 8; o[2] = v >> 16; o[3] = 0xff;
      } else if (bytes == 3) {
        o[0] = v; o[1] = v >> 8; o[2] = v >> 16;
      }
    }
  }
  if (d->map) memcpy(d->map, d->back, d->size);
  else { lseek(d->fd, 0, SEEK_SET); if (write(d->fd, d->back, d->size) < 0) {} }
}

void display_clear(Display *d) {
  memset(d->back, 0, d->size);
  if (d->map) memcpy(d->map, d->back, d->size);
}

// ------------------------------------------------------------------------------------------------ keyboard
int kbd_open(const char *want) {
  const char *env = getenv("APPLAUNCH_LINUX_KEYBOARD_DEVICE");
  const char *tries[] = { want, env, "/dev/input/by-path/platform-3f804000.i2c-event" };
  for (int i = 0; i < 3; i++) {
    if (!tries[i]) continue;
    int fd = open(tries[i], O_RDONLY | O_NONBLOCK);
    if (fd >= 0) return fd;
  }
  for (int i = 0; i < 16; i++) {   // any device with letter keys
    char p[32];
    snprintf(p, sizeof p, "/dev/input/event%d", i);
    int fd = open(p, O_RDONLY | O_NONBLOCK);
    if (fd < 0) continue;
    unsigned char bits[KEY_MAX / 8 + 1] = { 0 };
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) >= 0 && (bits[KEY_A / 8] & (1 << (KEY_A % 8)))) return fd;
    close(fd);
  }
  return -1;
}

