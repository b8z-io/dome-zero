// The CardputerZero's motion sensor (BMI270: gyro and accelerometer, through Linux IIO), fused into which way the
// device is pointing, so the view can follow it.
#pragma once

typedef struct Imu Imu;

// map: how the sensor's axes line up with the device's (x right along the screen, y up the screen, z out of the
// screen towards you), e.g. "x,y,z" or "-y,x,z". NULL if there's no sensor.
Imu *imu_open(const char *map);
// Where the back of the device is looking: yaw (degrees, relative to where it pointed at start, positive turning
// right) and pitch (degrees up from the horizon). 0 until the sensor has settled.
int imu_view(Imu *m, float *yaw, float *pitch);
void imu_raw(Imu *m, float acc[3], float gyro[3]);   // device axes: m/s^2 and degrees/s, for the info line
void imu_close(Imu *m);
