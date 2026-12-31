"""Personalize q5 without a compiler. Keep private/q5 offline and backed up."""
import argparse
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import secrets
import struct
import zlib
from datetime import datetime, timedelta, timezone
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID

ROOT = Path(__file__).resolve().parents[1]
MARK = b'QC4-SEED-v1'.ljust(16, b'\0')
EMPTY = MARK + bytes(124)
PREFIX = 'QC-ZB-GW-WRG1-q5-'
WEB_MARK = b'QC5-HTTPS-v1'.ljust(16, b'\0')
WEB_EMPTY = WEB_MARK + bytes(744)

def new_web(host):
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, 'zigbee-router.local')])
    names = [x509.DNSName('zigbee-router.local')]
    if host:
        names.append(x509.IPAddress(ipaddress.IPv4Address(host)))
    now = datetime.now(timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now-timedelta(days=1)).not_valid_after(now+timedelta(days=3650))
            .add_extension(x509.SubjectAlternativeName(names), critical=False)
            .add_extension(x509.BasicConstraints(ca=False,path_length=None),critical=True)
            .add_extension(x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]),critical=False)
            .sign(key,hashes.SHA256()))
    return dict(password=secrets.token_urlsafe(18), seed=secrets.token_hex(32),
                scalar=key.private_numbers().private_value.to_bytes(32,'big').hex(),
                der=cert.public_bytes(serialization.Encoding.DER).hex())

def web_record(web):
    der = bytes.fromhex(web['der'])
    key = bytes.fromhex(web['scalar'])
    seed = bytes.fromhex(web['seed'])
    pwd = web['password'].encode('ascii')
    if not (0 < len(der) <= 640 and len(key)==len(seed)==32 and len(pwd)==24):
        raise ValueError('Invalid dashboard record')
    pub = ec.derive_private_key(int.from_bytes(key,'big'),ec.SECP256R1()).public_key()
    if pub.public_numbers()!=x509.load_der_x509_certificate(der).public_key().public_numbers():
        raise ValueError('Certificate mismatch')
    block = struct.pack('<16s32s32s32sI640s',WEB_MARK,key,seed,hashlib.sha256(pwd).digest(),len(der),der)
    return block + struct.pack('<I', zlib.crc32(block))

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

def template(data, record, ota, web):
    if data.count(WEB_EMPTY)!=1 or data.index(WEB_EMPTY)%4:
        raise ValueError('Expected one blank q5 HTTPS record')
    if data.count(EMPTY) != 1 or data.index(EMPTY)%4 or b'QC-WRG1-config-v1' not in data:
        raise ValueError('Expected an unprovisioned q5 template')
    if ota and (data[8:16] != b'\xff'*8 or sum(data[:-4]) != int.from_bytes(data[-4:],'little')):
        raise ValueError('Invalid OTA template')
    data = data.replace(EMPTY, record).replace(WEB_EMPTY,web_record(web))
    if ota:
        data = data[:-4] + struct.pack('<I', sum(data[:-4]))
    return data

def verified(path):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest()+'  '+path.name not in (path.parent/'SHA256SUMS').read_text().splitlines():
        raise ValueError('Template not listed or checksum mismatch')
    return data

def prepare(source, out, old_key=None, client=None, host=None):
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
    if 'web' not in info:
        info['web']=new_web(host)
        tmp=file.with_suffix('.tmp')
        with tmp.open('x') as f: json.dump(info,f,indent=2)
        tmp.replace(file)
    web=info['web']
    der=bytes.fromhex(web['der'])
    (out/'router.cer').write_bytes(der)
    (out/'dashboard-password.txt').write_text(web['password']+'\n')
    print('HTTPS certificate SHA-256:',hashlib.sha256(der).hexdigest())
    record=identity(keys,info['setup_password'],address(info['migration_ip']) if info['migration_ip'] else 0)
    if (out/'q2.key').exists() and (out/'q2.key').read_bytes()!=keys:
        raise ValueError('Key mismatch. Preserve this directory and check recovery.json')
    (out/'q2.key').write_bytes(keys)
    checks=[]
    for suffix in ('ram_all.bin','ota.bin'):
        if suffix=='ram_all.bin' and info['migration_ip']: continue
        name=PREFIX+suffix
        data=template(verified(source/name),record,suffix=='ota.bin',web)
        (out/name).write_bytes(data)
        checks.append(hashlib.sha256(data).hexdigest()+'  '+name)
    (out/'SHA256SUMS').write_bytes(('\n'.join(checks)+'\n').encode())
    print('Private images prepared. Back up',file,'before flashing. Never upload this folder.')

if __name__=='__main__':
    os.umask(0o077)
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--templates',type=Path,default=ROOT/'artifacts/q5')
    parser.add_argument('--out',type=Path,default=ROOT/'private/q5')
    parser.add_argument('--migrate-key',type=Path)
    parser.add_argument('--client',help='Current maintenance computer IPv4 for migration only')
    parser.add_argument('--host',help='Optional reserved router IPv4 for its HTTPS certificate')
    a=parser.parse_args()
    if bool(a.migrate_key)!=bool(a.client):parser.error('Migration needs both --migrate-key and --client')
    if a.client: address(a.client)
    prepare(a.templates,a.out,a.migrate_key,a.client,a.host)
