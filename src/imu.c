// Motion: a thread reads the BMI270's gyro and accelerometer from sysfs (about 200 times a second), maps them onto
// the device's axes and runs a Mahony filter: the gyro turns the estimate, gravity from the accelerometer pulls
// its tilt back into line. The view is the device's back direction in that estimate. There's no compass in the
// loop, so turning left and right is the gyro alone (its bias measured in the first half second, so hold still).
#include "imu.h"

#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct Imu {
  int fd[6];            // accel x y z, anglvel x y z
  float ascale, gscale;
  int axis[3], sign[3]; // device axis i = sign[i] * sensor axis axis[i]
  pthread_t thread;
  pthread_mutex_t lock;
  volatile int stop, ready;
  float q[4];           // device -> world (z up)
  float acc[3], gyro[3];
};

static float read_float(const char *path) {
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  float v = 0;
  if (fscanf(f, "%f", &v) != 1) v = 0;
  fclose(f);
  return v;
}

static int read_int(int fd) {
  char b[32];
  ssize_t n = pread(fd, b, sizeof b - 1, 0);
  if (n <= 0) return 0;
  b[n] = 0;
  return atoi(b);
}

static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void parse_map(Imu *m, const char *map) {
  for (int i = 0; i < 3; i++) { m->axis[i] = i; m->sign[i] = 1; }
  if (!map) return;
  int i = 0;
  for (const char *p = map; *p && i < 3; p++) {
    int s = 1;
    if (*p == '-') { s = -1; p++; } else if (*p == '+') p++;
    if (*p >= 'x' && *p <= 'z') { m->axis[i] = *p - 'x'; m->sign[i] = s; i++; }
  }
}

static void sample(Imu *m, float a[3], float g[3]) {
  float sa[3], sg[3];
  for (int k = 0; k < 3; k++) {
    sa[k] = read_int(m->fd[k]) * m->ascale;
    sg[k] = read_int(m->fd[3 + k]) * m->gscale;   // IIO angular velocity is in rad/s
  }
  for (int i = 0; i < 3; i++) { a[i] = m->sign[i] * sa[m->axis[i]]; g[i] = m->sign[i] * sg[m->axis[i]]; }
}

// One Mahony step (no magnetometer). q rotates device vectors into the world, z up.
static void mahony(float q[4], const float g_in[3], const float a_in[3], float dt) {
  float gx = g_in[0], gy = g_in[1], gz = g_in[2];
  float an = sqrtf(a_in[0] * a_in[0] + a_in[1] * a_in[1] + a_in[2] * a_in[2]);
  const float kp = 1.2f;
  if (an > 1e-3f) {
    const float ax = a_in[0] / an, ay = a_in[1] / an, az = a_in[2] / an;
    // where the estimate thinks "up" is, in device axes
    const float vx = 2 * (q[1] * q[3] - q[0] * q[2]), vy = 2 * (q[0] * q[1] + q[2] * q[3]);
    const float vz = q[0] * q[0] - q[1] * q[1] - q[2] * q[2] + q[3] * q[3];
    // trust gravity less while the device is being shaken about
    const float w = fabsf(an - 9.81f) < 2.5f ? 1 : 0.1f;
    gx += kp * w * (ay * vz - az * vy);
    gy += kp * w * (az * vx - ax * vz);
    gz += kp * w * (ax * vy - ay * vx);
  }
  const float h = 0.5f * dt, q0 = q[0], q1 = q[1], q2 = q[2], q3 = q[3];
  q[0] += (-q1 * gx - q2 * gy - q3 * gz) * h;
  q[1] += (q0 * gx + q2 * gz - q3 * gy) * h;
  q[2] += (q0 * gy - q1 * gz + q3 * gx) * h;
  q[3] += (q0 * gz + q1 * gy - q2 * gx) * h;
  const float n = 1 / sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  for (int i = 0; i < 4; i++) q[i] *= n;
}

static void *run(void *arg) {
  Imu *m = arg;
  float bias[3] = { 0 }, a[3], g[3];
  int n = 0;
  double t0 = now(), last = t0;
  // Settle: average the gyro while held still for its bias, and start the estimate level with gravity.
  while (!m->stop && now() - t0 < 0.5) {
    sample(m, a, g);
    for (int k = 0; k < 3; k++) bias[k] += g[k];
    n++;
    usleep(5000);
  }
  for (int k = 0; k < 3; k++) bias[k] = n ? bias[k] / n : 0;
  float q[4] = { 1, 0, 0, 0 };
  for (int i = 0; i < 400; i++) { const float z[3] = { 0, 0, 0 }; mahony(q, z, a, 0.02f); }   // snap to gravity
  pthread_mutex_lock(&m->lock);
  memcpy(m->q, q, sizeof q);
  m->ready = 1;
  pthread_mutex_unlock(&m->lock);
  last = now();
  while (!m->stop) {
    sample(m, a, g);
    const double t = now();
    float dt = (float)(t - last);
    last = t;
    if (dt > 0.05f) dt = 0.05f;
    for (int k = 0; k < 3; k++) g[k] -= bias[k];
    mahony(q, g, a, dt);
    pthread_mutex_lock(&m->lock);
    memcpy(m->q, q, sizeof q);
    memcpy(m->acc, a, sizeof m->acc);
    for (int k = 0; k < 3; k++) m->gyro[k] = g[k] * 57.29578f;
    pthread_mutex_unlock(&m->lock);
    usleep(4000);
  }
  return NULL;
}

