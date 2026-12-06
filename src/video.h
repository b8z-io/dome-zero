// A domemaster movie, decoded by ffmpeg (the Pi's hardware H.264 decoder when it can, software otherwise) into
// YUV420 frames at real-time pace, with its soundtrack played alongside through ALSA.
#pragma once
#include <stdint.h>

typedef struct Video Video;

Video *video_open(const char *path, int audio);   // NULL if ffprobe can't read it
int video_w(const Video *v);
int video_h(const Video *v);
double video_duration(const Video *v);
const char *video_decoder(const Video *v);        // "hardware", "software" or "starting"

int video_start(Video *v, double at);   // decode (and play) from at seconds
void video_stop(Video *v);              // stops decoding and sound; video_pos() stays where it was
double video_pos(const Video *v);       // seconds into the movie being shown
int video_playing(const Video *v);
int video_ended(Video *v);              // played to the end since the last start
// The newest frame (Y plane then U and V at half size), or NULL before the first one. Valid until the next call.
const uint8_t *video_frame(Video *v);
void video_close(Video *v);

// Sound output: the Cardputer's speaker (headphones too, when plugged in) or HDMI.
enum { SOUND_SPEAKER = 0, SOUND_HDMI = 1 };
void video_sound_set(int out);                 // before playing: the output to start on
int video_sound(void);                         // the output chosen
const char *video_sound_switch(Video *v);      // to the other output, while playing too; returns its name
const char *video_sound_name(const Video *v);  // where sound is actually going: SPEAKER, HDMI or OFF
