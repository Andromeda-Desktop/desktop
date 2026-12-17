#!/usr/bin/env python3
"""Disposable Shelf regression fixture: withhold the first indexed search reply."""
from pathlib import Path
import socket
import sys
import threading

sock, fresh = map(Path, sys.argv[1:])
assert sock.name == "andromeda-index.sock"
assert fresh.name == "invoice.txt" and fresh.is_file()
server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
server.bind(str(sock))
server.listen()
first = None
lock = threading.Lock()


def serve(conn):
    global first
    with conn, conn.makefile("rb") as requests:
        for request in requests:
            if not request.startswith(b"query "):
                conn.sendall(b"\n")
                continue
            with lock:
                if first is None:
                    first = conn
                    # Deliberately no final blank line. Keep the connection open.
                    row = fresh.with_name("minutes.txt")
                    conn.sendall(f"{row}\t0\t10\ttext\tcontent\n".encode())
                elif first is not conn:
                    conn.sendall(f"{fresh}\t0\t10\ttext\tname\n\n".encode())


with server:
    while True:
        conn, _ = server.accept()
        threading.Thread(target=serve, args=(conn,), daemon=True).start()
