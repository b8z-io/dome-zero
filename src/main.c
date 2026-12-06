// Dome Zero: a window into a fulldome film, on the M5Stack CardputerZero. Plays a domemaster movie (180-degree
// equidistant fisheye: centre = zenith, bottom of frame = front) and shows the part of the dome a camera at its
// centre would see, which you steer around: look up at the zenith, turn round to the back, zoom in.
//
//   dome-zero [MOVIE] [--no-audio] [--fov DEG] [--view YAW,PITCH] [--auto|--no-auto] [--start SECONDS] [--fps N]
//             [--fb /dev/fb_lcd] [--rotate 0|90|180|270] [--swap] [--kbd DEVICE]
//             [--stream URL [--stream-scale N]] [--record] [--out DIR --frames N [--every K]]
//
// MOVIE defaults to the first .mp4 in ~/Videos/dome/. With the motion sensor, the view follows the device: hold it
// up and look around. Keys: Fn + F/Z/X/C (arrows; F Z X C on their own too) look around, I / O zoom in / out,
// G gyro on/off, R reset the view, A auto look-around (gyro off), space pause, B / N back / forward 10 s,
// S snapshot, V record, D info, T dome tilt, H sound on the speaker or HDMI, Q or Esc quit. --imu-map sets how the sensor's axes sit (see imu.h).
#include <dirent.h>
#include <linux/input.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "capture.h"
#include "device.h"
#include "font.h"
#include "imu.h"
#include "video.h"

#define VERSION "0.3.2"
#define PI 3.14159265f
#define RAD (PI / 180)

static volatile sig_atomic_t running = 1;
static void on_signal(int s) { (void)s; running = 0; }

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// ------------------------------------------------------------------------------------------------ the view
// Camera-space rays for each screen pixel (x right, y up, z forward), for the current field of view.
static float rx[W * H], ry[W * H], rz[W * H];
static float rays_fov = -1;

static void make_rays(float hfov) {
  const float tx = tanf(hfov * RAD / 2), ty = tx * H / W;
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      const float u = ((x + 0.5f) / W * 2 - 1) * tx, v = (1 - (y + 0.5f) / H * 2) * ty;
      const float n = 1 / sqrtf(u * u + v * v + 1);
      const int i = y * W + x;
      rx[i] = u * n; ry[i] = v * n; rz[i] = n;
    }
  rays_fov = hfov;
}

static inline unsigned char clamp8(float v) { return v <= 0 ? 0 : v >= 255 ? 255 : (unsigned char)v; }

static inline float bilerp8(const uint8_t *p, int w, int h, float x, float y) {
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x > w - 1.001f) x = w - 1.001f;
  if (y > h - 1.001f) y = h - 1.001f;
  const int ix = (int)x, iy = (int)y;
  const float fx = x - ix, fy = y - iy;
  const uint8_t *a = p + iy * w + ix, *b = a + w;
  return (a[0] + (a[1] - a[0]) * fx) * (1 - fy) + (b[0] + (b[1] - b[0]) * fx) * fy;
}

