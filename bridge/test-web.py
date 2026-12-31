"""Loopback-free TLS tests, simulated NOR and serial port only."""
import hashlib
import json
from pathlib import Path
import socket
import ssl
import subprocess
import sys
from contextlib import ExitStack

base=Path(__file__).resolve().parents[1]
unit=Path(sys.argv[1]).parent/'test-unit'
secret=json.loads((unit/'recovery.json').read_text())['web']['password']
ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
ctx.load_verify_locations(cadata=(unit/'router.cer').read_bytes())
bridge=next((base/'artifacts/q5').glob('*-ota.bin')).read_bytes()
radio=next((base/'artifacts/router-r5').glob('*.gbl')).read_bytes()
with ExitStack() as stack:
    pairs=[tuple(stack.enter_context(s) for s in socket.socketpair()) for _ in range(16)]
    child=stack.enter_context(subprocess.Popen([sys.argv[1],str(next(unit.glob('*-ota.bin')))],
        pass_fds=[b.fileno() for a,b in pairs],stdin=subprocess.PIPE,text=True))
    def request(path,body=b'',code=200,pw=secret,origin='https://zigbee-router.local',sha=None):
        a,b=pairs.pop()
        print(b.fileno(),file=child.stdin,flush=True)
        b.close()
        a.settimeout(8)
        with ctx.wrap_socket(a,server_hostname='zigbee-router.local') as sock:
            method='POST' if path else 'GET'
            h=(f'{method} /{path} HTTP/1.1\r\nHost: zigbee-router.local\r\n'
               f'Origin: {origin}\r\nX-QC-Password: {pw}\r\nContent-Length: {len(body)}\r\n'
               f'X-QC-SHA256: {sha or hashlib.sha256(body).hexdigest()}\r\n\r\n')
            sock.sendall(h.encode()+body)
            data=b''
            while chunk:=sock.recv(16384):
                data+=chunk
            head,result=data.split(b'\r\n\r\n',1)
            assert int(head.split()[1])==code,(path,head)
            return result
    try:
        assert b'Zigbee router' in request('')
        request('status',pw='wrong',code=403)
        request('status',origin='https://example.org',code=403)
        assert b'build=q5' in request('status')
        request('led',b'0')
        assert b'lamps=0' in request('status')
        request('check/bridge',bridge,sha='0'*64,code=400)
        request('check/bridge',radio,code=400)
        request('check/radio',bridge,code=400)
        request('check/bridge',bridge)
        request('check/radio',radio)
        request('install/bridge',bridge)
        assert b'slot=1536000' in request('status')
        request('install/radio',radio)
        request('wifi',b'192.0.2.10\nTestAP\n12345678')
        request('reset',b'RESET')
        print('PASS HTTPS, password, origin, LED, template upgrade, XMODEM, Wi-Fi and reset')
    finally:
        child.stdin.close()
        assert child.wait(timeout=3)==0
