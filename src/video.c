// Decoding: ffmpeg writes raw YUV420 frames to a pipe; a thread reads them and releases each one when its time
// comes, into a triple buffer the main loop picks the newest frame from. The soundtrack is a second ffmpeg
// decoding to PCM, which a second thread plays through ALSA, started when the first frame arrives.
//
// The sound is the clock: ALSA says exactly how much has reached the speaker, and each frame waits for the sound
// to get to it. (Timing the picture by the system clock instead lets the two drift apart over a few minutes,
// because the sound chip's crystal runs at very slightly its own speed.) Without sound, the system clock it is.
#include "video.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct Video {
  char path[1024];
  int w, h, audio;
  double fps, duration;
  size_t frame_size;
  uint8_t *buf[3];        // 0: being read, 1: newest ready, 2: being shown
  int fresh;              // buf[1] is newer than buf[2]
  pthread_mutex_t lock;
  pthread_t thread;
  int running, ended, hw;   // hw: 1 hardware, 0 software, -1 not yet known
  volatile int stop;
  pid_t vpid, apid;
  int vfd, afd;
  pthread_t athread;
  volatile int switch_sound;      // the sound output was changed: reopen on the new one
  char sound_name[16];            // where the sound is going now: SPEAKER, HDMI or OFF
  volatile int audio_live;        // the sound is playing and is the clock
  volatile double audio_clock;    // seconds of sound that have reached the speaker, this run
  double start_at;        // movie time of the first frame of this run
  double t0;              // wall clock when that frame was shown
  long shown;             // frames released this run
};

static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// Runs argv with stdout to a pipe (or /dev/null) and stderr to /dev/null. The child dies with this process.
static pid_t spawn(char *const argv[], int *out_fd) {
  int p[2] = { -1, -1 };
  if (out_fd && pipe(p) < 0) return -1;
  const pid_t parent = getpid();
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() != parent) _exit(1);
    int null = open("/dev/null", O_RDWR);
    if (out_fd) { dup2(p[1], 1); close(p[0]); close(p[1]); }
    else dup2(null, 1);
    dup2(null, 2);
    dup2(null, 0);
    execvp(argv[0], argv);
    _exit(127);
  }
  if (out_fd) { close(p[1]); *out_fd = p[0]; }
  return pid;
}

static void kill_wait(pid_t *pid) {
  if (*pid > 0) { kill(*pid, SIGTERM); waitpid(*pid, NULL, 0); }
  *pid = 0;
}

Video *video_open(const char *path, int audio) {
  char cmd[1200];
  snprintf(cmd, sizeof cmd,
           "ffprobe -v error -select_streams v:0 -show_entries stream=width,height,r_frame_rate:format=duration "
           "-of default=noprint_wrappers=1 '%s' 2>/dev/null", path);
  FILE *f = popen(cmd, "r");
  if (!f) return NULL;
  int w = 0, h = 0, num = 0, den = 1;
  double dur = 0;
  char line[256];
  while (fgets(line, sizeof line, f)) {
    sscanf(line, "width=%d", &w);
    sscanf(line, "height=%d", &h);
    sscanf(line, "r_frame_rate=%d/%d", &num, &den);
    sscanf(line, "duration=%lf", &dur);
  }
  pclose(f);
  if (w <= 0 || h <= 0 || num <= 0 || den <= 0) return NULL;
  Video *v = calloc(1, sizeof *v);
  snprintf(v->path, sizeof v->path, "%s", path);
  v->w = w; v->h = h; v->fps = (double)num / den; v->duration = dur; v->audio = audio;
  v->frame_size = (size_t)w * h + 2 * (size_t)((w + 1) / 2) * ((h + 1) / 2);
  for (int i = 0; i < 3; i++) v->buf[i] = malloc(v->frame_size);
  pthread_mutex_init(&v->lock, NULL);
  v->hw = -1; v->vfd = -1; v->afd = -1;
  return v;
}

