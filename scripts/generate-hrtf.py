#!/usr/bin/env python3
"""Generate the 11 bundled placeholder HRTF impulse responses (v2).

Writes stereo 16-bit WAVs (512 frames @ 48 kHz) into
``app/src/main/assets/hrtf/``, one per non-LFE virtual speaker of the
7.1.4 layout (LFE bypasses the HRTF by design).

v2 uses *clean* synthetic HRIRs (the v1 noise-burst IRs sounded grainy
and hissy): a fractional-delay direct path (windowed sinc, Woodworth
ITD), contralateral head-shadow lowpass, and a gentle pinna notch whose
frequency rises with elevation. No random-noise bursts anywhere, so the
responses colour the spectrum smoothly like a real direct-path HRIR.
They are still *synthetic*, not measurements — drop in measured MIT
KEMAR / SADIE II impulse responses with the same filenames to upgrade.
Deterministic: re-running reproduces bit-identical files.
"""
import math
import os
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
    ear_az = math.radians(-90 if ear == "l" else 90)
    rel = abs(wrap_pi(az - ear_az))
    # Woodworth: extra path = r*(sin(theta) + theta), theta capped at 90 deg
    # so rear sources do not exceed the physical maximum ITD.
    theta = min(rel, math.pi / 2.0)
    extra = HEAD_R * (math.sin(theta) + theta)
    el = math.radians(el_deg)
    extra += 0.15 * HEAD_R * math.sin(el) * math.sin(el)
    return extra / SPEED_C * SR


def contra_factor(az_deg, ear):
    """0 = ipsilateral pole, 1 = opposite pole, for this ear."""
    ear_az = math.radians(-90 if ear == "l" else 90)
    rel = abs(wrap_pi(math.radians(az_deg) - ear_az))
    return rel / math.pi


def i0(x):
    """Modified Bessel function I0 via its power series."""
    total = 1.0
    term = 1.0
    xx = (x * x) / 4.0
    for k in range(1, 40):
        term *= xx / (k * k)
        total += term
        if term < 1e-15:
            break
    return total


def fractional_delay_kernel(delay, half_len=32, beta=8.0):
    """Windowed-sinc fractional delay impulse response (512 taps)."""
    ir = [0.0] * FRAMES
    denom = i0(beta)
    s = 0.0
    for i in range(FRAMES):
        t = i - delay
        if abs(t) >= half_len:
            continue
        if abs(t) < 1e-9:
            v = 1.0
        else:
            v = math.sin(math.pi * t) / (math.pi * t)
        # Kaiser window
        r = t / half_len
        w = i0(beta * math.sqrt(max(0.0, 1.0 - r * r))) / denom
        ir[i] = v * w
        s += ir[i]
    if s != 0.0:  # unity DC gain
        ir = [v / s for v in ir]
    return ir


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


def notch_biquad(x, f0_hz, q):
    """RBJ notch filter, zero initial state."""
    w0 = 2.0 * math.pi * f0_hz / SR
    alpha = math.sin(w0) / (2.0 * q)
    cosw = math.cos(w0)
    b0 = 1.0 / (1.0 + alpha)
    b1 = (-2.0 * cosw) / (1.0 + alpha)
    b2 = 1.0 / (1.0 + alpha)
    a1 = (-2.0 * cosw) / (1.0 + alpha)
    a2 = (1.0 - alpha) / (1.0 + alpha)
    y0 = y1 = x1 = x2 = 0.0
    out = []
    for s in x:
        y = b0 * s + b1 * x1 + b2 * x2 - a1 * y0 - a2 * y1
        out.append(y)
        x2, x1 = x1, s
        y1, y0 = y0, y
    return out


def make_ir(az, el, ear):
    c = contra_factor(az, ear)  # 0 ipsi .. 1 contra
    delay = ear_delay_samples(az, el, ear)
    ir = fractional_delay_kernel(delay)

    # Head shadow: darker + quieter contralateral ear.
    cutoff = 9800.0 - 7200.0 * c - 1000.0 * math.sin(math.radians(el)) ** 2
    ir = lowpass_onepole(ir, max(1200.0, cutoff))
    peak_target = 1.0 - 0.42 * c
    peak = max(abs(v) for v in ir) or 1.0
    ir = [v * (peak_target / peak) for v in ir]

    # Pinna notch (mainly ipsilateral), frequency rises with elevation.
    f0 = 6300.0 + 2400.0 * math.sin(math.radians(el))
    mix = 0.65 * (1.0 - 0.75 * c)
    if mix > 0.01:
        wet = notch_biquad(ir, f0, 2.5)
        ir = [(1.0 - mix) * a + mix * b for a, b in zip(ir, wet)]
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
        left = make_ir(az, el, "l")
        right = make_ir(az, el, "r")
        path = os.path.join(out_dir, name + ".wav")
        write_wav(path, left, right)
        itd = (ear_delay_samples(az, el, "l") - ear_delay_samples(az, el, "r")) / SR * 1000.0
        print(f"{name}.wav  az={az:+5d} el={el:2d}  ITD={itd:+.3f} ms  -> {path}")


if __name__ == "__main__":
    main()
