"""What the python package does on the target (tests/boot/ports_test.py, step y): one line for each part that works,
a traceback for the first that does not.

    python3 check.py https://GOOD/hello.txt https://BAD/hello.txt
"""
import asyncio
import concurrent.futures
import curses
import hashlib
import multiprocessing
import os
import select
import signal
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import threading
import urllib.error
import urllib.request
import zlib


def square(n):
    return n * n


def files():
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "blob.z")
        data = bytes(range(256)) * 4096
        with open(path, "wb") as f:
            f.write(zlib.compress(data))
        with open(path, "rb") as f:
            assert zlib.decompress(f.read()) == data
        assert [e.name for e in os.scandir(d)] == ["blob.z"]
        db = sqlite3.connect(os.path.join(d, "t.db"))
        db.execute("PRAGMA journal_mode=wal")
        with db:
            db.execute("CREATE TABLE t(n INTEGER)")
            db.executemany("INSERT INTO t VALUES(?)", ((i,) for i in range(1000)))
        assert db.execute("SELECT sum(n) FROM t").fetchone() == (499500,)
        db.close()


def programs():
    out = subprocess.run(["sh", "-c", "tr a-z A-Z; exit 3"], input="piped", capture_output=True, text=True)
    assert (out.stdout, out.returncode) == ("PIPED", 3)
    slow = subprocess.Popen(["sleep", "60"])
    slow.send_signal(signal.SIGTERM)
    assert slow.wait(10) == -signal.SIGTERM


def threads():
    total, lock = 0, threading.Lock()

    def add():
        nonlocal total
        for _ in range(1000):
            with lock:
                total += 1
    some = [threading.Thread(target=add) for _ in range(8)]
    for t in some:
        t.start()
    for t in some:
        t.join()
    assert total == 8000
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        assert sum(pool.map(square, range(100))) == 328350


def processes():
    with multiprocessing.get_context("spawn").Pool(2) as pool:
        assert pool.map(square, range(20)) == [n * n for n in range(20)]
    with multiprocessing.get_context("forkserver").Pool(2) as pool:
        assert sum(pool.map(square, range(20))) == 2470


def network():
    async def echo(reader, writer):
        writer.write((await reader.readline()).upper())
        await writer.drain()
        writer.close()

    async def ask(port, n):
        reader, writer = await asyncio.open_connection("127.0.0.1", port)
        writer.write(f"client {n}\n".encode())
        line = await reader.readline()
        writer.close()
        return line == f"CLIENT {n}\n".encode()

    async def main():
        server = await asyncio.start_server(echo, "127.0.0.1", 0)
        port = server.sockets[0].getsockname()[1]
        async with server:
            assert all(await asyncio.gather(*(ask(port, n) for n in range(50))))
    asyncio.run(main())
    ep = select.epoll()
    ep.close()


def tls(good, bad):
    with urllib.request.urlopen(good, timeout=60) as r:
        print("https:", hashlib.sha256(r.read()).hexdigest())
    try:
        urllib.request.urlopen(bad, timeout=60)
    except urllib.error.URLError as e:
        assert isinstance(e.reason, ssl.SSLCertVerificationError), e
    else:
        raise AssertionError("a certificate from another authority was taken")


if __name__ == "__main__":
    print("python:", sys.version.split()[0], ssl.OPENSSL_VERSION.split()[1], sqlite3.sqlite_version)
    assert curses.version
    for part in (files, programs, threads, processes, network):
        part()
        print(part.__name__, "ok")
    tls(*sys.argv[1:3])
    print("tls ok")
