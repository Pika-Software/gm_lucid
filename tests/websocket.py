#!/usr/bin/env python3
# The WebSocket client against another implementation. Usage: tests/websocket.py <websocket_test>. Needs the package
# `websockets` ( else it is skipped ) and openssl for TLS, about 5 s
import asyncio, os, random, ssl, subprocess, sys, tempfile

try:
    from websockets.asyncio.server import serve
    from websockets.exceptions import ConnectionClosed
    from websockets.extensions.permessage_deflate import ServerPerMessageDeflateFactory
except ImportError:
    print("skipped: no module `websockets`")
    sys.exit(77)

TEST = [*sys.argv[1:-1], os.path.abspath(sys.argv[-1])]  # a launcher like wine can come first
failed = 0

def check(name, ok, detail=""):
    global failed
    failed += not ok
    print("%s: %s" % (name, "ok" if ok else "FAILED %r" % (detail,)), flush=True)

async def client(url, *options):
    process = await asyncio.create_subprocess_exec(*TEST, "--echo", url, *options, stdout=asyncio.subprocess.PIPE)
    out, _ = await asyncio.wait_for(process.communicate(), 40)
    return (out.decode().strip().split("|", 3) + [""] * 4)[:4]

rng = random.Random(1)
messages = ["", "a", "text \u20ac \U0001F600", b"", b"\0\xff", "x" * 125, "x" * 126, b"y" * 65535, b"y" * 65536, rng.randbytes(1 << 20),
            "a longer text that repeats, " * 50000, *(rng.randbytes(rng.randrange(300)) for _ in range(200)), *("message %d of many, all much the same" % i for i in range(300))]

async def run(name, *options, tls=None, extensions=None, ask=False, scheme="ws", subprotocols=None):
    seen = {}
    async def handler(socket):
        seen["headers"] = socket.request.headers
        seen["extensions"] = [type(extension).__name__ for extension in socket.protocol.extensions]
        try:
            async def send():
                for message in messages:
                    if isinstance(message, str) and rng.random() < 0.2 and len(message) > 1:
                        await socket.send([message[:len(message) // 2], message[len(message) // 2:]])  # two frames
                    else:
                        await socket.send(message)
            sender = asyncio.create_task(send())
            seen["same"] = all([await socket.recv() == message for message in messages])
            await sender
            await asyncio.wait_for(await socket.ping(b"payload"), 5)
            seen["pong"] = True
            if ask:
                await socket.send("close please")
                await socket.recv()
            else:
                await socket.close(4321, "done \u20ac")
        except ConnectionClosed as error:
            seen["close"] = error.rcvd and (error.rcvd.code, error.rcvd.reason)
    async with serve(handler, "127.0.0.1", 0, ssl=tls, compression=None, extensions=extensions, max_size=None, subprotocols=subprotocols) as server:
        port = server.sockets[0].getsockname()[1]
        host = "game.example" if tls else "127.0.0.1"
        extra = ["connect=game.example:%d:127.0.0.1:%d" % (port, port)] if tls else []
        answer = await client("%s://%s:%d/" % (scheme, host, port), *options, *extra)
    good = seen.get("same") and seen.get("pong") and answer == (["101", "3000", "as you wish", ""] if ask else ["101", "4321", "done \u20ac", ""])
    if ask: good = good and seen.get("close") == (3000, "as you wish")
    check(name, good, (answer, seen))
    return seen

async def main():
    await run("plain, the server closes")
    await run("plain, the client closes", ask=True)
    seen = await run("subprotocol", "protocol=game", subprotocols=["chat", "game"])
    check("only the subprotocol was asked for", seen["headers"].get("Sec-WebSocket-Protocol") == "game", seen)
    deflate = lambda **options: [ServerPerMessageDeflateFactory(**options)]
    for label, options in {"": {}, ", no takeover": dict(server_no_context_takeover=True, client_no_context_takeover=True), ", small window": dict(server_max_window_bits=9)}.items():
        seen = await run("compression" + label, "compression", extensions=deflate(**options))
        check("it was used" + label, seen.get("extensions") == ["PerMessageDeflate"], seen)
    seen = await run("compression that was not asked for", extensions=deflate())
    check("it was not used", seen.get("extensions") == [], seen)

    with tempfile.TemporaryDirectory() as folder:
        pem, key = os.path.join(folder, "a.pem"), os.path.join(folder, "a.key")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", key, "-out", pem, "-days", "30",
                        "-subj", "/CN=game.example", "-addext", "subjectAltName=DNS:game.example"], check=True, capture_output=True)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(pem, key)
        await run("TLS", "ca=" + pem, "compression", tls=context, extensions=deflate(), scheme="wss")
        async def nothing(socket): pass
        async with serve(nothing, "127.0.0.1", 0, ssl=context) as server:
            port = server.sockets[0].getsockname()[1]
            answer = await client("wss://game.example:%d/" % port, "connect=game.example:%d:127.0.0.1:%d" % (port, port))
        check("unknown certificate is refused", answer[0] == "0" and answer[1] == "1006" and answer[3] != "", answer)

asyncio.run(main())
sys.exit(failed != 0)
