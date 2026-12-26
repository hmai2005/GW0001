import struct,hashlib
MAX=0x330000
def validate(data):
    if not 256<=len(data)<=MAX or data[0]!=0xe9 or not 1<=data[1]<=16:
        raise ValueError('Expected an ESP application .bin within the 0x330000-byte slot')
    if data[12:14]!=b'\x09\x00' or data[32:36]!=b'\x32\x54\xcd\xab':
        raise ValueError('Not an ESP32-S3 application. Do not select bootloader, merged or partition binaries.')
    offset=24
    checksum=0xef
    for _ in range(data[1]):
        if offset+8>len(data):raise ValueError('Missing segment header')
        size=struct.unpack_from('<I',data,offset+4)[0]
        offset+=8
        if size>len(data)-offset:raise ValueError('Incomplete segment')
        for value in data[offset:offset+size]:checksum^=value
        offset+=size
    end=(offset+16)&~15
    if end>len(data) or data[end-1]!=checksum:raise ValueError('Bad segment checksum')
    if data[23]!=1 or end+32!=len(data) or hashlib.sha256(data[:end]).digest()!=data[end:]:
        raise ValueError('Expected an unmodified application binary with appended SHA-256')
    return hashlib.sha256(data).hexdigest()

