"""Resources of the rep4_sprite diagnostic package (examples/rep4_diag_elf/
sprite.c), for tools/roundie_package.py build(resources=...):
0 I4 background 360 x 360, 1 I8 sprite 64 x 64, 2 a copy of the sprite (the
smoke corrupts it after packing; see corrupt()), 3 I4 tile 16 x 16."""
import struct


def background():
    palette = [[16 * i, 40, 255 - 16 * i, 255] for i in range(16)]
    pixels = [min(15, y * 16 // 360) for y in range(360) for _ in range(360)]
    return dict(format="i4", width=360, height=360, palette=palette, pixels=pixels)


def sprite():
    # 0 transparent, 1 opaque core, 2 translucent rim, 3 dark outline.
    palette = [[0, 0, 0, 0], [255, 230, 40, 255], [255, 120, 40, 128], [40, 20, 0, 255]]
    pixels = []
    radius = 32
    for y in range(64):
        for x in range(64):
            distance = (x - radius + 0.5) ** 2 + (y - radius + 0.5) ** 2
            if distance < (radius * 0.6) ** 2:
                pixels.append(1)
            elif distance < (radius - 3) ** 2:
                pixels.append(2)
            elif distance < radius ** 2:
                pixels.append(3)
            else:
                pixels.append(0)
    return dict(format="i8", width=64, height=64, palette=palette, pixels=pixels)


def tile():
    palette = [[255, 255, 255, 255], [0, 0, 0, 255]]
    pixels = [(x // 4 + y // 4) % 2 for y in range(16) for x in range(16)]
    return dict(format="i4", width=16, height=16, palette=palette, pixels=pixels)


def images():
    return [background(), sprite(), sprite(), tile()]


def corrupt(data):
    """Flips the first pixel byte of resource 2 in a packed RPK2 (bytes),
    leaving its table digest: the device refuses it at resource_load."""
    data = bytearray(data)
    size = struct.unpack_from("<I", data, 56)[0]
    section = len(data) - size
    offset, length = struct.unpack_from("<II", data, section + 16 + 48 * 2 + 8)
    palette = struct.unpack_from("<H", data, section + 16 + 48 * 2 + 2)[0]
    data[section + offset + palette * 4] ^= 0x01
    return bytes(data)
