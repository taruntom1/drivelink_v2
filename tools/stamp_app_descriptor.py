"""Complete the DriveLink descriptor in an unsigned ESP-IDF application image."""
import hashlib
from pathlib import Path
import struct
import sys


MAGIC = b'DLAPP\0\r\n'
OFFSET = 288  # ESP image header + segment header + esp_app_desc_t
SIZE = 88


def stamp(data):
    if (len(data) < OFFSET + SIZE or data[0] != 0xE9 or not 1 <= data[1] <= 16
            or data[12:14] != b'\x09\0' or data[23] not in (0, 1)
            or data[32:36] != b'\x32\x54\xcd\xab'):
        raise ValueError('expected an unsigned ESP32-S3 application image')
    if (data[OFFSET:OFFSET + 10] != MAGIC + b'\x01\x01'
            or data[:4096].count(MAGIC) != 1 or not any(data[OFFSET + 10:OFFSET + 12])):
        raise ValueError('invalid DriveLink app descriptor placeholder')

    position = 24
    checksum = 0xEF
    for index in range(data[1]):
        if len(data) - position < 8:
            raise ValueError('truncated ESP image segment header')
        size = struct.unpack_from('<I', data, position + 4)[0]
        position += 8
        if size % 4 or size > len(data) - position or (index == 0 and size < 256 + SIZE):
            raise ValueError('invalid ESP image segment size')
        for byte in data[position:position + size]:
            checksum ^= byte
        position += size
    end = (position + 16) & ~15
    if len(data) != end + 32 * data[23] or data[end - 1] != checksum:
        raise ValueError('invalid ESP image length or checksum')
    if data[23] and hashlib.sha256(data[:end]).digest() != data[end:]:
        raise ValueError('invalid ESP image digest')

    version = data[48:80]
    elf = data[176:208]
    if not version[0] or version[-1] or not any(elf):
        raise ValueError('missing ESP app version or ELF SHA-256')
    start = OFFSET + 16
    fields = version + elf[:8] + elf
    previous = data[start:OFFSET + SIZE]
    if previous == fields:
        return data
    if any(previous):
        raise ValueError('DriveLink descriptor disagrees with the ESP app descriptor')

    stamped = bytearray(data)
    stamped[start:OFFSET + SIZE] = fields
    for byte in fields:
        checksum ^= byte
    stamped[end - 1] = checksum
    if data[23]:
        stamped[end:] = hashlib.sha256(stamped[:end]).digest()
    return bytes(stamped)


def main():
    path = Path(sys.argv[1])
    original = path.read_bytes()
    stamped = stamp(original)
    if stamped != original:
        temp = path.with_suffix('.descriptor.tmp')
        temp.write_bytes(stamped)
        temp.replace(path)


if __name__ == '__main__':
    try:
        main()
    except (IndexError, OSError, ValueError) as error:
        raise SystemExit(f'stamp_app_descriptor: {error}') from error
