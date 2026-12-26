"""Compact native FTX1 sheets and RIM1 images before staging, without changing source files.

Uses libdeflate's zlib wrapper (tested with 1.26). The existing 3DS decoders
still read the same formats. Only opaque RGB565 single images are candidates
for bounded green-channel rounding. Glyphs, UI atlases, alpha and RIM1 are lossless.
"""
import ctypes as ct
import ctypes.util
from functools import lru_cache
from hashlib import sha256
from pathlib import Path
import struct
from tempfile import NamedTemporaryFile
import zlib

CACHE = Path(__file__).resolve().parents[1] / 'build/texture-cache'
_TOOL = sha256(Path(__file__).read_bytes()).digest()


@lru_cache(maxsize=1)
def _encoder():
    name = ct.util.find_library('deflate')
    if not name:
        raise RuntimeError('Install libdeflate on the build host (brew install libdeflate)')
    lib = ct.CDLL(name)
    lib.libdeflate_alloc_compressor.argtypes = [ct.c_int]
    lib.libdeflate_alloc_compressor.restype = ct.c_void_p
    lib.libdeflate_free_compressor.argtypes = [ct.c_void_p]
    lib.libdeflate_free_compressor.restype = None
    lib.libdeflate_zlib_compress.argtypes = [ct.c_void_p, ct.c_char_p, ct.c_size_t, ct.c_void_p, ct.c_size_t]
    lib.libdeflate_zlib_compress.restype = ct.c_size_t
    # Rebuild cached outputs when the encoder changes, even after an in-place upgrade.
    binary = Path(name)
    version = sha256(binary.read_bytes()).digest() if binary.is_file() else name.encode()
    return lib, version


def _compress(pixels: bytes, limit: int) -> bytes:
    """Output is capped at the original size. A zero result means no saving."""
    lib, _ = _encoder()
    encoder = lib.libdeflate_alloc_compressor(11)
    if not encoder:
        raise MemoryError('Cannot allocate libdeflate compressor')
    try:
        out = ct.create_string_buffer(limit)
        n = lib.libdeflate_zlib_compress(encoder, pixels, len(pixels), out, limit)
        return out[:n]
    finally:
        lib.libdeflate_free_compressor(encoder)


def _round_green(pixels: bytes, area: int) -> bytes | None:
    """Round green to its nearest five-bit level while retaining 565 storage.

    Parallel 16-bit lanes in one Python integer avoid a dependency on NumPy.
    In each lane the low 5 bits of red XOR blue plus 31 carry into bit 5
    precisely when red differs from blue. Keep neutral colours untouched.
    Copying green's high bit to its low bit then moves green at most 4/255.
    """
    lanes = len(pixels) // 2
    bits = int.from_bytes(pixels, 'little')
    low = int.from_bytes(b'\x1f\x00' * lanes, 'little')
    different = (((bits ^ (bits >> 11)) & low) + low) & (low + int.from_bytes(b'\x01\x00' * lanes, 'little'))
    change = (bits ^ (bits >> 5)) & different
    # Count *all* changes (including gutters) against only the visible rectangle.
    # At 4 levels per changed green and <=60% changed, RGB PSNR exceeds 43 dB.
    if not change or change.bit_count() * 5 > area * 3:
        return None
    return (bits ^ change).to_bytes(len(pixels), 'little')


def _encode(path, raw, offset, packed_at, expected, area=0, crc=None):
    if len(raw) != offset + struct.unpack_from('<I', raw, packed_at)[0]:
        raise ValueError(f'{path}: invalid compressed length')
    decoder = zlib.decompressobj()
    pixels = decoder.decompress(raw[offset:], expected + 1)
    if len(pixels) != expected or not decoder.eof or decoder.unused_data:
        raise ValueError(f'{path}: invalid pixel stream')
    if crc is not None and zlib.crc32(pixels) != crc:
        raise ValueError(f'{path}: invalid image CRC')
    best = raw[offset:]
    exact = _compress(pixels, len(best))
    if exact and len(exact) < len(best):
        best = exact
    if area:
        rounded = _round_green(pixels, area)
        if rounded is not None:
            candidate = _compress(rounded, len(best))
            # Prefer exact colour where rounding saves less than another 5%.
            if candidate and len(candidate) * 100 <= len(best) * 95:
                pixels, best = rounded, candidate
    if len(best) == len(raw) - offset:
        return raw
    if zlib.decompress(best) != pixels:
        raise ValueError(f'{path}: compressor round-trip mismatch')
    return raw[:packed_at] + struct.pack('<I', len(best)) + raw[packed_at + 4:offset] + best


def _ftx(path, raw):
    magic, w, h, fmt, count = struct.unpack_from('<4sHHBB', raw)
    offset = 20 + count * 8
    if (magic != b'FTX1' or not 8 <= w <= 1024 or not 8 <= h <= 1024 or w & (w - 1)
            or h & (h - 1) or fmt > 4 or count > 64 or len(raw) <= offset):
        raise ValueError(f'{path}: invalid FTX1 header')
    expected = w * h * (4, 2, 2, 1, 3)[fmt]
    if struct.unpack_from('<I', raw, offset - 8)[0] != expected:
        raise ValueError(f'{path}: invalid FTX1 pixel count')
    area = 0
    for x, y, rw, rh in struct.iter_unpack('<4H', raw[12:offset - 8]):
        if not rw or not rh or x + rw > w or y + rh > h:
            raise ValueError(f'{path}: invalid FTX1 rectangle')
        if fmt == 1 and count == 1 and rw >= 256 and rh >= 160:
            area = rw * rh
    return _encode(path, raw, offset, offset - 4, expected, area)


def _rimg(path, raw):
    magic, w, h, size, _, crc = struct.unpack_from('<4sHHIII', raw)
    if magic != b'RIM1' or not 0 < w <= 376 or not 0 < h <= 240 or size != w * h * 4:
        raise ValueError(f'{path}: invalid RIM1 header')
    return _encode(path, raw, 20, 12, size, crc=crc)


def _cached(path, raw, encode):
    key = sha256(_TOOL + _encoder()[1] + raw).digest()
    target = CACHE / key.hex()
    if target.is_file():
        blob = target.read_bytes()
        if len(blob) >= 32 and sha256(key + blob[32:]).digest() == blob[:32]:
            return blob[32:]
    try:
        result = encode(path, raw)
    except (struct.error, zlib.error) as exc:
        raise ValueError(f'{path}: {exc}') from exc
    CACHE.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=CACHE, delete=False) as tmp:
        tmp.write(sha256(key + result).digest() + result)
    Path(tmp.name).replace(target)
    return result


def compact_rimg(path: Path, raw: bytes) -> bytes:
    """Losslessly recompress the RGBA pixels, retaining the header and CRC."""
    return _cached(path, raw, _rimg)


def compact(path: Path, raw: bytes) -> bytes:
    """Return a compact FTX1/RIM1 or the original bytes for any other asset."""
    if path.suffix == '.ftx':
        return _cached(path, raw, _ftx)
    if path.suffix == '.rimg':
        return compact_rimg(path, raw)
    return raw