int video_w(const Video *v) { return v->w; }
int video_h(const Video *v) { return v->h; }
double video_duration(const Video *v) { return v->duration; }
const char *video_decoder(const Video *v) { return v->hw < 0 ? "starting" : v->hw ? "hardware" : "software"; }
int video_playing(const Video *v) { return v->running; }

static pid_t start_decoder(Video *v, double at, int hw, int *fd) {
  char ss[32];
  snprintf(ss, sizeof ss, "%.3f", at);
  char *hwargs[] = { "ffmpeg", "-hide_banner", "-loglevel", "error", "-c:v", "h264_v4l2m2m", "-ss", ss, "-i", v->path,
                     "-an", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-", NULL };
  char *swargs[] = { "ffmpeg", "-hide_banner", "-loglevel", "error", "-threads", "4", "-ss", ss, "-i", v->path,
                     "-an", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-", NULL };
  return spawn(hw ? hwargs : swargs, fd);
}

#define RATE 48000

// Where sound goes: the Cardputer's own speaker (or headphones, which its codec switches to by itself), or HDMI.
static volatile int sound_out = SOUND_SPEAKER;

static int try_pcm(snd_pcm_t **pcm, const char *name) {
  for (int tries = 0; tries < 5; tries++) {   // the launcher's own sounds can hold the device for a moment
    *pcm = NULL;
    const int e = snd_pcm_open(pcm, name, SND_PCM_STREAM_PLAYBACK, 0);
    if (e == 0) {
      if (snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, RATE, 1, 120000) == 0) {
        fprintf(stderr, "dome-zero: sound on %s\n", name);
        return 1;
      }
      snd_pcm_close(*pcm); *pcm = NULL;
      return 0;
    }
    if (e != -EBUSY) return 0;
    usleep(200000);
  }
  return 0;
}

// Opens the chosen output. ALSA's "default" is card 0, which on some images is the HDMI port, so the cards are
// picked by name instead. DOME_AUDIO=<alsa device> overrides it all. Returns the output opened, or -1.
static int open_sound(snd_pcm_t **pcm, int out) {
  const char *want = getenv("DOME_AUDIO");
  if (want && *want && try_pcm(pcm, want)) return out;
  for (int card = 0; card < 8; card++) {
    char path[64], id[64] = "";
    snprintf(path, sizeof path, "/proc/asound/card%d/id", card);
    FILE *f = fopen(path, "r");
    if (!f) continue;
    if (!fgets(id, sizeof id, f)) id[0] = 0;
    fclose(f);
    id[strcspn(id, "\r\n")] = 0;
    char low[64];
    size_t i = 0;
    for (; id[i] && i < sizeof low - 1; i++) low[i] = (char)tolower((unsigned char)id[i]);
    low[i] = 0;
    if (!id[0] || (strstr(low, "hdmi") != NULL) != (out == SOUND_HDMI)) continue;
    static const char *kinds[] = { "default", "plughw", "hdmi" };
    for (int k = 0; k < 3; k++) {
      char name[96];
      snprintf(name, sizeof name, "%s:CARD=%s", kinds[k], id);
      if (try_pcm(pcm, name)) return out;
    }
  }
  return out == SOUND_SPEAKER && try_pcm(pcm, "default") ? out : -1;
}

static void set_name(Video *v, int out) {
  snprintf(v->sound_name, sizeof v->sound_name, "%s", out == SOUND_HDMI ? "HDMI" : out == SOUND_SPEAKER ? "SPEAKER" : "OFF");
}

void video_sound_set(int out) { sound_out = out == SOUND_HDMI ? SOUND_HDMI : SOUND_SPEAKER; }
int video_sound(void) { return sound_out; }

const char *video_sound_switch(Video *v) {
  sound_out = sound_out == SOUND_HDMI ? SOUND_SPEAKER : SOUND_HDMI;
  if (v && v->athread && v->audio_live) { v->switch_sound = 1; return sound_out == SOUND_HDMI ? "HDMI" : "SPEAKER"; }
  return sound_out == SOUND_HDMI ? "HDMI" : "SPEAKER";   // takes effect when playing starts
}

const char *video_sound_name(const Video *v) { return v && v->sound_name[0] ? v->sound_name : "OFF"; }

static void *audio_player(void *arg) {
  Video *v = arg;
  snd_pcm_t *pcm = NULL;
  int out = open_sound(&pcm, sound_out);
  if (out < 0 && sound_out == SOUND_HDMI) out = open_sound(&pcm, SOUND_SPEAKER);   // nothing on HDMI: the speaker
  if (out < 0) {
    set_name(v, -1);
    fprintf(stderr, "dome-zero: no sound device, timing by the system clock\n");
    return NULL;
  }
  set_name(v, out);
  v->switch_sound = 0;
  static int16_t buf[2 * 1024];
  long written = 0;   // frames handed to ALSA this run
  v->audio_clock = 0;
  v->audio_live = 1;
  while (!v->stop) {
    size_t got = 0;
    while (got < sizeof buf && !v->stop) {
      ssize_t r = read(v->afd, (char *)buf + got, sizeof buf - got);
      if (r > 0) got += r;
      else if (r < 0 && errno == EINTR) continue;
      else break;
    }
    const long frames = got / 4;
    if (frames == 0) break;   // end of the soundtrack
    long off = 0;
    while (off < frames && !v->stop) {
      if (v->switch_sound) {   // move to the other output without losing the place
        v->switch_sound = 0;
        snd_pcm_sframes_t queued = 0;
        if (snd_pcm_delay(pcm, &queued) < 0 || queued < 0) queued = 0;
        snd_pcm_drop(pcm);
        snd_pcm_close(pcm);
        pcm = NULL;
        written -= queued;   // dropped before they were heard: the clock carries on from what was heard
        int now_out = open_sound(&pcm, sound_out);
        if (now_out < 0) {   // that output can't be opened: back to the one that worked
          fprintf(stderr, "dome-zero: can't play sound on %s\n", sound_out == SOUND_HDMI ? "HDMI" : "the speaker");
          now_out = open_sound(&pcm, out);
          sound_out = out;
        }
        if (now_out < 0) break;
        out = now_out;
        set_name(v, out);
      }
      snd_pcm_sframes_t w = snd_pcm_writei(pcm, buf + 2 * off, frames - off);
      if (w < 0) { w = snd_pcm_recover(pcm, (int)w, 1); if (w < 0) break; continue; }
      off += w;
      written += w;
      snd_pcm_sframes_t delay = 0;
      if (snd_pcm_delay(pcm, &delay) < 0) delay = 0;
      v->audio_clock = (double)(written - delay) / RATE;
    }
    if (!pcm) break;   // lost the sound device while switching
  }
  v->audio_live = 0;   // ended or stopped: the frames go back to the system clock
  if (pcm) {
    if (v->stop) snd_pcm_drop(pcm); else snd_pcm_drain(pcm);
    snd_pcm_close(pcm);
  }
  return NULL;
}

static void start_audio(Video *v, double at) {
  if (!v->audio) return;
  char ss[32];
  snprintf(ss, sizeof ss, "%.3f", at);
  char *args[] = { "ffmpeg", "-hide_banner", "-loglevel", "error", "-ss", ss, "-i", v->path,
                   "-vn", "-f", "s16le", "-ac", "2", "-ar", "48000", "-", NULL };
  v->apid = spawn(args, &v->afd);
  if (v->apid <= 0) return;
  if (pthread_create(&v->athread, NULL, audio_player, v) != 0) { close(v->afd); kill_wait(&v->apid); v->athread = 0; }
}

static int read_frame(int fd, uint8_t *dst, size_t n, volatile int *stop) {
  size_t got = 0;
  while (got < n && !*stop) {
    ssize_t r = read(fd, dst + got, n - got);
    if (r > 0) got += r;
    else if (r < 0 && errno == EINTR) continue;
    else return 0;
  }
  return got == n;
}

static void *reader(void *arg) {
  Video *v = arg;
  // Try the hardware decoder first; if it gives nothing, fall back to software for good.
  for (int attempt = 0; attempt < 2 && !v->stop; attempt++) {
    const int hw = v->hw < 0 ? attempt == 0 : v->hw;
    v->vpid = start_decoder(v, v->start_at, hw, &v->vfd);
    if (v->vpid < 0) break;
    long n = 0;
    while (!v->stop && read_frame(v->vfd, v->buf[0], v->frame_size, &v->stop)) {
      if (n == 0) {   // first frame: start the clock and the sound together
        v->hw = hw;
        v->t0 = now();
        start_audio(v, v->start_at);
        // give the sound a moment to start, so the clock it keeps is there for the next frame
        for (int i = 0; i < 100 && v->audio && v->athread && !v->audio_live && !v->stop; i++) usleep(10000);
      } else if (v->audio_live) {   // wait for the sound to reach this frame
        const double due = n / v->fps;
        while (v->audio_live && !v->stop && v->audio_clock < due) usleep(3000);
        if (!v->audio_live) v->t0 = now() - due;   // the sound ended: carry on by the system clock from here
      } else {
        const double due = v->t0 + n / v->fps, wait = due - now();
        if (wait > 0) { struct timespec ts = { (time_t)wait, (long)((wait - (time_t)wait) * 1e9) }; nanosleep(&ts, NULL); }
      }
      pthread_mutex_lock(&v->lock);
      uint8_t *t = v->buf[1]; v->buf[1] = v->buf[0]; v->buf[0] = t;
      v->fresh = 1;
      v->shown = ++n;
      pthread_mutex_unlock(&v->lock);
    }
    close(v->vfd); v->vfd = -1;
    kill_wait(&v->vpid);
    if (n > 0) { if (!v->stop) v->ended = 1; break; }   // played (to the end, unless stopped)
    if (v->hw >= 0) break;                              // the known decoder failed: give up
  }
  v->running = 0;
  return NULL;
}

int video_start(Video *v, double at) {
  video_stop(v);
  if (at < 0) at = 0;
  if (v->duration > 0 && at >= v->duration) at = 0;
  v->start_at = at; v->shown = 0; v->ended = 0; v->stop = 0; v->running = 1;
  if (pthread_create(&v->thread, NULL, reader, v) != 0) { v->running = 0; return 0; }
  return 1;
}

double video_pos(const Video *v) { return v->start_at + v->shown / v->fps; }

void video_stop(Video *v) {
  if (v->running || v->thread) {
    const double pos = video_pos(v);
    v->stop = 1;
    if (v->vpid > 0) kill(v->vpid, SIGTERM);   // unblocks the reader
    if (v->thread) pthread_join(v->thread, NULL);
    v->thread = 0;
    v->start_at = pos; v->shown = 0;
  }
  v->stop = 1;
  if (v->apid > 0) kill(v->apid, SIGTERM);   // unblocks the player
  if (v->athread) { pthread_join(v->athread, NULL); v->athread = 0; }
  if (v->afd >= 0) { close(v->afd); v->afd = -1; }
  kill_wait(&v->apid);
  v->audio_live = 0;
  v->running = 0;
}

int video_ended(Video *v) { return v->ended; }

const uint8_t *video_frame(Video *v) {
  pthread_mutex_lock(&v->lock);
  if (v->fresh) { uint8_t *t = v->buf[2]; v->buf[2] = v->buf[1]; v->buf[1] = t; v->fresh = 0; }
  pthread_mutex_unlock(&v->lock);
  return v->shown > 0 || v->ended || !v->running ? v->buf[2] : NULL;
}

void video_close(Video *v) {
  if (!v) return;
  video_stop(v);
  for (int i = 0; i < 3; i++) free(v->buf[i]);
  pthread_mutex_destroy(&v->lock);
  free(v);
}