// Renders the window into rgba (W x H, rows bottom first). World: +y zenith, -z front, +x the audience's right,
// as in the dome piece's shader. yaw turns right from the front, pitch looks up from the horizon (of the room).
// tilt: how far the dome leans forward, as theatres hang them: 0 a planetarium (zenith overhead), 30 a typical
// tilted dome, 90 a flying theatre (zenith straight ahead, the domemaster's front edge down at the floor).
static void render_view(const uint8_t *yuv, int vw, int vh, float yaw, float pitch, float tilt, float hfov,
                        unsigned char *rgba) {
  if (hfov != rays_fov) make_rays(hfov);
  const float ct = cosf(tilt * RAD), st = sinf(tilt * RAD);
  const float cy = cosf(yaw * RAD), sy = sinf(yaw * RAD), cp = cosf(pitch * RAD), sp = sinf(pitch * RAD);
  const float f[3] = { sy * cp, sp, -cy * cp };       // forward
  const float r[3] = { cy, 0, sy };                    // right
  const float u[3] = { r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0] };   // up
  const int cw = (vw + 1) / 2, ch = (vh + 1) / 2;
  const uint8_t *Y = yuv, *U = yuv + (size_t)vw * vh, *V = U + (size_t)cw * ch;
  #pragma omp parallel for schedule(static)
  for (int y = 0; y < H; y++) {
    unsigned char *row = rgba + 4 * (size_t)(H - 1 - y) * W;
    for (int x = 0; x < W; x++) {
      const int i = y * W + x;
      const float dx = rx[i] * r[0] + ry[i] * u[0] + rz[i] * f[0];
      const float wy = rx[i] * r[1] + ry[i] * u[1] + rz[i] * f[1];
      const float wz = rx[i] * r[2] + ry[i] * u[2] + rz[i] * f[2];
      // Room to dome: turn about the left-right axis by the tilt, so the leaning zenith becomes the dome's +y.
      const float dy = wy * ct - wz * st, dz = wy * st + wz * ct;
      unsigned char *o = row + 4 * x;
      o[3] = 255;
      // Equidistant fisheye: distance from the centre is proportional to the angle from the zenith.
      const float theta = acosf(dy < -1 ? -1 : dy > 1 ? 1 : dy), rr = theta * (2 / PI);
      if (rr >= 1) {   // past the springline: the dark theatre around the dome, a little lighter near the edge
        const float g = 10 * expf(-(rr - 1) * 30);
        o[0] = o[1] = o[2] = (unsigned char)g;
        continue;
      }
      const float hl = sqrtf(dx * dx + dz * dz);
      const float px = hl > 1e-6f ? rr * dx / hl : 0, py = hl > 1e-6f ? rr * dz / hl : 0;   // py < 0: front, at the bottom
      const float col = (px + 1) * 0.5f * vw - 0.5f, ln = (1 - py) * 0.5f * vh - 0.5f;
      const float Yv = bilerp8(Y, vw, vh, col, ln) - 16;
      const float Uv = bilerp8(U, cw, ch, (col + 0.5f) * 0.5f - 0.5f, (ln + 0.5f) * 0.5f - 0.5f) - 128;
      const float Vv = bilerp8(V, cw, ch, (col + 0.5f) * 0.5f - 0.5f, (ln + 0.5f) * 0.5f - 0.5f) - 128;
      // BT.601, limited range: what ffmpeg's encoder used turning the renderer's RGB into YUV.
      o[0] = clamp8(1.164f * Yv + 1.596f * Vv);
      o[1] = clamp8(1.164f * Yv - 0.392f * Uv - 0.813f * Vv);
      o[2] = clamp8(1.164f * Yv + 2.017f * Uv);
    }
  }
}

// ------------------------------------------------------------------------------------------------ helpers
static int find_movie(char *out, size_t n) {
  const char *dirs[2] = { NULL, "/usr/share/dome-zero" };
  char home[600];
  const char *h = getenv("HOME");
  snprintf(home, sizeof home, "%s/Videos/dome", h ? h : "/tmp");
  dirs[0] = home;
  for (int k = 0; k < 2; k++) {
    struct dirent **list;
    const int cnt = scandir(dirs[k], &list, NULL, alphasort);
    if (cnt < 0) continue;
    int found = 0;
    for (int i = 0; i < cnt; i++) {
      const char *nm = list[i]->d_name;
      const size_t l = strlen(nm);
      if (!found && l > 4 && !strcasecmp(nm + l - 4, ".mp4")) { snprintf(out, n, "%s/%s", dirs[k], nm); found = 1; }
      free(list[i]);
    }
    free(list);
    if (found) return 1;
  }
  return 0;
}

