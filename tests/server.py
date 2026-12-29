"""Known clients against our server: http.client, websockets ( if it is there ), and damaged requests. Usage: server.py <server_test>"""
import http.client, random, socket, subprocess, sys, threading, time

process = subprocess.Popen([sys.argv[1], "--serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
port = int(process.stdout.readline())
failed = 0


def check(label, fine):
    global failed
    failed += not fine
    print(label + ":", "ok" if fine else "FAILED", flush=True)


connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
fine = True
for i in range(300):
    body = random.randbytes(random.choice([0, 1, 100, 70000])) if i % 2 else None
    connection.request("POST" if body is not None else "GET", f"/{i}", body, {"X-Number": str(i)})
    answer = connection.getresponse().read()
    fine = fine and answer == (body or f"/{i}".encode())
check("300 requests on one connection", fine)
connection.request("GET", "/stream")
check("chunks", connection.getresponse().read() == b"".join(bytes([97 + i % 26]) * 1000 for i in range(100)))
connection.request("POST", "/", iter([b"ab", b"c" * 5000, b"d"]), encode_chunked=True, headers={"Transfer-Encoding": "chunked"})
check("body in chunks", connection.getresponse().read() == b"ab" + b"c" * 5000 + b"d")

results = []


def many(number):
    own = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
    for i in range(50):
        own.request("GET", f"/{number}/{i}")
        results.append(own.getresponse().read() == f"/{number}/{i}".encode())


threads = [threading.Thread(target=many, args=(i,)) for i in range(40)]
for thread in threads: thread.start()
for thread in threads: thread.join()
check("40 clients at once", len(results) == 2000 and all(results))

random.seed(1)
seeds = [
    b"GET /a HTTP/1.1\r\nHost: a\r\n\r\n",
    b"POST /a HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\nT: 1\r\n\r\n",
    b"POST / HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 3\r\n\r\nabcGET / HTTP/1.0\r\n\r\n",
    b"GET /w HTTP/1.1\r\nHost: a\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
    b"Sec-WebSocket-Extensions: permessage-deflate\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n"
    b"\x81\x85\x01\x02\x03\x04" + bytes(a ^ b for a, b in zip(b"hello", b"\x01\x02\x03\x04\x01")) + b"\xc1\x87\0\0\0\0\xf2\x48\xcd\xc9\xc9\x07\0" + b"\x89\x80\0\0\0\0\x88\x80\0\0\0\0",
]
end = time.time() + 10
count = 0
while time.time() < end and process.poll() is None:
    data = bytearray(random.choice(seeds) + random.choice(seeds))
    for _ in range(random.randrange(1, 6)):
        at = random.randrange(len(data))
        action = random.randrange(4)
        if action == 0: data[at] = random.randrange(256)
        elif action == 1: del data[at:at + random.randrange(1, 9)]
        elif action == 2: data[at:at] = random.choice([b"\r\n", b"\0", b":", b"0", b"\xff\xff", b"a" * 300])
        else: data[at:at] = data[random.randrange(len(data)):][:40]
        if not data: break
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
            cut = random.randrange(len(data) + 1)
            raw.sendall(data[:cut])
            raw.sendall(data[cut:])
            if random.random() < 0.2:
                raw.settimeout(0.01)
                raw.recv(1000)
    except OSError:
        pass
    count += 1
connection.request("GET", "/alive")
check(f"alive after {count} damaged requests", connection.getresponse().read() == b"/alive")

try:
    from websockets.sync.client import connect
except ImportError:
    print("websockets: not installed, skipped")
else:
    for compression in (None, "deflate"):
        with connect(f"ws://127.0.0.1:{port}/", compression=compression, max_size=None) as client:
            fine = (client.response.headers.get("Sec-WebSocket-Extensions") is not None) == (compression is not None)
            for size in (0, 1, 125, 126, 65535, 65536, 3000000):
                for message in ("ä" * size, random.randbytes(size)):
                    client.send(message)
                    fine = fine and client.recv() == message
            client.send([b"in ", b"parts"])
            fine = fine and client.recv() == b"in parts"
            fine = fine and client.ping().wait(5)
        check(f"websockets, compression {compression}", fine and client.close_code == 1000)

process.stdin.close()
check("clean end", process.wait(20) == 0)
sys.exit(failed != 0)
