#!/usr/bin/env python3
"""A test domemaster: an orientation chart in the same projection as the dome piece (180-degree equidistant
fisheye, centre = zenith, bottom of frame = front, right of frame = the audience's right). Rings every 15 degrees
of elevation, spokes every 30 degrees of azimuth, FRONT / RIGHT / BACK / LEFT on the horizon, ZENITH overhead and
a dot that circles at 30 degrees up, so playback is visible. With a quiet tone, so the sound path is tested too.

    python3 tools/test_dome.py test/chart.mp4 [--res 1024] [--seconds 10]
"""
import argparse, math, subprocess
import numpy as np
from PIL import Image, ImageDraw, ImageFont

ap = argparse.ArgumentParser()
ap.add_argument("out")
ap.add_argument("--res", type=int, default=1024)
ap.add_argument("--seconds", type=float, default=10)
a = ap.parse_args()
R, fps = a.res, 30

def to_px(az, el):   # azimuth (0 front, 90 right) and elevation, degrees -> image x, y (y down)
    r = (90 - el) / 90
    px, py = r * math.sin(math.radians(az)), -r * math.cos(math.radians(az))   # py < 0 = front = image bottom
    return (px + 1) / 2 * R, (1 - py) / 2 * R

y, x = np.mgrid[0:R, 0:R].astype(np.float32)
px, py = (x + 0.5) / R * 2 - 1, 1 - (y + 0.5) / R * 2
r = np.hypot(px, py)
el = 90 - r * 90
az = np.degrees(np.arctan2(px, -py)) % 360
base = np.zeros((R, R, 3), np.float32)
hue = az / 360 * 2 * math.pi
for k, off in enumerate((0, 2.094, 4.189)):   # colour wheel by azimuth, brighter overhead
    base[..., k] = 0.25 + 0.2 * np.cos(hue - off)
base *= (0.5 + 0.5 * (el / 90))[..., None]
line = (np.abs((el + 7.5) % 15 - 7.5) < 0.35) | (np.abs((az + 15) % 30 - 15) < 0.4 * (1 + 2 * (r < 0.15)))
base[line] = 0.85
base[r > 1] = 0
img0 = Image.fromarray((base * 255).astype(np.uint8))
d = ImageDraw.Draw(img0)
try:
    font = ImageFont.truetype("DejaVuSans-Bold.ttf", R // 22)
except OSError:
    font = ImageFont.load_default()
for name, azd in (("FRONT", 0), ("RIGHT", 90), ("BACK", 180), ("LEFT", 270)):
    for el_ in (8, 40):
        cx, cy = to_px(azd, el_)
        d.text((cx, cy), name, fill=(255, 255, 255), font=font, anchor="mm")
d.text((R / 2, R / 2), "ZENITH", fill=(255, 240, 120), font=font, anchor="mm")

n = int(a.seconds * fps)
ff = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{R}x{R}", "-r", str(fps),
                       "-i", "-", "-f", "lavfi", "-i", f"sine=frequency=330:duration={a.seconds}", "-af", "volume=0.15",
                       "-c:v", "libx264", "-preset", "veryfast", "-crf", "20", "-g", str(fps), "-pix_fmt", "yuv420p",
                       "-c:a", "aac", "-shortest", a.out], stdin=subprocess.PIPE)
for i in range(n):
    im = img0.copy()
    dd = ImageDraw.Draw(im)
    cx, cy = to_px(i / n * 360, 30)
    dd.ellipse((cx - R / 60, cy - R / 60, cx + R / 60, cy + R / 60), fill=(255, 60, 60))
    ff.stdin.write(im.tobytes())
ff.stdin.close()
ff.wait()
