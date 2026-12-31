"""Personalize q4 without a compiler. Keep private/q4 offline and backed up."""
import argparse
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import secrets
import struct
import zlib

ROOT = Path(__file__).resolve().parents[1]
MARK = b'QC4-SEED-v1'.ljust(16, b'\0')
EMPTY = MARK + bytes(124)
PREFIX = 'QC-ZB-GW-WRG1-q4-'

def address(value):
    ip = ipaddress.IPv4Address(value)
    if ip.is_loopback or ip.is_multicast or ip.is_reserved or int(ip) >> 24 == 0:
        raise ValueError('Specify a unicast maintenance computer address')
    return int(ip)

def identity(keys, ap, client):
    if len(keys) != 64 or keys[:32] == keys[32:] or len(ap) != 24 or not ap.isalnum():
        raise ValueError('Invalid recovery credentials')
    token = hashlib.sha256(keys).hexdigest()[:24].encode()
    record = struct.pack('<16s64s25s25s2xI', MARK, keys, token, ap.encode('ascii'), client)
    return record + struct.pack('<I', zlib.crc32(record))

def template(data, record, ota):
    if data.count(EMPTY) != 1 or data.index(EMPTY)%4 or b'QC-WRG1-config-v1' not in data:
        raise ValueError('Expected an unprovisioned q4 template')
    if ota and (data[8:16] != b'\xff'*8 or sum(data[:-4]) != int.from_bytes(data[-4:],'little')):
        raise ValueError('Invalid OTA template')
    data = data.replace(EMPTY, record)
    if ota:
        data = data[:-4] + struct.pack('<I', sum(data[:-4]))
    return data

def verified(path):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest()+'  '+path.name not in (path.parent/'SHA256SUMS').read_text().splitlines():
        raise ValueError('Template not listed or checksum mismatch')
    return data

def prepare(source, out, old_key=None, client=None):
    out.mkdir(mode=0o700,parents=True,exist_ok=True)
    file = out/'recovery.json'
    if file.exists():
        info=json.loads(file.read_text())
        keys=bytes.fromhex(info['key'])
        if old_key and (keys != old_key.read_bytes() or info['migration_ip']!=client):
            raise ValueError('This directory is already assigned to a different device')
    else:
        if any(out.iterdir()): raise ValueError('Restore recovery.json first or use an empty private directory')
        keys=old_key.read_bytes() if old_key else secrets.token_bytes(64)
        info=dict(key=keys.hex(), setup_password=secrets.token_hex(12),migration_ip=client,
                  setup_ssid='QC-GW-Setup-'+hashlib.sha256(keys).hexdigest()[:6])
        with file.open('x') as f: json.dump(info,f,indent=2)
    record=identity(keys,info['setup_password'],address(info['migration_ip']) if info['migration_ip'] else 0)
    if (out/'q2.key').exists() and (out/'q2.key').read_bytes()!=keys:
        raise ValueError('Key mismatch. Preserve this directory and check recovery.json')
    (out/'q2.key').write_bytes(keys)
    checks=[]
    for suffix in ('ram_all.bin','ota.bin'):
        if suffix=='ram_all.bin' and info['migration_ip']: continue
        name=PREFIX+suffix
        data=template(verified(source/name),record,suffix=='ota.bin')
        (out/name).write_bytes(data)
        checks.append(hashlib.sha256(data).hexdigest()+'  '+name)
    (out/'SHA256SUMS').write_bytes(('\n'.join(checks)+'\n').encode())
    print('Private images prepared. Back up',file,'before flashing. Never upload this folder.')

if __name__=='__main__':
    os.umask(0o077)
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--templates',type=Path,default=ROOT/'artifacts/q4')
    parser.add_argument('--out',type=Path,default=ROOT/'private/q4')
    parser.add_argument('--migrate-key',type=Path)
    parser.add_argument('--client',help='Current maintenance computer IPv4 for migration only')
    a=parser.parse_args()
    if bool(a.migrate_key)!=bool(a.client):parser.error('Migration needs both --migrate-key and --client')
    if a.client: address(a.client)
    prepare(a.templates,a.out,a.migrate_key,a.client)
