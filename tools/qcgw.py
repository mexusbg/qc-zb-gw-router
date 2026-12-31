"""Local q2 management client. Requires Python cryptography. No raw console."""
import argparse
import hashlib
import os
from pathlib import Path
import socket
import struct
import time
import zlib

from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

ROOT = Path(__file__).resolve().parents[1]
KEY = ROOT / 'private/q5/q2.key'
OPS = {'status': 1, 'lamps': 2, 'bridge': 3, 'radio': 4}


def checked_image(kind, path, keys):
    if path is None:
        if kind in ('radio', 'bridge'):
            raise ValueError('Specify a firmware file')
        return b''
    b = path.read_bytes()
    digest = hashlib.sha256(b).hexdigest()
    if digest + '  ' + path.name not in (path.parent/'SHA256SUMS').read_text().splitlines():
        raise ValueError('Missing or mismatched SHA256SUMS entry')
    return validate(kind,path.name,b,keys)


def validate(kind,name,b,keys):
    if kind == 'radio':
        if (not name.endswith('.gbl') or not 100 <= len(b) <= 0x77000+76
                or b[52:64] != struct.pack('<III', 0xfd0303fd, len(b)-72, 0)
                or b'QCR3 joined=' not in b or b'TYZS3-router' not in b
                or zlib.crc32(b) != 0x2144df1c):
            raise ValueError('Expected app-only router r3-compatible GBL')
    elif kind == 'bridge':
        if (not name.endswith('-ota.bin') or not 64 <= len(b) <= 0x74004
                or b[8:16] != b'\xff'*8 or b'QC-WRG1-managed-v1' not in b
                or hashlib.sha256(keys).hexdigest()[:24].encode() not in b
                or keys[:32] not in b or keys[32:] not in b
                or sum(b[:-4]) & 0xffffffff != int.from_bytes(b[-4:], 'little')):
            raise ValueError('Expected this bridge’s personalized OTA image')
    else:
        raise ValueError('Unexpected file')
    return b


def exchange(sock, keys, op, data):
    if len(keys) != 64:
        raise ValueError('Bad key file')
    challenge = b''
    while len(challenge) < 12:
        piece = sock.recv(12 - len(challenge))
        if not piece:
            raise ConnectionError('No challenge')
        challenge += piece
    if challenge[:4] != b'QCG2':
        raise ValueError('Wrong service')
    aad = challenge + struct.pack('<II', op, len(data))
    nonce = os.urandom(12)
    sock.sendall(aad[12:] + nonce + ChaCha20Poly1305(keys[:32]).encrypt(nonce, data, aad))
    reply = b''
    while len(reply) < 1024:
        chunk = sock.recv(1024)
        if not chunk:
            break
        reply += chunk
    if not 16 < len(reply) < 1024:
        raise ConnectionError('No valid response. Check status before any retry.')
    response = ChaCha20Poly1305(keys[32:]).decrypt(nonce, reply, aad).decode('ascii')
    if not response.startswith('OK QC-WRG1-managed-v1 ') or 'id='+hashlib.sha256(keys).hexdigest()[:24] not in response:
        raise RuntimeError(response)
    return response


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=OPS)
    parser.add_argument('image', type=Path, nargs='?')
    parser.add_argument('--host', required=True)
    parser.add_argument('--key', type=Path, default=KEY)
    parser.add_argument('--apply', action='store_true', help='Allow a firmware write')
    args = parser.parse_args()
    keys = args.key.read_bytes()
    image = checked_image(args.command, args.image, keys)

    def call(command, data=b''):
        with socket.create_connection((args.host, 9443), timeout=6) as sock:
            sock.settimeout(180 if data else 8)
            return exchange(sock, keys, OPS[command], data)

    if not image:
        print(call(args.command))
        return
    print('Validated', len(image), 'bytes', hashlib.sha256(image).hexdigest())
    if not args.apply:
        print('Offline check only. No connection or flash.')
        return
    before = call('status')
    print(before)
    if args.command == 'radio' and 'fresh=1' in before and 'loader=0' in before:
        raise SystemExit('Radio reports no compatible communication bootloader')
    print(call(args.command, image))
    for _ in range(25):
        time.sleep(3)
        try:
            after = call('status')
        except OSError:
            continue
        if args.command == 'radio':
            if 'fresh=1 QCR3 joined=1' not in after:
                continue
        elif any(next(x for x in before.split() if x.startswith(field+'=')) in after.split()
                 for field in ('slot','boot')):
            continue
        print('Post-update health', after)
        return
    raise SystemExit('Post-update health unconfirmed. Check status before any retry.')


if __name__ == '__main__':
    main()
