#!/usr/bin/env python3
"""Mock greetd on the socket argv[1], appending every request to argv[2] as one JSON line.

Each create_session plays the next scenario from MOCK_SCENARIOS (comma separated), standing in for a PAM stack of
pam_gaze (sequential) then pam_unix:
  face     info "Look at the camera", then success once the info is acknowledged
  look     as face, and the check takes a second, as a camera does
  noface   info, a 2 s face check, info "Face not detected...", then a secret "Password:" prompt
  plain    a secret "Password:" prompt at once (nothing enrolled)
  race     pam_gaze simultaneous for a marker host: GAZE_MSG_LOOK_OR_PASSWORD, then the prompt at once
  nopass   success at once (an account with no password)
  deaf     a secret "Password:" prompt, then greetd stops reading (shutdown SHUT_RD, socket kept open): the
           greeter's next write fails with EPIPE and no hangup reaches its poll loop
  broken   create_session fails with greetd's own error (its session worker is gone)
The password "right" succeeds, and in race so does GAZE_CONFIRMED (the host saw gazed's match); anything else is an
auth_error. start_session succeeds. cancel_session succeeds, except after an auth_error: as in greetd, the session
worker has ended with the failed PAM run, so telling it to stop fails although greetd dropped the session.
"""
import json
import os
import socket
import struct
import sys
import time

sock_path, log_path = sys.argv[1], sys.argv[2]
scenarios = os.environ.get("MOCK_SCENARIOS", "face").split(",")


def send(conn, message):
    data = json.dumps(message).encode()
    conn.sendall(struct.pack("=I", len(data)) + data)


def recv(conn):
    head = conn.recv(4, socket.MSG_WAITALL)
    if len(head) < 4:
        return None
    (length,) = struct.unpack("=I", head)
    message = json.loads(conn.recv(length, socket.MSG_WAITALL))
    with open(log_path, "a") as out:
        out.write(json.dumps(message) + "\n")
    return message


def info(text):
    return {"type": "auth_message", "auth_message_type": "info", "auth_message": text}


# greetd's text when the session worker's socket has no reader (ECONNREFUSED on its datagram pair).
WORKER_GONE = {"type": "error", "error_type": "error",
               "description": "unable to send message: Connection refused (os error 111)"}
SECRET = {"type": "auth_message", "auth_message_type": "secret", "auth_message": "Password:"}
SUCCESS = {"type": "success"}


def steps(name):
    """The replies of one PAM run: each is sent after the previous request, a callable judges the password."""
    if name == "face":
        return [info("Look at the camera"), SUCCESS]
    if name == "look":
        return [info("Look at the camera"), ("sleep", 1.0), SUCCESS]
    if name == "nopass":
        return [SUCCESS]
    if name == "race":
        return [info("GAZE_MSG_LOOK_OR_PASSWORD"), SECRET, "password-or-confirmed"]
    if name == "noface":
        return [info("Look at the camera"), ("sleep", 2.0), info("Face not detected. Enter your password."), SECRET,
                "password"]
    return [SECRET, "password"]


def run(conn):
    queue = []
    worker_gone = False
    while True:
        request = recv(conn)
        if request is None:
            return
        kind = request["type"]
        if kind == "create_session":
            name = scenarios.pop(0) if scenarios else "plain"
            if name == "broken":
                queue = []
                send(conn, WORKER_GONE)
                continue
            if name == "deaf":
                send(conn, SECRET)
                conn.shutdown(socket.SHUT_RD)
                time.sleep(3600)
                return
            queue = steps(name)
        elif kind == "cancel_session":
            queue = []
            send(conn, WORKER_GONE if worker_gone else SUCCESS)
            worker_gone = False
            continue
        elif kind == "start_session":
            send(conn, SUCCESS)
            continue
        elif kind == "post_auth_message_response" and queue and isinstance(queue[0], str):
            accepted = {"right", "GAZE_CONFIRMED"} if queue.pop(0) == "password-or-confirmed" else {"right"}
            if request.get("response") in accepted:
                send(conn, SUCCESS)
            else:
                worker_gone = True
                send(conn, {"type": "error", "error_type": "auth_error", "description": "Authentication failed"})
            continue
        while queue and isinstance(queue[0], tuple):
            time.sleep(queue.pop(0)[1])
        send(conn, queue.pop(0) if queue else SUCCESS)


server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
server.bind(sock_path)
server.listen(1)
print("ready", flush=True)
while True:
    connection, _ = server.accept()
    run(connection)
    connection.close()
