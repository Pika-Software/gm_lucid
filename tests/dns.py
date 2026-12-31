#!/usr/bin/env python3
"""Compares answers of the DNS servers of the system with DNS over HTTPS. Usage: tests/dns.py <net_test>, needs the internet."""
import json
import subprocess
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor

QUESTIONS = [
    ("cloudflare.com", 1), ("cloudflare.com", 28), ("cloudflare.com", 2), ("cloudflare.com", 15), ("cloudflare.com", 16), ("cloudflare.com", 6),
    ("cloudflare.com", 43), ("cloudflare.com", 48), ("cloudflare.com", 257), ("cloudflare.com", 65), ("one.one.one.one", 1), ("1.1.1.1.in-addr.arpa", 12),
    ("www.wikipedia.org", 5), ("_xmpp-server._tcp.jabber.org", 33), ("fedoraproject.org", 52), ("_443._tcp.fedoraproject.org", 52), ("example.com", 16),
    ("surely-not-there-lucid.com", 1), (".", 2),
]

# Also no answer at all, twice: the one of macOS runners is silent about the long TXT records of cloudflare.com.
# SERVFAIL, NOTIMP, REFUSED: some DNS servers do not answer every type, the ones of GitHub runners none of DNSSEC
TIMEOUT = "error Timeout while contacting DNS servers"
REFUSALS = (2, 4, 5, TIMEOUT)
MOST_REFUSED = 4


def same(text):
    # Cloudflare writes some types in its own way: other cases, brackets around hashes, no last dot
    return text.lower().replace('"', "").replace("( ", "").replace(" )", "").rstrip(".")


def https(name, kind):
    request = urllib.request.Request(f"https://cloudflare-dns.com/dns-query?name={name}&type={kind}", headers={"Accept": "application/dns-json", "User-Agent": "lucid-test"})
    with urllib.request.urlopen(request, timeout=15) as response:
        answer = json.load(response)
    return answer["Status"], sorted((one["type"], same(one["data"])) for one in answer.get("Answer", []) if one["type"] != 46)


def ours(name, kind):
    lines = subprocess.run([sys.argv[1], "--dns", name, str(kind)], capture_output=True, text=True, timeout=60).stdout.splitlines()
    if not lines or lines[0].startswith("error"):
        return lines[0] if lines else "nothing", []
    records = [line.split(" ", 2) for line in lines[1:]]
    return int(lines[0]), sorted((int(kind), same(data)) for _, kind, data in records if kind != "46")


def compare(question):
    return question, https(*question), ours(*question)


def main():
    try:
        https("cloudflare.com", 1)
    except OSError as error:
        print("skipped, no internet:", error)
        return 77
    failed = refused = 0
    with ThreadPoolExecutor(8) as pool:
        for question, expected, got in pool.map(compare, QUESTIONS):
            if got[0] == TIMEOUT:
                got = ours(*question)
            if expected != got and got[0] in REFUSALS and not got[1]:
                refused += 1
                print(*question, "not answered by the DNS server of this system:", got[0])
                continue
            good = expected == got
            failed += not good
            print(*question, "ok" if good else f"DIFFERENT\n  https: {expected}\n  ours:  {got}")
    if refused > MOST_REFUSED:
        print("too many questions without an answer:", refused)
    return 1 if failed or refused > MOST_REFUSED else 0


sys.exit(main())
