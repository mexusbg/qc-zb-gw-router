"""Local-only QC-GW-01 dashboard. The management key never goes to the LAN."""
import argparse
import getpass
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import ipaddress
import json
from pathlib import Path
import secrets
import socket
import time
import provision
import qcgw


class Router:
    def __init__(self, host, recovery, mqtt=None):
        self.host = str(ipaddress.IPv4Address(host))
        self.info = json.loads(recovery.read_text())
        self.keys = bytes.fromhex(self.info['key'])
        client = self.info['migration_ip']
        self.identity = provision.identity(self.keys, self.info['setup_password'],
                                           provision.address(client) if client else 0)
        self.mqtt = mqtt

    def call(self, op=1, data=b''):
        with socket.create_connection((self.host,9443), timeout=6) as sock:
            sock.settimeout(180 if op in (3,4) else 12)
            text = qcgw.exchange(sock,self.keys,op,data)
        # Split bridge and UART fields to avoid overwriting the two uptimes.
        bridge, _, radio = text.partition(' QCR3 ')
        def fields(s):
            return dict(item.split('=',1) for item in s.split() if '=' in item)
        b = fields(bridge)
        b.pop('id',None)
        return dict(bridge=b, radio=fields(radio) if b.get('fresh')=='1' else {},
                    mqtt=bool(self.mqtt), host=self.host)

    def upload(self, target, binary, digest, apply):
        if not binary or hashlib.sha256(binary).hexdigest()!=digest.lower():
            raise ValueError('Check the SHA-256 from the release manifest')
        if target == 'bridge':
            if provision.EMPTY in binary:
                binary = provision.template(binary,self.identity,True,self.info['web'])
            if self.identity not in binary or provision.web_record(self.info['web']) not in binary: raise ValueError('Different bridge identity')
            name = 'update-ota.bin'
        elif target=='radio':
            name = 'update.gbl'
        else: raise ValueError('Choose a target')
        binary = qcgw.validate(target,name,binary,self.keys)
        if not apply: return {'message':'Image and checksum verified. No flash requested.'}
        before = self.call()
        if before['bridge'].get('build')!='q5' or before['bridge'].get('profile')!='2':
            raise ValueError('Wait for a stable q5 profile')
        if target=='radio' and before['radio'].get('loader')!='1':
            raise ValueError('Radio loader unavailable')
        self.call(qcgw.OPS[target],binary)
        for _ in range(25):
            time.sleep(3)
            try: after = self.call()
            except OSError: continue
            if after['radio'].get('joined')!='1': continue
            if target=='bridge':
                if any(after['bridge'][field]==before['bridge'][field] for field in ('boot','slot')):continue
            elif int(after['radio']['up'])>=int(before['radio']['up']):continue
            return dict(after,message='Update and restart verified.')
        raise RuntimeError('Check live status before any retry')

    def command(self,path,d):
        if path=='/status':return self.call()
        if path=='/lamps':return self.call(2)
        if path=='/led' and type(d['enable']) is bool:return self.call(7,bytes([d['enable']]))
        if path=='/learn':return self.call(8)
        if path=='/confirm' and type(d['pin']) is int and 0<=d['pin']<=96:return self.call(9,bytes([d['pin']]))
        if path=='/wifi':
            ip,ssid,pw=d['ip'],d['ssid'],d['pw']
            provision.address(ip)
            if self.call()['bridge'].get('profile')!='2':
                raise ValueError('Wait for migration before changing Wi-Fi')
            if not (1<=len(ssid)<=32 and 8<=len(pw)<=63 and ssid.isprintable() and pw.isprintable()):
                raise ValueError('Invalid network settings')
            self.call(5,('\n'.join((ip,ssid,pw))).encode('ascii'))
            return {'message':'Restarting. Check DHCP for the new address. A failed trial reverts after about two minutes.'}
        if path=='/setup' and d['confirm']=='SETUP':
            self.call(6,b'SETUP-4')
            return {'message':'Rebooting to setup. Use the private setup password in recovery.json.'}
        if path=='/radio-setting' and self.mqtt:
            field,v = d['field'],d['value']
            if not ((field=='transmit_power' and type(v) is int and 0<=v<=19) or
                    (field=='status_led' and v in ('ON','OFF'))):
                raise ValueError('Invalid radio setting')
            from paho.mqtt.publish import single
            broker,topic,user,pw=self.mqtt
            single(topic+'/set',json.dumps({field:v}),qos=1,hostname=broker,port=8883,
                   tls={},auth={'username':user,'password':pw} if user else None)
            for _ in range(8):
                time.sleep(1)
                state=self.call()
                if state['radio'].get('dbm' if field=='transmit_power' else 'led')==(
                    str(v) if field=='transmit_power' else str(int(v=='ON'))):
                    return state
            raise RuntimeError('Change unconfirmed')
        raise ValueError('Invalid operation')


