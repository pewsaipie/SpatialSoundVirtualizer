#!/usr/bin/env python3
"""Generate the 11 bundled SYNTHETIC placeholder HRTFs (v3, legacy).

WARNING: the shipped assets are MEASURED SADIE II HRIRs produced by
scripts/extract-measured-hrir.py. Running this script overwrites
them with the v3 synthetic set — retained only as a fallback /
reference for the energy-staging targets used by the extractor.

Writes stereo 16-bit WAVs (512 frames @ 48 kHz) into
``app/src/main/assets/hrtf/``, one per non-LFE virtual speaker of the
7.1.4 layout (LFE bypasses the HRTF by design).

v3 is transparency-first (v2's front HRIRs rolled off from ~4 kHz even
on the ipsilateral ear, audibly darkening the original recording):

  - Front speakers (FL/FR/C): pure fractional-delay kernels (Woodworth
    ITD, Kaiser windowed sinc). Flat magnitude both ears — the front
    image passes through tonally untouched; only the correct ITD
    lateralisation is applied.
  - Sides/rears: ipsilateral ear stays delay-only; the contralateral
    ear gets a 2-pole head-shadow lowpass (cutoff falls with the
    contra factor) and a mild level reduction, giving ILD cues without
    colouring the near ear.
  - Heights: like sides/rears plus a gentle, wide pinna notch whose
    frequency rises with elevation (front tops higher than rear tops).
  - Every ear is renormalised to an exact intended DC gain, and a short
    cosine tail fade guarantees the 512-tap truncation is silent.

These were the shipped placeholders until v9 replaced them with
measured SADIE II HRIRs (see extract-measured-hrir.py).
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

# (azimuth_deg, elevation_deg, kind): azimuth 0 = front centre, + = right.
# kind drives the shaping class in make_ir().
SPEAKERS = {
    "fl":  (-30, 0, "front"),
    "fr":  (30, 0, "front"),
    "c":   (0, 0, "front"),
    "sl":  (-90, 0, "side"),
    "sr":  (90, 0, "side"),
    "rl":  (-150, 0, "rear"),
    "rr":  (150, 0, "rear"),
    "tfl": (-30, 45, "topfront"),
    "tfr": (30, 45, "topfront"),
    "trl": (-150, 45, "toprear"),
    "trr": (150, 45, "toprear"),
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


def biquad(x, b0, b1, b2, a1, a2):
    """Apply a pre-normalised biquad (a0 = 1) with zero initial state."""
    y0 = y1 = x1 = x2 = 0.0
    out = []
    for s in x:
        y = b0 * s + b1 * x1 + b2 * x2 - a1 * y0 - a2 * y1
        out.append(y)
        x2, x1 = x1, s
        y1, y0 = y0, y
    return out


def lowpass_biquad(x, f0_hz, q=0.70710678):
    """RBJ lowpass biquad, zero initial state."""
    w0 = 2.0 * math.pi * f0_hz / SR
    alpha = math.sin(w0) / (2.0 * q)
    cosw = math.cos(w0)
    a0 = 1.0 + alpha
    return biquad(
        x,
        ((1.0 - cosw) / 2.0) / a0,
        (1.0 - cosw) / a0,
        ((1.0 - cosw) / 2.0) / a0,
        (-2.0 * cosw) / a0,
        (1.0 - alpha) / a0,
    )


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
    return biquad(x, b0, b1, b2, a1, a2)


def make_ir(az, el, ear, kind):
    c = contra_factor(az, ear)  # 0 ipsi .. 1 contra
    delay = ear_delay_samples(az, el, ear)
    ir = fractional_delay_kernel(delay)

    if kind != "front":
        # Head shadow: darker + quieter contralateral ear. The
        # ipsilateral ear (c ~ 0) keeps the flat delay-only response.
        if c > 0.12:
            cutoff = 15000.0 - 12500.0 * c  # c=1 -> 2500 Hz (2-pole)
            ir = lowpass_biquad(ir, max(1800.0, cutoff))
        if kind in ("topfront", "toprear"):
            # Gentle pinna notch; weaker on the shadowed ear.
            f0 = 7500.0 if kind == "topfront" else 6200.0
            mix = (0.50 if kind == "topfront" else 0.45) * (1.0 - 0.6 * c)
            if mix > 0.01:
                wet = notch_biquad(ir, f0, 1.4)
                ir = [(1.0 - mix) * a + mix * b for a, b in zip(ir, wet)]
        # Exact intended DC gain: 1.0 ipsilateral, down to 0.72 fully
        # contralateral (the lowpass itself supplies the HF ILD).
        gain = 1.0 - 0.28 * c
        s = sum(ir)
        if s != 0.0:
            ir = [v * (gain / s) for v in ir]

    # Silent tail fade: guarantee no truncation discontinuity.
    fade = 24
    for j in range(fade):
        w = 0.5 * (1.0 + math.cos(math.pi * (j + 1) / fade))
        ir[FRAMES - fade + j] *= w
    return ir


def write_wav(path, left, right):
    peak = max(max(abs(v) for v in left), max(abs(v) for v in right), 1e-9)
    # Fixed staging: unity unless a tap would exceed full scale, in
    # which case the whole file scales down just enough (never up).
    scale = 0.98 / peak if peak > 0.98 else 1.0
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


def dft_mag_db(ir, f_hz):
    re = 0.0
    im = 0.0
    for n, v in enumerate(ir):
        a = -2.0 * math.pi * f_hz * n / SR
        re += v * math.cos(a)
        im += v * math.sin(a)
    return 20.0 * math.log10(math.hypot(re, im) + 1e-12)


def report(name, kind, left, right):
    itd = (ear_delay_samples(SPEAKERS[name][0], SPEAKERS[name][1], "l")
           - ear_delay_samples(SPEAKERS[name][0], SPEAKERS[name][1], "r")) / SR * 1000.0
    print(f"{name}.wav kind={kind} ITD={itd:+.3f} ms")
    for label, ir in (("L", left), ("R", right)):
        ripple = max(abs(dft_mag_db(ir, f)) for f in range(100, 14001, 250))
        gains = " ".join(
            f"{f // 1000}k:{dft_mag_db(ir, f):+.1f}dB"
            for f in (1000, 4000, 8000, 12000)
        )
        print(f"   ear {label}: passband ripple={ripple:.2f} dB  {gains}")


def main():
    out_dir = os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..",
        "app", "src", "main", "assets", "hrtf")
    os.makedirs(out_dir, exist_ok=True)
    for name, (az, el, kind) in SPEAKERS.items():
        left = make_ir(az, el, "l", kind)
        right = make_ir(az, el, "r", kind)
        path = os.path.join(out_dir, name + ".wav")
        write_wav(path, left, right)
        report(name, kind, left, right)


if __name__ == "__main__":
    main()