static void clock_str(char *out, size_t n, double s) {
  if (s < 0) s = 0;
  snprintf(out, n, "%d:%02d", (int)s / 60, (int)s % 60);
}

static void write_ppm(const char *dir, int n, const unsigned char *rgba) {
  char p[700];
  snprintf(p, sizeof p, "%s/frame_%05d.ppm", dir, n);
  FILE *f = fopen(p, "wb");
  if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", W, H);
  for (int y = H - 1; y >= 0; y--)
    for (int x = 0; x < W; x++) fwrite(rgba + 4 * (y * W + x), 1, 3, f);
  fclose(f);
}

// Dome tilt presets for T, and the last one chosen (kept between runs).
static const struct { float deg; const char *name; } TILTS[] = {
  { 0, "PLANETARIUM 0" }, { 15, "TILTED 15" }, { 30, "TILTED 30" }, { 90, "FLYING THEATRE 90" },
};
#define NTILTS ((int)(sizeof TILTS / sizeof *TILTS))

static void tilt_path(char *out, size_t n) {
  const char *h = getenv("HOME");
  snprintf(out, n, "%s/.config/dome-zero-tilt", h ? h : "/tmp");
}
static float load_tilt(void) {
  char p[600]; tilt_path(p, sizeof p);
  FILE *f = fopen(p, "r"); float t = 0;
  if (f) { if (fscanf(f, "%f", &t) != 1) t = 0; fclose(f); }
  return t;
}
static void save_tilt(float t) {
  char p[600]; tilt_path(p, sizeof p);
  FILE *f = fopen(p, "w");
  if (f) { fprintf(f, "%g\n", t); fclose(f); }
}
// Sound output (H), kept between runs like the tilt.
static void sound_path(char *out, size_t n) {
  const char *h = getenv("HOME");
  snprintf(out, n, "%s/.config/dome-zero-sound", h ? h : "/tmp");
}
static int load_sound(void) {
  char p[600]; sound_path(p, sizeof p);
  FILE *f = fopen(p, "r"); char w[16] = "";
  if (f) { if (fscanf(f, "%15s", w) != 1) w[0] = 0; fclose(f); }
  return strcmp(w, "hdmi") ? SOUND_SPEAKER : SOUND_HDMI;
}
static void save_sound(int out) {
  char p[600]; sound_path(p, sizeof p);
  FILE *f = fopen(p, "w");
  if (f) { fprintf(f, "%s\n", out == SOUND_HDMI ? "hdmi" : "speaker"); fclose(f); }
}

// Where an audience naturally looks in a dome with this tilt: up into a flat dome, straight ahead in a flying theatre.
static float rest_pitch(float tilt) { return 25 * (1 - tilt / 90); }

static float wrap180(float a) { while (a > 180) a -= 360; while (a < -180) a += 360; return a; }