Imu *imu_open(const char *map) {
  DIR *d = opendir("/sys/bus/iio/devices");
  if (!d) return NULL;
  char dir[300] = "";
  struct dirent *e;
  while ((e = readdir(d))) {
    char p[300], name[64] = "";
    snprintf(p, sizeof p, "/sys/bus/iio/devices/%s/name", e->d_name);
    FILE *f = fopen(p, "r");
    if (!f) continue;
    if (fgets(name, sizeof name, f) && !strncmp(name, "bmi270", 6)) snprintf(dir, sizeof dir, "/sys/bus/iio/devices/%s", e->d_name);
    fclose(f);
  }
  closedir(d);
  if (!dir[0]) return NULL;
  Imu *m = calloc(1, sizeof *m);
  const char *files[6] = { "in_accel_x_raw", "in_accel_y_raw", "in_accel_z_raw", "in_anglvel_x_raw", "in_anglvel_y_raw", "in_anglvel_z_raw" };
  char p[400];
  for (int i = 0; i < 6; i++) {
    snprintf(p, sizeof p, "%s/%s", dir, files[i]);
    m->fd[i] = open(p, O_RDONLY);
    if (m->fd[i] < 0) { for (int k = 0; k < i; k++) close(m->fd[k]); free(m); return NULL; }
  }
  snprintf(p, sizeof p, "%s/in_accel_scale", dir); m->ascale = read_float(p);
  snprintf(p, sizeof p, "%s/in_anglvel_scale", dir); m->gscale = read_float(p);
  parse_map(m, map);
  m->q[0] = 1;
  pthread_mutex_init(&m->lock, NULL);
  if (pthread_create(&m->thread, NULL, run, m) != 0) { imu_close(m); return NULL; }
  return m;
}

// The device's back (-z) and top (+y), turned into the world.
int imu_view(Imu *m, float *yaw, float *pitch) {
  float q[4];
  pthread_mutex_lock(&m->lock);
  memcpy(q, m->q, sizeof q);
  const int ready = m->ready;
  pthread_mutex_unlock(&m->lock);
  if (!ready) return 0;
  const float R[3][3] = {
    { 1 - 2 * (q[2] * q[2] + q[3] * q[3]), 2 * (q[1] * q[2] - q[0] * q[3]), 2 * (q[1] * q[3] + q[0] * q[2]) },
    { 2 * (q[1] * q[2] + q[0] * q[3]), 1 - 2 * (q[1] * q[1] + q[3] * q[3]), 2 * (q[2] * q[3] - q[0] * q[1]) },
    { 2 * (q[1] * q[3] - q[0] * q[2]), 2 * (q[2] * q[3] + q[0] * q[1]), 1 - 2 * (q[1] * q[1] + q[2] * q[2]) },
  };
  const float f[3] = { -R[0][2], -R[1][2], -R[2][2] };   // device -z (out of the back)
  const float u[3] = { R[0][1], R[1][1], R[2][1] };      // device +y (top edge)
  *pitch = asinf(f[2] < -1 ? -1 : f[2] > 1 ? 1 : f[2]) * 57.29578f;
  // Heading from the back's direction, handing over to the top edge's (reversed) as you look up, so it stays
  // steady overhead.
  const float hx = f[0] - u[0], hy = f[1] - u[1];
  *yaw = atan2f(hx, hy) * 57.29578f;
  return 1;
}

void imu_raw(Imu *m, float acc[3], float gyro[3]) {
  pthread_mutex_lock(&m->lock);
  memcpy(acc, m->acc, sizeof m->acc);
  memcpy(gyro, m->gyro, sizeof m->gyro);
  pthread_mutex_unlock(&m->lock);
}

void imu_close(Imu *m) {
  if (!m) return;
  m->stop = 1;
  if (m->thread) pthread_join(m->thread, NULL);
  for (int i = 0; i < 6; i++) if (m->fd[i] > 0) close(m->fd[i]);
  pthread_mutex_destroy(&m->lock);
  free(m);
}
