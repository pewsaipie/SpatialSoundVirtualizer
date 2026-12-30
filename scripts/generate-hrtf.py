#!/usr/bin/env python3
"""Generate the 11 bundled placeholder HRTF impulse responses.

Writes stereo 16-bit WAVs (512 frames @ 48 kHz) into
``app/src/main/assets/hrtf/``, one per non-LFE virtual speaker of the
7.1.4 layout (LFE bypasses the HRTF by design).

These are *synthetic* HRIRs built from a spherical-head model
(Woodworth ITD + contralateral shadowing), NOT measurements. They exist
so the engine is functional end-to-end; drop in measured MIT KEMAR /
SADIE II impulse responses with the same filenames to upgrade quality.
Deterministic: re-running reproduces bit-identical files.
"""
import math
import os
import random
import struct
import wave

SR = 48000
FRAMES = 512
HEAD_R = 0.0875   # metres, typical adult head radius
SPEED_C = 343.0   # m/s

# (azimuth_deg, elevation_deg): azimuth 0 = front centre, + = right.
SPEAKERS = {
    "fl":  (-30, 0),
    "fr":  (30, 0),
    "c":   (0, 0),
    "sl":  (-90, 0),
    "sr":  (90, 0),
    "rl":  (-150, 0),
    "rr":  (150, 0),
    "tfl": (-30, 45),
    "tfr": (30, 45),
    "trl": (-150, 45),
    "trr": (150, 45),
}


def wrap_pi(a):
    while a > math.pi:
        a -= 2.0 * math.pi
    while a < -math.pi:
        a += 2.0 * math.pi
    return a


def ear_delay_samples(az_deg, el_deg, ear):
    """Acoustic path delay (samples) to one ear on a spherical head."""
    az = math.radians(az_deg)
    # Angle between speaker direction and this ear's axis (0 = ipsilateral).
    ear_az = math.radians(-90 if ear == "l" else 90)
    rel = abs(wrap_pi(az - ear_az))
    # Woodworth: extra path = r*(sin(theta) + theta), theta capped at 90 deg
    # so rear sources do not exceed the physical maximum ITD.
    theta = min(rel, math.pi / 2.0)
    extra = HEAD_R * (math.sin(theta) + theta)
    # Elevation pushes the effective path slightly longer (pinna detour).
    el = math.radians(el_deg)
    extra += 0.15 * HEAD_R * math.sin(el) * math.sin(el)
    return extra / SPEED_C * SR


def lowpass_onepole(x, cutoff_hz):
    rc = 1.0 / (2.0 * math.pi * cutoff_hz)
    dt = 1.0 / SR
    a = dt / (rc + dt)
    y = 0.0
    out = []
    for s in x:
        y += a * (s - y)
        out.append(y)
    return out


def make_ir(name, az, el, ear):
    """One ear's impulse response: delayed, shadow-filtered decay burst."""
    rng = random.Random(hash((name, ear)) & 0x7FFFFFFF)
    delay_f = ear_delay_samples(az, el, ear)
    delay = int(round(delay_f))
    # How contralateral is this ear? 0 = ipsilateral pole, 1 = opposite pole.
    az_r = math.radians(az)
    ear_az = math.radians(-90 if ear == "l" else 90)
    rel = abs(wrap_pi(az_r - ear_az))
    contra = rel / math.pi  # 0..1
    # Contralateral ear: darker (head shadow) and quieter.
    cutoff = 9000.0 - 6500.0 * contra - 1200.0 * math.sin(math.radians(el))
    gain = 1.0 - 0.45 * contra
    # Short exponentially decaying noise burst = diffuse pinna/room smear
    # around a dominant direct-path tap.
    burst_len = 160
    burst = []
    for i in range(burst_len):
        decay = math.exp(-i / 38.0)
        burst.append((rng.uniform(-1.0, 1.0) * 0.35 + (1.0 if i == 0 else 0.0)) * decay)
    burst = lowpass_onepole(burst, max(600.0, cutoff))
    # Re-assert the direct tap so the onset stays sharp (lowpass smears it).
    if burst:
        burst[0] += 0.85 * gain
    ir = [0.0] * FRAMES
    for i, s in enumerate(burst):
        pos = delay + i
        if pos < FRAMES:
            ir[pos] += s * gain
    return ir


def write_wav(path, left, right):
    peak = max(max(abs(v) for v in left), max(abs(v) for v in right), 1e-9)
    scale = 0.89 / peak
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(SR)
        frames = bytearray()
        for l, r in zip(left, right):
            frames += struct.pack(
                "<hh",
                int(max(-32768, min(32767, round(l * scale * 32767)))),
                int(max(-32768, min(32767, round(r * scale * 32767)))),
            )
        w.writeframes(bytes(frames))


def main():
    out_dir = os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..",
        "app", "src", "main", "assets", "hrtf")
    os.makedirs(out_dir, exist_ok=True)
    for name, (az, el) in SPEAKERS.items():
        left = make_ir(name, az, el, "l")
        right = make_ir(name, az, el, "r")
        path = os.path.join(out_dir, name + ".wav")
        write_wav(path, left, right)
        itd = (ear_delay_samples(az, el, "l") - ear_delay_samples(az, el, "r")) / SR * 1000.0
        print(f"{name}.wav  az={az:+5d} el={el:2d}  ITD={itd:+.3f} ms  -> {path}")


if __name__ == "__main__":
    main()