// ------------------------------------------------------------------------------------------------ main
int main(int argc, char **argv) {
  const char *movie = NULL, *fb_path = "/dev/fb_lcd", *kbd_path = NULL, *out_dir = NULL, *stream_url = NULL;
  int rotate = -1, swap = 0, fps = 30, audio = 1, frames_max = 0, every = 1, stream_scale = 1, record = 0;
  float fov = 60, yaw = 0, pitch = 25, start = 0, tilt = -1;
  int view_arg = 0, auto_arg = -1, gyro_arg = 1;
  const char *imu_map = getenv("DOME_IMU_MAP");
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
    if (!strcmp(a, "--no-audio")) audio = 0;
    else if (!strcmp(a, "--fov") && v) fov = atof(argv[++i]);
    else if (!strcmp(a, "--view") && v) { sscanf(argv[++i], "%f,%f", &yaw, &pitch); view_arg = 1; }
    else if (!strcmp(a, "--tilt") && v) tilt = atof(argv[++i]);
    else if (!strcmp(a, "--auto")) auto_arg = 1;
    else if (!strcmp(a, "--no-gyro")) gyro_arg = 0;
    else if (!strcmp(a, "--imu-map") && v) imu_map = argv[++i];
    else if (!strcmp(a, "--no-auto")) auto_arg = 0;
    else if (!strcmp(a, "--start") && v) start = atof(argv[++i]);
    else if (!strcmp(a, "--fps") && v) fps = atoi(argv[++i]);
    else if (!strcmp(a, "--fb") && v) fb_path = argv[++i];
    else if (!strcmp(a, "--rotate") && v) rotate = atoi(argv[++i]);
    else if (!strcmp(a, "--swap")) swap = 1;
    else if (!strcmp(a, "--kbd") && v) kbd_path = argv[++i];
    else if (!strcmp(a, "--stream") && v) stream_url = argv[++i];
    else if (!strcmp(a, "--stream-scale") && v) stream_scale = atoi(argv[++i]);
    else if (!strcmp(a, "--record")) record = 1;
    else if (!strcmp(a, "--out") && v) out_dir = argv[++i];
    else if (!strcmp(a, "--frames") && v) frames_max = atoi(argv[++i]);
    else if (!strcmp(a, "--every") && v) every = atoi(argv[++i]);
    else if (a[0] != '-' && !movie) movie = a;
    else {
      fprintf(stderr, "usage: dome-zero [MOVIE] [--no-audio] [--fov DEG] [--view YAW,PITCH] [--tilt DEG] [--auto|--no-auto] [--start S] [--fps N]\n"
                      "                 [--no-gyro] [--imu-map x,y,z] [--fb PATH] [--rotate 0|90|180|270] [--swap] [--kbd DEVICE]\n"
                      "                 [--stream URL [--stream-scale N]] [--record] [--out DIR --frames N [--every K]]\n");
      return 2;
    }
  }
  if (fps < 5) fps = 5;
  if (every < 1) every = 1;
  if (tilt < 0) tilt = out_dir ? 0 : load_tilt();   // headless runs don't depend on what the device last used
  else if (!out_dir) save_tilt(tilt);
  if (tilt > 90) tilt = 90;
  if (!view_arg) pitch = rest_pitch(tilt);
  const float fov0 = fov, yaw0 = yaw;
  float pitch0 = pitch;
  signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGHUP, on_signal); signal(SIGPIPE, SIG_IGN);

  const int headless = out_dir != NULL;
  Display disp;
  if (!headless && display_open(&disp, fb_path, rotate, swap) < 0) return 1;
  const int kbd = headless ? -1 : kbd_open(kbd_path);
  unsigned char *rgba = calloc(W * H, 4);

  char path[1024];
  if (movie) snprintf(path, sizeof path, "%s", movie);
  if (!headless) video_sound_set(load_sound());
  Video *vid = (movie || find_movie(path, sizeof path)) ? video_open(path, audio && !headless) : NULL;
  double sound_flash_until = 0;
  if (!vid) {   // nothing to play: say how to fix it, then wait for a key
    font_draw(rgba, W, H, 10, 50, "DOME ZERO", 2, 235, 235, 235);
    font_draw(rgba, W, H, 10, 90, movie ? "CAN'T READ THAT MOVIE" : "NO MOVIE FOUND. PUT A DOMEMASTER", 1, 200, 200, 200);
    font_draw(rgba, W, H, 10, 102, "MP4 IN ~/VIDEOS/DOME", 1, 200, 200, 200);
    font_draw(rgba, W, H, 10, 140, "ANY KEY TO QUIT", 1, 140, 140, 140);
    fprintf(stderr, "dome-zero: %s\n", movie ? "can't read that movie (ffprobe)" : "no movie: put a domemaster .mp4 in ~/Videos/dome/");
    if (!headless) {
      display_show(&disp, rgba);
      struct input_event ev;
      while (running && kbd >= 0) {
        if (read(kbd, &ev, sizeof ev) == (ssize_t)sizeof ev && ev.type == EV_KEY && ev.value == 1) break;
        usleep(20000);
      }
      display_clear(&disp);
    }
    return 1;
  }
  fprintf(stderr, "dome-zero %s: %s, %dx%d, %.0f s\n", VERSION, path, video_w(vid), video_h(vid), video_duration(vid));
  video_start(vid, start);
  Imu *imu = headless ? NULL : imu_open(imu_map ? imu_map : "x,y,z");
  int gyro = imu && gyro_arg;
  float gyro_yaw0 = 0, yaw_off = yaw, pitch_off = 0, gyro_yaw = 0, gyro_pitch = 0;
  int gyro_zeroed = 0, last_key = 0;
  if (imu) fprintf(stderr, "dome-zero: motion sensor found (map %s)%s\n", imu_map ? imu_map : "x,y,z", gyro ? "" : ", gyro off");

  Encoder rec = { 0 }, live = { 0 };
  char out_path[400];
  if (stream_url && enc_stream(&live, W, H, fps, stream_url, stream_scale)) fprintf(stderr, "dome-zero: streaming to %s\n", stream_url);
  if (record && enc_record(&rec, W, H, fps, out_path, sizeof out_path)) fprintf(stderr, "dome-zero: recording to %s\n", out_path);

  // Auto look-around starts after 6 s untouched, unless a fixed --view was asked for (then only with --auto).
  int held[KEY_MAX + 1] = { 0 }, info = 0, autolook = auto_arg >= 0 ? auto_arg : !view_arg, snap = 0, frame = 0;
  char flash[64] = "DOME ZERO";
  double flash_until = 3, last_touch = 0;
  const double t0 = now_s();
  double last = t0;
  float auto_phase = 0;

  while (running) {
    const double wall = now_s(), t = wall - t0;
    float dt = (float)(wall - last);
    if (dt > 0.1f) dt = 0.1f;
    last = wall;

    // Keys: looking uses held keys, so it's smooth; the rest act on the press.
    struct input_event ev;
    while (kbd >= 0 && read(kbd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
      if (ev.type != EV_KEY || ev.code > KEY_MAX) continue;
      held[ev.code] = ev.value != 0;
      if (ev.value != 1) continue;
      last_key = ev.code;
      switch (ev.code) {
        case KEY_R:
          yaw = yaw0; pitch = pitch0; fov = fov0; last_touch = t;
          yaw_off = 0; pitch_off = 0; gyro_zeroed = 0;   // with the gyro: wherever it points now is the front
          snprintf(flash, sizeof flash, "%s", gyro ? "FRONT IS HERE" : "VIEW RESET"); flash_until = t + 1.5; break;
        case KEY_G:
          if (!imu) { snprintf(flash, sizeof flash, "NO MOTION SENSOR"); flash_until = t + 1.5; break; }
          gyro = !gyro;
          if (gyro) { yaw_off = 0; pitch_off = 0; gyro_zeroed = 0; }
          snprintf(flash, sizeof flash, "GYRO %s", gyro ? "ON" : "OFF"); flash_until = t + 1.5; break;
        case KEY_T: {   // next dome tilt preset
          int k = 0;
          while (k < NTILTS && TILTS[k].deg <= tilt + 0.5f) k++;
          k %= NTILTS;
          tilt = TILTS[k].deg;
          save_tilt(tilt);
          pitch0 = rest_pitch(tilt);
          if (!gyro) pitch = pitch0;
          snprintf(flash, sizeof flash, "%s", TILTS[k].name); flash_until = t + 2; last_touch = t;
          break;
        }
        case KEY_H:   // sound: the Cardputer's speaker (or headphones) <-> HDMI
          if (!audio || headless) break;
          video_sound_switch(vid);
          save_sound(video_sound());
          sound_flash_until = t + 2.5; flash_until = t + 2.5;
          break;
        case KEY_A: autolook = !autolook; snprintf(flash, sizeof flash, "AUTO LOOK %s", autolook ? "ON" : "OFF"); flash_until = t + 1.5; break;
        case KEY_D: info = !info; break;
        case KEY_SPACE:
          if (video_playing(vid)) { video_stop(vid); snprintf(flash, sizeof flash, "PAUSED"); flash_until = t + 1e9; }
          else { video_start(vid, video_pos(vid)); flash_until = 0; }
          break;
        case KEY_B: case KEY_LEFTBRACE: case KEY_N: case KEY_RIGHTBRACE: {
          const int back = ev.code == KEY_B || ev.code == KEY_LEFTBRACE;
          double to = video_pos(vid) + (back ? -10 : 10);
          if (to < 0) to = 0;
          video_start(vid, to);
          char c[16]; clock_str(c, sizeof c, to);
          snprintf(flash, sizeof flash, "%s %s", back ? "<<" : ">>", c); flash_until = t + 1.5;
          break;
        }
        case KEY_S: snap = 1; break;
        case KEY_V:
          if (enc_on(&rec)) { enc_stop(&rec); fprintf(stderr, "dome-zero: saved %s\n", rec.what); snprintf(flash, sizeof flash, "SAVED"); }
          else if (enc_record(&rec, W, H, fps, out_path, sizeof out_path)) { fprintf(stderr, "dome-zero: recording to %s\n", out_path); snprintf(flash, sizeof flash, "RECORDING"); }
          else snprintf(flash, sizeof flash, "CAN'T RECORD");
          flash_until = t + 1.5; break;
        case KEY_Q: case KEY_ESC: running = 0; break;
      }
    }

    // Look around: held keys turn the view (the Cardputer's arrows are Fn + F, Z, X, C); I and O zoom.
    const int l = held[KEY_LEFT] || held[KEY_Z] || held[KEY_COMMA], rt = held[KEY_RIGHT] || held[KEY_C] || held[KEY_SLASH];
    const int up = held[KEY_UP] || held[KEY_F] || held[KEY_SEMICOLON], dn = held[KEY_DOWN] || held[KEY_X] || held[KEY_DOT];
    const int zi = held[KEY_I] || held[KEY_EQUAL] || held[KEY_KPPLUS], zo = held[KEY_O] || held[KEY_MINUS] || held[KEY_KPMINUS];
    if (l || rt || up || dn || zi || zo) last_touch = t;
    const float speed = fov / 60;   // slower when zoomed in
    fov *= expf((zo - zi) * 0.8f * dt);
    if (gyro) {   // the device steers; the keys nudge on top
      yaw_off += (rt - l) * 70 * speed * dt;
      pitch_off += (up - dn) * 50 * speed * dt;
      if (imu_view(imu, &gyro_yaw, &gyro_pitch)) {
        if (!gyro_zeroed) { gyro_yaw0 = gyro_yaw; gyro_zeroed = 1; }
        yaw = gyro_yaw - gyro_yaw0 + yaw_off;
        pitch = gyro_pitch + pitch_off;
      }
    } else {
      yaw += (rt - l) * 70 * speed * dt;
      pitch += (up - dn) * 50 * speed * dt;
    }
    // A slow look around when left alone: a lazy turn, gazing up and down.
    if (autolook && !gyro && t - last_touch > 6) {
      auto_phase += dt;
      yaw += 5 * dt;
      const float target = rest_pitch(tilt) + 10 * (1 - tilt / 90) + 25 * sinf(auto_phase * 0.11f);
      pitch += (target - pitch) * (1 - expf(-dt * 0.3f));
    }
    if (pitch > 90) pitch = 90;
    const float low = -20 - tilt;   // a tilted dome comes down in front of you
    if (pitch < (low < -90 ? -90 : low)) pitch = low < -90 ? -90 : low;
    if (fov < 20) fov = 20;
    if (fov > 150) fov = 150;
    yaw = wrap180(yaw);

    if (video_ended(vid)) video_start(vid, 0);   // loop
    const uint8_t *yuv = video_frame(vid);
    if (yuv) render_view(yuv, video_w(vid), video_h(vid), yaw, pitch, tilt, fov, rgba);

    // Out to files and the network: the clean picture, before the labels.
    if (snap) {
      snap = 0;
      if (capture_snapshot(rgba, W, H, NULL, out_path, sizeof out_path)) { fprintf(stderr, "dome-zero: snapshot %s\n", out_path); snprintf(flash, sizeof flash, "SNAPSHOT"); }
      flash_until = t + 1;
    }
    if (enc_on(&rec) && yuv) enc_frame(&rec, rgba, W, H);
    if (enc_on(&live) && yuv) enc_frame(&live, rgba, W, H);

    // Labels go on a copy, so a paused frame doesn't collect them.
    static unsigned char shown[W * H * 4];
    memcpy(shown, rgba, sizeof shown);
    if (t < sound_flash_until) {   // say where the sound actually went (HDMI falls back to the speaker if it can't)
      const char *now = video_sound_name(vid);
      snprintf(flash, sizeof flash, "SOUND %s", video_playing(vid) ? now : (video_sound() == SOUND_HDMI ? "HDMI" : "SPEAKER"));
    }
    if (t < flash_until) font_draw(shown, W, H, (W - font_width(flash, 2)) / 2, H - 28, flash, 2, 235, 235, 235);
    if (enc_on(&rec))
      for (int y = 4; y < 12; y++)
        for (int x = W - 12; x < W - 4; x++) {
          const int ddx = 2 * x - (2 * W - 17), ddy = 2 * y - 15;
          if (ddx * ddx + ddy * ddy > 64) continue;
          unsigned char *d = shown + 4 * ((H - 1 - y) * W + x);
          d[0] = 230; d[1] = 30; d[2] = 30;
        }
    if (info) {
      char line[96], a[16], b[16];
      clock_str(a, sizeof a, video_pos(vid)); clock_str(b, sizeof b, video_duration(vid));
      snprintf(line, sizeof line, "%s / %s  %s DECODE  SOUND %s", a, b, video_decoder(vid), video_sound_name(vid));
      font_draw(shown, W, H, 4, 4, line, 1, 235, 235, 235);
      snprintf(line, sizeof line, "YAW %.0f PITCH %.0f FOV %.0f TILT %.0f%s%s KEY %d %s", yaw, pitch, fov, tilt,
               gyro ? " GYRO" : "", autolook && !gyro ? " AUTO" : "", last_key, VERSION);
      font_draw(shown, W, H, 4, 14, line, 1, 200, 200, 200);
      if (imu) {   // raw device-axis readings, for checking --imu-map
        float ac[3], gy[3];
        imu_raw(imu, ac, gy);
        snprintf(line, sizeof line, "ACC %.1f %.1f %.1f  GYR %.0f %.0f %.0f", ac[0], ac[1], ac[2], gy[0], gy[1], gy[2]);
        font_draw(shown, W, H, 4, 24, line, 1, 200, 200, 200);
      }
    }

    if (headless) {
      if (yuv && frame % every == 0) write_ppm(out_dir, frame / every, shown);
      if (yuv) frame++;
      if (frames_max && frame >= frames_max) running = 0;
    } else {
      display_show(&disp, shown);
    }

    const double left = 1.0 / fps - (now_s() - wall);
    if (left > 0) { struct timespec ts = { 0, (long)(left * 1e9) }; nanosleep(&ts, NULL); }
  }

  enc_stop(&rec);
  enc_stop(&live);
  imu_close(imu);
  video_close(vid);
  if (!headless) display_clear(&disp);
  free(rgba);
  return 0;
}
