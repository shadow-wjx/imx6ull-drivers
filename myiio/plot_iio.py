#!/usr/bin/env python3
import socket, struct, time
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

sock = socket.socket()
sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
sock.bind(('0.0.0.0', 9000))
sock.listen(1)
print('waiting for board ...')
conn, addr = sock.accept()
print('connected', addr)

xs, ys, zs = [], [], []
buf = b''
t0 = time.time()
conn.settimeout(1.0)

while time.time() - t0 < 5:
    try:
        data = conn.recv(4096)
    except socket.timeout:
        continue
    if not data:
        break
    buf += data
    while len(buf) >= 16:
        x, y, z, ts = struct.unpack('>hhhxxq', buf[:16])
        buf = buf[16:]
        xs.append(x); ys.append(y); zs.append(z)

print('samples =', len(xs))
if not xs:
    print('no data, check board')
    raise SystemExit(1)

fig, ax = plt.subplots(figsize=(11, 5))
ax.plot(xs, label='X', lw=1)
ax.plot(ys, label='Y', lw=1)
ax.plot(zs, label='Z', lw=1)
ax.set_ylim(-20000, 20000)
ax.set_xlabel('sample'); ax.set_ylabel('raw')
ax.legend(loc='upper right'); ax.grid(alpha=0.3)
ax.set_title('MPU6050 5s capture (IIO buffer)')
plt.tight_layout()
plt.savefig('/tmp/iio.png', dpi=120)
print('saved /tmp/iio.png')
