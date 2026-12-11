"""Build structurally valid, non-executable ESP32-S3 images for vdev."""
import hashlib
import struct


def ota_fixture(seed, version, data_bytes, *, board_id, hwcaps_hash):
    segment_end = 32 + data_bytes
    digest_offset = (segment_end + 16) & ~15
    data = bytearray(digest_offset + 32)
    data[0] = 0xe9
    data[1] = 1
    data[12] = 9
    data[23] = 1
    struct.pack_into('<II', data, 24, 0x3c000020, data_bytes)
    struct.pack_into('<I', data, 32, 0xabcd5432)
    encoded_version = version.encode('ascii')
    data[48:48 + len(encoded_version)] = encoded_version
    data[80:92] = b'drivelink_v2'
    data[176:208] = bytes((seed + i) & 255 for i in range(32))

    # DriveLink app descriptor immediately after the ESP-IDF descriptor.
    data[288:298] = b'DLAPP\0\r\n\x01\x01'
    struct.pack_into('<HI', data, 298, board_id, hwcaps_hash)
    data[304:336] = data[48:80]
    data[336:344] = data[176:184]
    data[344:376] = data[176:208]
    for i in range(376, segment_end):
        data[i] = (i + seed) & 255

    checksum = 0xef
    for value in data[32:segment_end]:
        checksum ^= value
    data[digest_offset - 1] = checksum
    data[digest_offset:] = hashlib.sha256(data[:digest_offset]).digest()
    return data
