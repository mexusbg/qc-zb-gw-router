"""Exercise q2 over local socket pairs with fake flash and bootloader."""
import socket
import subprocess
import sys
from pathlib import Path
from contextlib import ExitStack

base = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(base/'tools'))
import qcgw

out = base/'private/q3'
keys = (out/'q2.key').read_bytes()
provisioned = out/'QC-ZB-GW-WRG1-q3-wifi-ota.bin'
bridge = qcgw.checked_image('bridge', provisioned if provisioned.exists() else out/'QC-ZB-GW-WRG1-q3-ota.bin', keys)
radio = qcgw.checked_image('radio', next((base/'artifacts/router-r5').glob('*.gbl')), keys)
with ExitStack() as stack:
    pairs = [tuple(stack.enter_context(s) for s in socket.socketpair()) for _ in range(13)]
    child = stack.enter_context(subprocess.Popen([sys.argv[1]],stdin=subprocess.PIPE,
        pass_fds=[b.fileno() for a,b in pairs],text=True))
    def control(i):
        print(i, file=child.stdin,flush=True)
    def run(op,data=b'',key=keys):
        a,b = pairs.pop()
        a.settimeout(4)
        control(b.fileno())
        b.close()
        return qcgw.exchange(a,key,op,data)
    def reject(op,data):
        try: run(op,data)
        except RuntimeError as err:
            assert str(err).startswith('ERR ')
        else: raise AssertionError('unexpected acceptance')
    try:
        try: run(1,key=bytes(64))
        except ConnectionError: pass
        else: raise AssertionError('wrong key accepted')
        assert 'fresh=1 QCR3 joined=1' in run(1)
        assert 'auth_errors=1' in run(2)
        reject(3,radio)
        reject(4,bridge)
        reject(4,radio[:-1])
        reject(4,radio[:-1]+bytes([radio[-1]^1]))
        reject(3,bridge[:-1]+bytes([bridge[-1]^1]))
        control(-1)
        reject(3,bridge)
        control(-2)
        assert 'slot=45056 ' in run(1)
        assert 'slot=1536000 ' in run(3,bridge)
        assert 'slot=45056 ' in run(3,bridge)
        control(-3)
        assert 'radio_written' in run(4,radio)
        control(f'-4 {len(radio)}')
        assert child.wait(timeout=3)==0
        print('PASS: encrypted status, lamps, wrong key, cross-target, truncation, checksums, readback failure, both slots, XMODEM with NAK and wrap')
    finally:
        if child.poll() is None: child.kill()
