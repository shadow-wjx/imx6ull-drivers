#!/usr/bin/env python3
import socket, struct, threading, json
from http.server import HTTPServer, BaseHTTPRequestHandler

samples, lock = [], threading.Lock()

def recv_thread():
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('0.0.0.0', 9000)); s.listen(1)
    print('waiting for board on 9000 ...')
    while True:
        conn, addr = s.accept()
        print('board connected', addr)
        buf = b''
        try:
            while True:
                data = conn.recv(4096)
                if not data:
                    break
                buf += data
                while len(buf) >= 16:
                    x, y, z, ts = struct.unpack('>hhhxxq', buf[:16])
                    buf = buf[16:]
                    with lock:
                        samples.append((x, y, z))
                        if len(samples) > 300:
                            samples.pop(0)
        except Exception as e:
            print('recv error:', e)
        conn.close()
        print('board disconnected, waiting again ...')

threading.Thread(target=recv_thread, daemon=True).start()

class H(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith('/data'):
            with lock:
                body = json.dumps(samples).encode()
            self.send_response(200)
            self.send_header('Content-Type','application/json')
            self.send_header('Access-Control-Allow-Origin','*')
            self.end_headers(); self.wfile.write(body)
        else:
            body = open('/home/ubuntu/code/drivers/myiio/plot.html','rb').read()
            self.send_response(200)
            self.send_header('Content-Type','text/html; charset=utf-8')
            self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass

print('open http://192.168.175.50:8888/')
HTTPServer(('0.0.0.0', 8888), H).serve_forever()
