# Writer for assets/crt_composite/bezel_pack.bin (CRTB v3), used by pack_dx.py.
# The decoder is src/display/bezel_codec.h; keep the two in step.
#
# Layout: 'CRTB', u32 version=3, u32 ntex; per texture:
#   char name[16], u32 w, u32 h, u32 dxgi_format, u32 packed_size, data[]
# Every texture is RGBA with 16-bit channels:
#   10 = DXGI_FORMAT_R16G16B16A16_FLOAT  (covs, weights -- wide range, small
#                                         values need relative precision)
#   11 = DXGI_FORMAT_R16G16B16A16_UNORM  (plate, led, warp, means -- 0..1)
# See bezel_codec.h for the filter and compression.
#
# Convert an old float32 v2 pack (needs only numpy, on Windows):
#   python scratch/webtune/bezel_codec.py old_v2.bin new_v3.bin
import ctypes
import os
import struct
import sys

import numpy as np

FMT_HALF = 10
FMT_UNORM16 = 11
LZMS = 5


def to_16bit(name, arr):
    """Returns (array, dxgi_format) for an HxWx4 uint16 or float32 array."""
    if arr.dtype == np.uint16:
        return arr, FMT_UNORM16
    if name == "warp" or name.endswith("_mean"):
        if arr.min() < 0 or arr.max() > 1:
            raise ValueError(f"{name}: values outside 0..1")
        return np.round(arr.astype(np.float64) * 65535).astype(np.uint16), FMT_UNORM16
    half = arr.astype(np.float16)
    if not np.isfinite(half).all():
        raise ValueError(f"{name}: does not fit half float")
    return half, FMT_HALF


def lzms(data):
    cab = ctypes.WinDLL("cabinet.dll", use_last_error=True)
    size_t, ptr = ctypes.c_size_t, ctypes.c_void_p
    cab.CreateCompressor.argtypes = [ctypes.c_uint32, ptr, ctypes.POINTER(ptr)]
    cab.Compress.argtypes = [ptr, ctypes.c_char_p, size_t, ptr, size_t,
                             ctypes.POINTER(size_t)]
    cab.CloseCompressor.argtypes = [ptr]
    handle = ptr()
    if not cab.CreateCompressor(LZMS, None, ctypes.byref(handle)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        out = ctypes.create_string_buffer(len(data) + (1 << 20))
        n = size_t()
        if not cab.Compress(handle, data, len(data), out, len(out), ctypes.byref(n)):
            raise ctypes.WinError(ctypes.get_last_error())
        return ctypes.string_at(out, n.value)
    finally:
        cab.CloseCompressor(handle)


def encode(arr):
    x = np.ascontiguousarray(arr).view(np.uint16)
    r = x.copy()
    r[1:] -= x[:-1]
    left = r[:, :-1].copy()
    r[:, 1:] -= left
    s = r.transpose(2, 0, 1).copy().view(np.int16)
    z = ((s << 1) ^ (s >> 15)).view(np.uint16)
    return lzms(z.view(np.uint8).reshape(-1, 2).T.tobytes())


def write_pack(path, texs):
    """texs: list of (name, HxWx4 uint16 or float32 array)."""
    with open(path, "wb") as f:
        f.write(b"CRTB" + struct.pack("<II", 3, len(texs)))
        for name, arr in texs:
            a, fmt = to_16bit(name, arr)
            data = encode(a)
            f.write(struct.pack("<16sIIII", name.encode().ljust(16, b"\0"),
                                a.shape[1], a.shape[0], fmt, len(data)))
            f.write(data)
            print(f"{name:11} {a.nbytes / 1e6:6.1f} -> {len(data) / 1e6:5.1f} MB")
    print(path, round(os.path.getsize(path) / 1e6, 1), "MB,", len(texs), "textures")


def read_v2(path):
    texs = []
    with open(path, "rb") as f:
        magic, version, ntex = struct.unpack("<4sII", f.read(12))
        if magic != b"CRTB" or version != 2:
            raise ValueError("not a CRTB v2 pack")
        for _ in range(ntex):
            name, w, h, fmt, size = struct.unpack("<16sIIII", f.read(32))
            dtype = np.float32 if fmt == 2 else np.uint16
            texs.append((name.rstrip(b"\0").decode(),
                         np.frombuffer(f.read(size), dtype).reshape(h, w, 4)))
    return texs


if __name__ == "__main__":
    write_pack(sys.argv[2], read_v2(sys.argv[1]))
