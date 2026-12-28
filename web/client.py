import http.client
import time
import hashlib

def ready(port):
    end = time.monotonic() + 15
    while time.monotonic() < end:
        try:
            c = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            c.request("GET", "/7")
            r = c.getresponse()
            answer = r.read()
            assert r.status == 200 and len(answer) == 64
            return c, answer
        except OSError:
            time.sleep(.01)
    raise RuntimeError("service unavailable")

node, node_answer = ready(8002)
conn, answer = ready(8001)
print("ready", answer.decode(), node_answer.decode(), flush=True)
print("\x01", flush=True)
last = time.monotonic_ns()
while True:
    conn.request("GET", "/7")
    r = conn.getresponse()
    if r.status != 200 or r.read() != answer:
        raise RuntimeError("service returned a different response")
    now = time.monotonic_ns()
    print("http", (now - last) // 1000, flush=True)
    last = now
