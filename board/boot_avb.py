"""Keep this phone's original embedded AVB metadata in a full boot partition.

This does not sign the replacement kernel or change verification policy. The
phone must already be unlocked, as it was for the earlier working images.
"""
import hashlib
import struct

PARTITION_BYTES = 0x6000000
STOCK_SHA256 = '12a0a75750e2fdb0a82308a1f0bafd33decbd6934e2ed732d27b3183d2007e31'


def inspect_metadata(partition):
    magic, major, minor, original_bytes, offset, size = struct.unpack_from('>4sIIQQQ', partition, len(partition)-64)
    if magic != b'AVBf' or major != 1:
        raise ValueError('Missing original AVB footer')
    if not (original_bytes <= offset and offset+size <= len(partition)-64):
        raise ValueError('AVB metadata extent is outside boot partition')
    metadata = partition[offset:offset+size]
    if metadata[:4] != b'AVB0' or len(metadata) < 256:
        raise ValueError('AVB footer points to overwritten metadata')
    auth_bytes, aux_bytes, algorithm = struct.unpack_from('>QQI', metadata, 12)
    if 256+auth_bytes+aux_bytes != size or algorithm != 2:
        raise ValueError('Expected own-stock SHA256_RSA4096 vbmeta')
    hash_offset, hash_bytes, sig_offset, sig_bytes, key_offset, key_bytes = struct.unpack_from('>6Q', metadata, 32)
    auth = metadata[256:256+auth_bytes]
    aux = metadata[256+auth_bytes:]
    digest = hashlib.sha256(metadata[:256]+aux).digest()
    if hash_bytes != 32 or auth[hash_offset:hash_offset+hash_bytes] != digest:
        raise ValueError('Embedded vbmeta SHA256 differs')
    key = aux[key_offset:key_offset+key_bytes]
    bits = struct.unpack_from('>I', key)[0]
    if bits != 4096 or sig_bytes != bits//8 or key_bytes != 8+bits//4:
        raise ValueError('Embedded vbmeta public key shape differs')
    modulus = int.from_bytes(key[8:8+bits//8], 'big')
    signature = int.from_bytes(auth[sig_offset:sig_offset+sig_bytes], 'big')
    recovered = pow(signature, 65537, modulus).to_bytes(bits//8, 'big')
    trailer = bytes.fromhex('3031300d060960864801650304020105000420')+digest
    expected = b'\0\1'+b'\xff'*(sig_bytes-len(trailer)-3)+b'\0'+trailer
    if recovered != expected:
        raise ValueError('Original embedded vbmeta RSA signature differs')
    return dict(original_image_bytes=original_bytes, vbmeta_offset=offset,
                vbmeta_bytes=size, vbmeta_sha256=hashlib.sha256(metadata).hexdigest(),
                embedded_metadata_signature_verified=True,
                replacement_kernel_signed=False)


def seal_partition(image, stock):
    if len(stock) != PARTITION_BYTES or hashlib.sha256(stock).hexdigest() != STOCK_SHA256:
        raise ValueError('The own-phone original boot_b backup differs')
    report = inspect_metadata(stock)
    offset, size = report['vbmeta_offset'], report['vbmeta_bytes']
    if image[:8] != b'ANDROID!' or len(image) > offset:
        raise ValueError('Boot image overlaps the retained original vbmeta')
    result = bytearray(PARTITION_BYTES)
    result[:len(image)] = image
    result[offset:offset+size] = stock[offset:offset+size]
    result[-64:] = stock[-64:]
    assert inspect_metadata(result) == report
    report.update(partition_bytes=len(result), boot_prefix_bytes=len(image),
                  stock_boot_sha256=STOCK_SHA256,
                  boot_prefix_sha256=hashlib.sha256(image).hexdigest())
    return bytes(result), report
