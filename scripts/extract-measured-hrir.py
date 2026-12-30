#!/usr/bin/env python3
"""Extract the 11 shipped HRTF WAVs from measured SADIE II HRIRs.

Source data: SADIE II Database (University of York Audio Lab;
Armstrong, Thresh & Kearney), subject D2 — KEMAR mannequin
(head + torso), 48 kHz, 256-tap FIRs, diffuse-field equalised.
Licensed under the Apache License 2.0; the dataset must be
referenced whenever used (DOI 10.5281/zenodo.10886409; paper
DOI 10.3390/app8112029). Mirror used for development:
https://github.com/The-Nexus-system/sadie-ii-hrtf (byte-identical
to the SOFA Acoustics distribution).

This replaces the v3 synthetic placeholders (generate-hrtf.py,
kept for reference/fallback): one measured head for *all* eleven
virtual speakers gives real pinna spectral cues and frequency-
dependent interaural level differences, including on the fronts —
the externalisation cues Atmos-style binaural rendering relies on.

Calibration (three stages):
  1. Each speaker *pair* (both ears together) is scaled so its
     total energy (sum of squares over both ears) matches its v3
     synthetic counterpart — preserving the tuned upmix/limiter
     gain staging and loudness balance while keeping the measured
     spectral shape and interaural differences. (A low-band unity
     normalisation would run derived channels 4-8 dB hotter than
     staged and slam the look-ahead limiter.)
  2. Centred-sum EQ (FL/FR/C only): the transfer heard for centred
     content, H_fl + H_fr + 0.70*H_c per ear, dips ~9 dB near
     1.3 kHz from measured-ITD phasor cancellation. A smooth
     (1/3-octave), clamped (+-4 dB) correction flattening that sum
     is applied identically to all six front/centre ear channels.
     Only the smooth trend is removed — sharp pinna notches and
     ILD structure survive.
  3. Front/centre pair energies are re-normalised to their targets
     after EQ.

Output: stereo 16-bit WAVs, 512 frames @ 48 kHz (256 measured taps
— zero-phase EQ FIR lengthens fronts slightly within the same
512 — followed by silence; SADIE FIRs are already windowed), one
per non-LFE speaker, in app/src/main/assets/hrtf/. SOFA azimuth
convention is used directly: 0 = front, positive = left
(counter-clockwise from above), matching receiver 0 = left ear.

Requires: numpy, h5py  (pip install numpy h5py)
Usage:    python3 scripts/extract-measured-hrir.py <D2...sofa>
"""
import argparse
import os
import sys
import wave

import h5py
import numpy as np

SR = 48000
FRAMES = 512
MEAS_TAPS = 256
CENTRE_ANCHOR = 0.70  # keep in sync with the C gains in
                      # SteeredUpmixer.h / SpeakerLayout.h

# name -> (SOFA azimuth deg [0=front, +=left], elevation deg).
# Our layout: FL/FR +-30, C 0, sides +-90, rears +-150 (all el 0);
# front/rear tops at +-30/+-150 azimuth, +45 elevation.
TARGETS = {
    "fl": (30, 0),
    "fr": (-30, 0),
    "c": (0, 0),
    "sl": (90, 0),
    "sr": (-90, 0),
    "rl": (150, 0),
    "rr": (-150, 0),
    "tfl": (30, 45),
    "tfr": (-30, 45),
    "trl": (150, 45),
    "trr": (-150, 45),
}

# Total pair energies (sum of squares, both ears) of the v3 synthetic
# assets being replaced: the staging the upmix gains and limiter
# ceiling were tuned around.
ENERGY_TARGET = {
    "fl": 1.94, "fr": 1.94, "c": 1.94,
    "sl": 1.02, "sr": 1.02,
    "rl": 0.567, "rr": 0.567,
    "tfl": 0.451, "tfr": 0.451, "trl": 0.455, "trr": 0.455,
}

FRONT_NAMES = ("fl", "fr", "c")


def unit_vec(az_deg, el_deg):
    a = np.deg2rad(az_deg)
    e = np.deg2rad(el_deg)
    return np.array([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a),
                     np.sin(e)])


def nearest_index(pos_unit, az_deg, el_deg):
    tv = unit_vec(az_deg, el_deg)
    dots = np.clip(pos_unit @ tv, -1.0, 1.0)
    idx = int(np.argmax(dots))
    err = float(np.degrees(np.arccos(dots[idx])))
    return idx, err


def smooth_mag(mag, freqs):
    """1/3-octave moving average of magnitude^2 over log frequency."""
    valid = freqs > 0
    f = freqs[valid]
    power = mag[valid] ** 2
    lg = np.log(f)
    grid = np.linspace(lg[0], lg[-1], len(f) * 2)
    pg = np.interp(grid, lg, power)
    half = max(1, int(round((np.log(2.0) / 6.0) / (grid[1] - grid[0]))))
    ker = np.ones(2 * half + 1)
    ker /= ker.sum()
    sm = np.convolve(np.pad(pg, half, mode="edge"), ker, mode="valid")
    out = np.interp(lg, grid, sm)
    full = mag.copy()
    full[valid] = np.sqrt(np.maximum(out, 1e-24))
    return full


def _ramp(f, f0, f1):
    return np.clip((np.log2(np.maximum(f, 1e-9)) - np.log2(f0)) /
                   (np.log2(f1) - np.log2(f0)), 0.0, 1.0)