class Handler(BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    timeout=8

    def send_data(self,data,content='application/json',code=200):
        self.send_response(code)
        self.send_header('Content-Type',content)
        self.send_header('Cache-Control','no-store')
        self.send_header('X-Content-Type-Options','nosniff')
        self.send_header('Referrer-Policy','no-referrer')
        self.send_header('Content-Security-Policy',"default-src 'none'; script-src 'nonce-"+self.server.token+"'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
        self.send_header('Content-Length',str(len(data)))
        if self.path=='/recovery': self.send_header('Content-Disposition','attachment; filename="recovery.json"')
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.headers.get('Host')!=self.server.authority or self.path!='/':
            return self.send_error(404)
        html = Path(__file__).with_name('dashboard.html').read_text(encoding='utf-8')
        self.send_data(html.replace('@TOKEN@',self.server.token).encode(),'text/html; charset=utf-8')

    def do_POST(self):
        h=self.headers
        try:
            n=int(h['Content-Length'])
            if not 0<=n<=0x77000+76: raise ValueError('Too large')
            body=self.rfile.read(n)
            if len(body)!=n: raise ValueError('Incomplete body')
        except (ValueError,TypeError):
            return self.send_error(400)
        if (h.get('Host')!=self.server.authority or h.get('Origin')!='http://'+self.server.authority or
            not secrets.compare_digest(h.get('X-QC-Token','').encode(),self.server.token.encode())):
            return self.send_error(403)
        try:
            r=self.server.router
            if self.path=='/login':
                if not secrets.compare_digest(body,self.server.code.encode()):
                    return self.send_data(b'{"error":"Check the session code in the terminal."}',code=403)
                return self.send_data(json.dumps({'session':self.server.session}).encode())
            if not secrets.compare_digest(h.get('X-QC-Session','').encode(),self.server.session.encode()):
                return self.send_data(b'{"error":"Start a new session."}',code=403)
            if self.path=='/recovery':
                if not secrets.compare_digest(body,r.info['setup_password'].encode()):
                    return self.send_data(b'{"error":"The setup password is required."}',code=403)
                result=r.info
            elif self.path in ('/check','/install'):
                result=r.upload(h['Target'],body,h['Digest-Hex'],self.path=='/install')
            else:
                result=r.command(self.path,json.loads(body))
        except (ValueError,TypeError,KeyError):
            return self.send_data(b'{"error":"Rejected input. Verify the file, checksum, identity and settings."}',code=400)
        except Exception:
            return self.send_data(b'{"error":"No confirmation. Check status and the key before retrying."}',code=502)
        self.send_data(json.dumps(result).encode())


def create(router,port):
    server=HTTPServer(('127.0.0.1',port),Handler)
    server.router=router
    server.authority='127.0.0.1:'+str(server.server_port)
    server.token=secrets.token_hex(24)
    server.code=secrets.token_hex(8)
    server.session=secrets.token_hex(32)
    return server


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host',required=True)
    parser.add_argument('--port',type=int,default=8754)
    parser.add_argument('--recovery',type=Path,default=provision.ROOT/'private/q5/recovery.json')
    parser.add_argument('--broker',help='Optional MQTT TLS broker hostname')
    parser.add_argument('--topic',help='Full Zigbee2MQTT device topic')
    parser.add_argument('--user')
    a=parser.parse_args()
    mqtt=None
    if a.broker:
        if not a.topic or any(ch in a.topic for ch in '#+'):parser.error('Provide the exact device topic')
        mqtt=(a.broker,a.topic,a.user,getpass.getpass('MQTT password: ') if a.user else None)
    with create(Router(a.host,a.recovery,mqtt),a.port) as http:
        print('http://'+http.authority,flush=True)
        print('Private session code (enter in your browser):',http.code,flush=True)
        http.serve_forever()
