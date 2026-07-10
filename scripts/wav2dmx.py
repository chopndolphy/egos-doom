#!/usr/bin/env python3
"""
Convert a WAV file to the Doom DMX sound format used for sound effects
in Doom IWADs/PWADs (the DS* lumps, e.g. DSSHOTGN, DSPISTOL).

DMX format layout:
    Offset  Size  Description
    0       2     Format number (always 3, little-endian uint16)
    2       2     Sample rate in Hz (little-endian uint16)
    4       4     Length field = sample_count + 32 (little-endian uint32)
    8       16    Padding: first sample byte repeated 16 times
    24      N     8-bit unsigned PCM mono samples
    24 + N  16    Padding: last sample byte repeated 16 times

Vanilla Doom uses 11025 Hz mono. Source ports accept other rates.

Usage:
    python scripts/wav2dmx.py                       # regenerate assets/boot_sfx.lmp
    python scripts/wav2dmx.py input.wav DSSHOTGN.lmp
    python scripts/wav2dmx.py input.wav out.lmp -r 22050

Dependencies:
    numpy (required)
    scipy (optional, recommended for high-quality resampling)
"""

import argparse
import struct
import sys
import wave
from math import gcd
from pathlib import Path

import numpy as np

# Source wav and converted output both live in the repo's assets/ folder
# (this script lives in scripts/, so assets/ is a sibling of its parent).
ASSETS_DIR = Path(__file__).resolve().parent.parent / "assets"
DEFAULT_INPUT = ASSETS_DIR / "oxp.wav"
DEFAULT_OUTPUT = ASSETS_DIR / "boot_sfx.lmp"


def read_wav(path):
    """Read a WAV file -> (float32 mono samples in [-1, 1], sample_rate)."""
    with wave.open(path, "rb") as wf:
        n_channels = wf.getnchannels()
        sample_width = wf.getsampwidth()
        frame_rate = wf.getframerate()
        n_frames = wf.getnframes()
        raw = wf.readframes(n_frames)

    if sample_width == 1:
        # 8-bit WAV is unsigned PCM (centered at 128)
        samples = (np.frombuffer(raw, dtype=np.uint8).astype(np.float32) - 128.0) / 128.0
    elif sample_width == 2:
        samples = np.frombuffer(raw, dtype=np.int16).astype(np.float32) / 32768.0
    elif sample_width == 3:
        # 24-bit packed little-endian signed
        b = np.frombuffer(raw, dtype=np.uint8).reshape(-1, 3)
        ints = (b[:, 0].astype(np.int32)
                | (b[:, 1].astype(np.int32) << 8)
                | (b[:, 2].astype(np.int32) << 16))
        ints = np.where(ints & 0x800000, ints - 0x1000000, ints)
        samples = ints.astype(np.float32) / (2 ** 23)
    elif sample_width == 4:
        samples = np.frombuffer(raw, dtype=np.int32).astype(np.float32) / (2 ** 31)
    else:
        raise ValueError(f"Unsupported sample width: {sample_width} bytes")

    # Downmix to mono if necessary
    if n_channels > 1:
        samples = samples.reshape(-1, n_channels).mean(axis=1)

    return samples, frame_rate


def resample(samples, src_rate, dst_rate):
    """Resample float samples to dst_rate.

    Uses scipy.signal.resample_poly for high-quality, anti-aliased
    rational resampling. Falls back to numpy linear interpolation
    if scipy is unavailable.
    """
    if src_rate == dst_rate:
        return samples

    try:
        from scipy.signal import resample_poly
        g = gcd(src_rate, dst_rate)
        return resample_poly(samples, dst_rate // g, src_rate // g)
    except ImportError:
        n_out = int(round(len(samples) * dst_rate / src_rate))
        x_old = np.arange(len(samples))
        x_new = np.linspace(0, len(samples) - 1, n_out)
        return np.interp(x_new, x_old, samples)


def to_8bit_unsigned(samples_float):
    """Convert float samples in [-1, 1] to 8-bit unsigned PCM (0-255, 128 = silence)."""
    s = np.clip(samples_float, -1.0, 1.0)
    return np.clip(np.round(s * 127.0 + 128.0), 0, 255).astype(np.uint8)


def write_dmx(path, samples_u8, sample_rate):
    """Write 8-bit unsigned samples to a DMX-format file."""
    n = len(samples_u8)
    if n == 0:
        raise ValueError("No samples to write.")

    # Padding values match the first and last real samples (Doom convention)
    pad_before = bytes([int(samples_u8[0])]) * 16
    pad_after = bytes([int(samples_u8[-1])]) * 16

    # Header: format=3, sample_rate, length = real samples + 32 padding bytes
    header = struct.pack("<HHI", 3, sample_rate, n + 32)

    with open(path, "wb") as f:
        f.write(header)
        f.write(pad_before)
        f.write(samples_u8.tobytes())
        f.write(pad_after)


def main():
    parser = argparse.ArgumentParser(
        description="Convert a WAV file to Doom's DMX sound effect format.",
        epilog="Example: python wav2dmx.py shotgun.wav DSSHOTGN.lmp",
    )
    parser.add_argument(
        "input", nargs="?", default=str(DEFAULT_INPUT),
        help="input .wav file (default: assets/oxp.wav)",
    )
    parser.add_argument(
        "output", nargs="?", default=str(DEFAULT_OUTPUT),
        help="output DMX file (default: assets/boot_sfx.lmp)",
    )
    parser.add_argument(
        "-r", "--rate", type=int, default=11025,
        help="output sample rate in Hz (default: 11025, what vanilla Doom uses)",
    )
    args = parser.parse_args()

    if not (1 <= args.rate <= 65535):
        sys.exit("Error: sample rate must fit in 16 bits (1-65535).")

    samples, src_rate = read_wav(args.input)
    print(f"Read {len(samples):,} samples at {src_rate} Hz")

    if src_rate != args.rate:
        samples = resample(samples, src_rate, args.rate)
        print(f"Resampled to {len(samples):,} samples at {args.rate} Hz")

    samples_u8 = to_8bit_unsigned(samples)
    write_dmx(args.output, samples_u8, args.rate)

    file_size = 8 + 16 + len(samples_u8) + 16
    print(f"Wrote {args.output} ({file_size:,} bytes)")


if __name__ == "__main__":
    main()