def centre_eq_firs(scaled):
    """Zero-phase FIRs (257 taps) flattening the centred sum per ear."""
    nfft = 8192
    freqs = np.fft.rfftfreq(nfft, 1.0 / SR)

    def spec(name, ear):
        return np.fft.rfft(scaled[name][ear], n=nfft)

    firs = {}
    for ear in (0, 1):
        ssum = spec("fl", ear) + spec("fr", ear) + \
            CENTRE_ANCHOR * spec("c", ear)
        tgt = smooth_mag(np.abs(ssum), freqs)
        ref = float(np.median(tgt[(freqs >= 300) & (freqs <= 4000)]))
        lo, hi = 10 ** (-4.0 / 20.0), 10 ** (4.0 / 20.0)
        d = np.clip(ref / np.maximum(tgt, 1e-12), lo, hi)
        w = _ramp(freqs, 180.0, 350.0) * (1.0 - _ramp(freqs, 6000.0, 10000.0))
        d = 1.0 + (d - 1.0) * w
        h = np.fft.irfft(d, n=nfft)
        idx = np.concatenate([np.arange(nfft - 128, nfft),
                              np.arange(0, 129)])
        firs[ear] = h[idx]
    return firs


def apply_fir_same(x, fir):
    y = np.convolve(x, fir)
    start = (len(fir) - 1) // 2
    return y[start:start + len(x)]


def write_wav(path, left, right):
    inter = np.empty((FRAMES, 2), dtype="<i2")
    inter[:, 0] = np.clip(np.round(left * 32767.0), -32768, 32767)
    inter[:, 1] = np.clip(np.round(right * 32767.0), -32768, 32767)
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(inter.tobytes())


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("sofa", help="Path to D2_48K_24bit_256tap_FIR_SOFA.sofa")
    ap.add_argument(
        "--out-dir",
        default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                             "..", "app", "src", "main", "assets", "hrtf"),
        help="Directory for <speaker>.wav outputs")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    scaled = {}   # name -> (2, 256) stage-1 calibrated IRs
    meta = {}     # name -> (idx, az, el, err)
    with h5py.File(args.sofa, "r") as f:
        sr = float(np.asarray(f["Data.SamplingRate"][()]).ravel()[0])
        if abs(sr - SR) > 0.5:
            print(f"warning: SOFA sample rate {sr} != {SR}", file=sys.stderr)
        pos = np.asarray(f["SourcePosition"][()], dtype=np.float64)
        ir_data = f["Data.IR"]
        azr = np.deg2rad(pos[:, 0])
        elr = np.deg2rad(pos[:, 1])
        pos_unit = np.stack([np.cos(elr) * np.cos(azr),
                             np.cos(elr) * np.sin(azr),
                             np.sin(elr)], axis=1)
        for name, (taz, tel) in TARGETS.items():
            idx, err = nearest_index(pos_unit, taz, tel)
            x = np.asarray(ir_data[idx], dtype=np.float64)  # (2, 256)
            if x.shape != (2, MEAS_TAPS):
                raise ValueError(f"{name}: unexpected IR shape {x.shape}")
            energy = float(np.sum(x * x))
            scale = float(np.sqrt(ENERGY_TARGET[name] / energy)) \
                if energy > 1e-12 else 1.0
            scale = float(min(3.0, max(0.4, scale)))
            x = x * scale
            peak = float(np.max(np.abs(x)))
            if peak > 0.98:
                x = x * (0.98 / peak)
            scaled[name] = x
            meta[name] = (idx, pos[idx, 0], pos[idx, 1], err)

    # Stage 2+3: centred-sum EQ on fronts/centre, re-normalise energy.
    firs = centre_eq_firs(scaled)
    final = {}
    for name in TARGETS:
        if name in FRONT_NAMES:
            ears = []
            for ear in (0, 1):
                x512 = np.zeros(FRAMES)
                x512[:MEAS_TAPS] = scaled[name][ear]
                ears.append(apply_fir_same(x512, firs[ear]))
            pair = np.stack(ears)
            energy = float(np.sum(pair * pair))
            if energy > 1e-12:
                pair *= np.sqrt(ENERGY_TARGET[name] / energy)
            peak = float(np.max(np.abs(pair)))
            if peak > 0.98:
                pair *= 0.98 / peak
            final[name] = pair
        else:
            pair = np.zeros((2, FRAMES))
            pair[:, :MEAS_TAPS] = scaled[name]
            final[name] = pair

    freqs = np.fft.rfftfreq(8192, 1.0 / SR)

    def mag_at(mag, f_hz):
        return float(np.interp(f_hz, freqs, mag))

    for name in TARGETS:
        pair = final[name]
        write_wav(os.path.join(args.out_dir, name + ".wav"),
                  pair[0], pair[1])
        idx, az, el, err = meta[name]
        pk_idx = np.argmax(np.abs(pair), axis=1)
        itd_ms = (pk_idx[0] - pk_idx[1]) / SR * 1000.0
        spec_db = []
        for ch in range(2):
            m = np.abs(np.fft.rfft(pair[ch], n=8192))
            spec_db.append([20.0 * np.log10(mag_at(m, f) + 1e-12)
                            for f in (1000, 4000, 8000, 12000)])
        ild8 = spec_db[0][2] - spec_db[1][2]
        print(f"{name}.wav idx={idx} az={az:.0f} el={el:.0f} err={err:.2f}deg "
              f"peak={float(np.max(np.abs(pair))):.3f} "
              f"ITDpk={itd_ms:+.3f}ms ILD8k={ild8:+.1f}dB "
              f"L[1k/4k/8k/12k]={spec_db[0][0]:+.1f}/{spec_db[0][1]:+.1f}/"
              f"{spec_db[0][2]:+.1f}/{spec_db[0][3]:+.1f} "
              f"R={spec_db[1][0]:+.1f}/{spec_db[1][1]:+.1f}/"
              f"{spec_db[1][2]:+.1f}/{spec_db[1][3]:+.1f}")


if __name__ == "__main__":
    main()
