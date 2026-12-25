#!/usr/bin/env python3
"""A cloud's settings service for test-cloud (tests/boot/cloud_test.py): one
request on standard input, its answer on standard output, as slirp's
guestfwd=...-cmd: runs a program for each connection.

    cloud_service.py amazon|google INSTANCE HOST KEYFILE LOG

It is as strict as the real ones are said to be: Amazon's (version 2) wants the
token that it gives for a PUT, Google's its header, and either answers 404 to
what an instance does not have. LOG gets a line for each request.
"""
import sys

TOKEN = "AQAEAFtoken-for-test-cloud=="


def pages(cloud, instance, host, key):
    if cloud == "amazon":
        return {
            "/latest/meta-data/instance-id": instance,
            "/latest/meta-data/local-hostname": host + ".ec2.internal",
            "/latest/meta-data/public-keys/": "0=cloud-test",
            "/latest/meta-data/public-keys/0/openssh-key": key + "\n",
        }
    v1 = "/computeMetadata/v1/"
    return {
        v1 + "instance/id": instance,
        v1 + "instance/hostname": "not-this-one.c.project.internal",
        v1 + "instance/attributes/user-data": f"#cloud-config\nhostname: {host}\n",
        v1 + "instance/attributes/ssh-keys":
            f"me:{key}\nguest:ssh-rsa AAAAgone google-ssh "
            '{"userName":"guest@example.com","expireOn":"2026-12-04T20:12:00+0000"}\n',
        v1 + "project/attributes/ssh-keys": f"all:{key}\n",
    }


def main():
    cloud, instance, host, keyfile, log = sys.argv[1:]
    request = b""
    while not request.endswith(b"\r\n\r\n"):
        c = sys.stdin.buffer.read(1)
        if not c:
            return
        request += c
    lines = request.decode("latin-1").split("\r\n")
    method, path, _ = lines[0].split(" ")
    headers = {n.strip().lower(): v.strip() for n, v in (h.split(":", 1) for h in lines[1:] if h)}
    status, body = "404 Not Found", "<html>404</html>"
    if cloud == "amazon" and method == "PUT" and path == "/latest/api/token":
        ok = headers.get("x-aws-ec2-metadata-token-ttl-seconds", "").isdigit()
        status, body = ("200 OK", TOKEN) if ok else ("400 Bad Request", "")
    elif cloud == "amazon" and headers.get("x-aws-ec2-metadata-token") != TOKEN:
        status, body = "401 Unauthorized", ""
    elif cloud == "google" and headers.get("metadata-flavor") != "Google":
        status, body = "403 Forbidden", ""
    else:
        found = pages(cloud, instance, host, open(keyfile).read().strip()).get(path)
        if method == "GET" and found is not None:
            status, body = "200 OK", found
    with open(log, "a") as f:
        f.write(f"{method} {path} {status}\n")
    flavor = "Metadata-Flavor: Google\r\n" if cloud == "google" else ""
    sys.stdout.write(f"HTTP/1.1 {status}\r\n{flavor}Content-Type: text/plain\r\nContent-Length: {len(body)}\r\n"
                     f"Connection: close\r\n\r\n{body}")


if __name__ == "__main__":
    main()
