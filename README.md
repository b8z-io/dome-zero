# Dome Zero

A window into a fulldome film, on the [M5Stack CardputerZero](https://docs.m5stack.com/en/CardputerZero).

Planetarium films are made as **domemasters**: a square movie holding the whole hemisphere of the dome as a
180-degree fisheye. Dome Zero plays one and shows the part of the dome you'd see sitting in the middle of the
theatre, looking wherever you steer: along the horizon, round to the back, straight up at the zenith. The
soundtrack plays alongside. Leave it alone and it gazes around on its own.

Made for [Another Distraction](https://github.com/b8z-io/anotherdistraction_dome_v1), a generative fulldome piece
about attention, but it plays any domemaster.

Built with [Claude](https://claude.ai) (Anthropic's AI): I came up with it, directed it and tested it on the
hardware; Claude wrote most of the code.

![The whole domemaster with Dome Zero's window outlined, beside what the CardputerZero shows](docs/media/explained.webp)

*Left: one frame of Another Distraction as a domemaster, the whole dome. Right: what the CardputerZero shows when
you point it at the outlined part.*

![Four Dome Zero screenshots: a green comet, the supernova ring, Jack London's Credo, and a flying-theatre view](docs/media/stills.webp)

*Screenshots of the 320x170 screen, scaled up 4x: a comet breaking away, the supernova, Jack London's Credo
across the dome, and the same comet with the dome tilted to 90 degrees like a flying theatre.*

![Four views of the test chart](docs/media/chart-views.png)

*The test chart (`tools/test_dome.py`) seen looking forward, right, back and straight up.*

## Controls

**Hold it up and look around:** with the motion sensor (BMI270), the window follows the device. Tilt it up to
look up at the zenith, turn round to see the back of the dome. Wherever it points when it starts is the front. When
someone new takes it, sitting a different way, they point it ahead of them and press **R**: that becomes the front
(*FRONT IS HERE*). Up and down always follow gravity.

**Fn + F / Z / X / C** (the arrows; F Z X C work on their own too) nudge the view, or steer it with the gyro off ·
**I** / **O** zoom in / out · **G** gyro on/off · **R** reset the view · **A** auto look-around (gyro off) ·
**Space** pause · **B** / **N** back / forward 10 s · **S** snapshot · **V** record · **D** info · **Q** or **Esc**
quit.

**Sound:** **H** switches the soundtrack between the Cardputer's speaker and HDMI, while it plays, and remembers
the choice. Headphones in the 3.5 mm jack take over from the speaker by themselves. If HDMI has nowhere to play,
it stays on the speaker. **D** shows where the sound is going. `DOME_AUDIO=<ALSA device>` picks any device by hand.

**Dome tilt:** **T** steps through how the dome is hung, and the choice is kept for next time:

- **0°, a planetarium:** the zenith is straight overhead.
- **15° and 30°, tilted domes:** the dome leans forward, so the action sits lower in front of you.
- **90°, a flying theatre:** the zenith is straight ahead, and the domemaster's front edge comes down to the floor.

`--tilt DEG` sets any angle. The gyro still follows the real room: look straight ahead in a flying theatre and
you're looking at the middle of the picture.

## Install

On the CardputerZero:

```sh
rm -rf /tmp/dome-zero && mkdir /tmp/dome-zero &&
curl -fsSL https://github.com/b8z-io/dome-zero/releases/download/latest/dome-zero.tar.gz | tar -xz -C /tmp/dome-zero &&
sudo /tmp/dome-zero/install.sh
```

Then put a domemaster `.mp4` in `~/Videos/dome/` (the first one, alphabetically, is played), or pass a path:
`dome-zero ~/films/piece.mp4`. From your computer, `package/deploy.sh pi@<device> dome.mp4` does both.

## Getting a movie ready

The Cardputer's hardware decoder is happiest with 1024x1024 H.264 at a sensible bitrate, which is also as sharp as
the screen can use: a 60-degree window across 320 pixels shows about 5.3 pixels per degree, and a 1024 domemaster
holds 5.7. `tools/prepare.sh` converts anything:

```sh
tools/prepare.sh my-domemaster.mp4 dome.mp4
```

For Another Distraction, render it straight at 1024 with its soundtrack:

```sh
python score.py
python render.py --range 0 289 --res 1024 --ss 2 --stream dome-1024.mp4 --movie h264 --audio score/mix_stereo.wav
```

## How it works

- **`src/video.c`**: ffmpeg decodes the movie, on the Pi's hardware H.264 decoder (`h264_v4l2m2m`) and falling
  back to software if that won't start, into raw YUV420 on a pipe. A thread releases each frame when its time
  comes, so playback runs at the movie's own pace; a second ffmpeg plays the soundtrack to ALSA, started with the
  first frame so they begin together. The sound is the clock: ALSA reports exactly how much has reached the
  speaker, and each frame waits for the sound to get to it, so the two can't drift apart (timing the picture by
  the system clock lets them creep apart over a few minutes). Pausing and seeking restart both.
- **`src/imu.c`**: the BMI270's gyro and accelerometer, read through Linux IIO about 200 times a second and fused
  with a Mahony filter (gravity keeps the tilt honest; turning is the gyro alone, so it can drift slowly). The
  view is the direction the device's back is facing. `--imu-map` (or `DOME_IMU_MAP`) says how the sensor's axes
  sit on the board.
- **`src/main.c`**: for each of the screen's 320x170 pixels, the direction it looks in (from the view's yaw, pitch
  and field of view) becomes a point on the fisheye: distance from the centre is proportional to the angle from the
  zenith (equidistant), and the bottom of the frame is the front, as in the dome piece's own shader. The frame is
  sampled there (bilinear, BT.601 YUV to RGB) on the CPU across all four cores; no GPU uploads needed.
- **`src/device.c`**, **`src/font.c`**, **`src/capture.c`**: the screen, keyboard, labels, snapshots, recording
  and streaming, shared with [Wake Zero](https://github.com/b8z-io/wake-zero). `--stream udp://<computer>:5000`
  sends the window to VLC or OBS.

## Building and testing

```sh
make
python3 tools/test_dome.py test/chart.mp4                          # an orientation chart domemaster
./dome-zero test/chart.mp4 --view 90,10 --out /tmp/frames --frames 60   # headless: PPM frames
```

CI does both, builds the arm64 binary on Debian trixie and publishes it as the `latest` release.

## Support

If it made you smile, you can [buy me a coffee](https://buymeacoffee.com/batesyboy) or
[sponsor me on GitHub](https://github.com/sponsors/b8z-io). More: [socials.batesyboy.com](https://socials.batesyboy.com).
