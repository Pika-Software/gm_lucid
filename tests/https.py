#!/usr/bin/env python3
# Certificates and DNS servers against real ones on this computer. Usage: tests/https.py <http_test>. Needs openssl, about 5 s
import http.server, os, shutil, socket, ssl, struct, subprocess, sys, tempfile, threading

TEST = [*sys.argv[1:-1], os.path.abspath(sys.argv[-1])]  # a launcher like wine can come first
failed = 0

def check(name, ok, detail):
    global failed
    failed += not ok
    print("%s: %s" % (name, "ok" if ok else "FAILED %r" % (detail,)), flush=True)

def openssl(*args): subprocess.run(["openssl", *args], check=True, capture_output=True)

def get(url, *options, **env):
    out = subprocess.run([*TEST, "--get", url, *options], capture_output=True, text=True, timeout=20, env={**os.environ, **env}).stdout
    return (out.rstrip("\n").split("|", 3) + [""] * 4)[:4]

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def do_GET(self):
        body = ("hello " + self.headers["Host"]).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *args): pass

class Quiet(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, *args): pass  # refused handshakes are the point

def serve(cert=None, key=None, version=None):
    server = Quiet(("127.0.0.1", 0), Handler)
    if cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        if version: context.minimum_version = context.maximum_version = version
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_port

asked = []
def dns(address):
    # answers every A question with `address`
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", 0))
    def run():
        while True:
            query, peer = sock.recvfrom(4096)
            end = query.index(b"\0", 12) + 5
            question = query[12:end]
            asked.append(question)
            answers = question[-4:-2] == b"\0\1"
            reply = query[:2] + struct.pack(">HHHHH", 0x8180, 1, answers, 0, 0) + question
            if answers: reply += b"\xc0\x0c" + struct.pack(">HHIH", 1, 1, 60, 4) + socket.inet_aton(address)
            sock.sendto(reply, peer)
    threading.Thread(target=run, daemon=True).start()
    return "127.0.0.1:%d" % sock.getsockname()[1]

with tempfile.TemporaryDirectory() as folder:
    path = lambda name: os.path.join(folder, name)
    # own config: the one of the system differs between OpenSSL versions and LibreSSL
    with open(path("ca.cnf"), "w") as file: file.write("""
[req]
distinguished_name = dn
x509_extensions = v3_ca
[dn]
[v3_ca]
basicConstraints = critical,CA:TRUE
keyUsage = critical,keyCertSign,cRLSign
subjectKeyIdentifier = hash
[ca]
default_ca = test_ca
[test_ca]
database = {0}/index.txt
new_certs_dir = {0}
serial = {0}/serial
default_md = sha256
policy = any
unique_subject = no
[any]
commonName = supplied
""".format(folder.replace("\\", "/")))
    open(path("index.txt"), "w").close()
    with open(path("serial"), "w") as file: file.write("1000\n")
    openssl("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", path("ca.key"))
    openssl("req", "-x509", "-new", "-config", path("ca.cnf"), "-key", path("ca.key"), "-sha256", "-days", "30", "-subj", "/CN=lucid test ca", "-out", path("ca.pem"))
    def certificate(name, san, *dates):
        openssl("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", path(name + ".key"))
        openssl("req", "-new", "-config", path("ca.cnf"), "-key", path(name + ".key"), "-subj", "/CN=" + san, "-out", path(name + ".csr"))
        with open(path(name + ".ext"), "w") as file: file.write("subjectAltName=DNS:%s\nextendedKeyUsage=serverAuth\n" % san)
        openssl("ca", "-batch", "-notext", "-config", path("ca.cnf"), "-cert", path("ca.pem"), "-keyfile", path("ca.key"), "-in", path(name + ".csr"),
                "-out", path(name + ".pem"), "-extfile", path(name + ".ext"), *(dates or ("-days", "30")))
        return path(name + ".pem"), path(name + ".key")

    good = certificate("good", "game.example")
    expired = certificate("expired", "game.example", "-startdate", "20200101000000Z", "-enddate", "20200201000000Z")
    ca = "ca=" + path("ca.pem")
    server = dns("127.0.0.1")

    for label, version in ("1.2", ssl.TLSVersion.TLSv1_2), ("1.3", ssl.TLSVersion.TLSv1_3):
        port = serve(*good, version)
        answer = get("https://game.example:%d/" % port, ca, "dns=" + server)
        check("TLS %s, own DNS server and CA" % label, answer == ["200", "127.0.0.1", "", "hello game.example:%d" % port], answer)
    check("the DNS server was asked", any(b"\4game\7example" in question for question in asked), asked)

    answer = get("https://game.example:%d/" % port, "dns=" + server)
    check("unknown CA is refused", answer[0] == "0" and answer[2] != "" and answer[3] == "", answer)
    answer = get("https://other.example:%d/" % port, ca, "dns=" + server)
    check("wrong name is refused", answer[0] == "0" and answer[2] != "" and answer[3] == "", answer)
    answer = get("https://game.example/", ca, "connect=game.example:443:127.0.0.1:%d" % port)
    check("pinned address, the name stays for TLS", answer[0] == "200" and answer[3] == "hello game.example", answer)
    answer = get("https://game.example:%d/" % serve(*expired), ca, "dns=" + server)
    check("expired certificate is refused", answer[0] == "0" and answer[2] != "" and answer[3] == "", answer)

    plain = serve()
    answer = get("http://game.example:%d/" % plain, "dns=" + server, "public")
    check("a public name with a private address is refused", answer[2] == "the address is not public", answer)
    answer = get("http://127.0.0.1:%d/" % plain, http_proxy="http://127.0.0.1:1", HTTP_PROXY="http://127.0.0.1:1", ALL_PROXY="http://127.0.0.1:1")
    check("proxies of the environment are ignored", answer[0] == "200", answer)

    node = shutil.which("node")
    if node:
        process = subprocess.Popen([node, os.path.join(os.path.dirname(os.path.abspath(__file__)), "http2.mjs"), *good], stdout=subprocess.PIPE, text=True)
        try:
            url = "https://game.example:%d" % int(process.stdout.readline())
            options = [ca, "dns=" + server]
            answer = get(url + "/wait", *options, "count=60")
            check("HTTP/2, 60 requests share one connection", answer[0] == "200" and answer[3] == "HTTP/2.0 GET 0 bytes, 1 sessions", answer)
            answer = get(url + "/", *options, "http1")
            check("HTTP/1.1 if it is wanted", answer[3].startswith("HTTP/1.1 GET"), answer)
            answer = get(url + "/", *options, "upload=3000001")
            check("a body in parts with HTTP/2", answer[3].startswith("HTTP/2.0 POST 3000001 bytes"), answer)
            answer = get(url + "/large?size=20000000", *options, "size", "count=2")
            check("a large body with HTTP/2", answer[0] == "200" and answer[2] == "" and answer[3] == "20000000", answer)
            answer = get(url + "/", "dns=" + server)
            check("unknown CA is refused with HTTP/2", answer[0] == "0" and answer[2] != "", answer)
        finally:
            process.kill()
    else:
        print("HTTP/2: skipped, needs node")

sys.exit(failed != 0)
