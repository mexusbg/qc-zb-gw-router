"""Generate only in the transient build tree. Never log the resulting header."""
from pathlib import Path
import hashlib
import sys
import os
import ipaddress
client = ipaddress.IPv4Address(os.environ["QCGW_CLIENT_IP"])
if client.is_unspecified or client.is_multicast or client.is_loopback or client.is_reserved:
    raise SystemExit("Use the maintenance computer's unicast IPv4 address")
print(f"#define QCGW_CLIENT_IPV4 0x{int(client):08x}u")

keys = Path(sys.argv[1]).read_bytes()
if len(keys) != 64 or keys[:32] == keys[32:]:
    raise SystemExit("Expected two independent 32-byte keys")
print('#define DEVICE_ID "' + hashlib.sha256(keys).hexdigest()[:24] + '"')
for name, data in [('request_key', keys[:32]), ('reply_key', keys[32:])]:
    print('static const unsigned char ' + name + '[32]={' + ','.join(map(str, data)) + '};')
