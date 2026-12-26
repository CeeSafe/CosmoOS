#!/usr/bin/env python3
"""efisign.py - Sign the UEFI loader for Secure Boot, and check the signature.

  efisign.py keygen --out-key K.pem --out-cert K.cer [--name TEXT]
  efisign.py sign   --key K.pem --cert K.cer --in A.EFI --out B.EFI
  efisign.py verify --cert K.cer --in B.EFI

Firmware with Secure Boot on starts a program only when its Authenticode
signature was made with a key whose certificate is in the machine's `db`
(docs/boot/design.md, "Secure Boot"). That is RSA-2048 with SHA-256 and
PKCS #7, which the Ed25519 key of the modules and the manifest cannot be, so
the loader has a key pair of its own.

The key file is a PEM private key, as `openssl genrsa` or `openssl genpkey`
write it, not encrypted; the certificate is DER, which is the form firmware
menus read from a disk. The signature is a function of the file and the key,
so a signed loader is as reproducible as one without.

Everything is here in Python's standard library, as in modsign.py: the build
needs neither sbsign nor openssl. What it writes is checked against firmware
by `make test-secureboot`.
"""

import argparse
import base64
import hashlib
import os
import secrets
import struct
import sys


class Bad(Exception):
    pass


# --- DER, the part that is needed ---

def tlv(tag, body):
    n = len(body)
    if n < 0x80:
        return bytes([tag, n]) + body
    size = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([tag, 0x80 | len(size)]) + size + body


def seq(*items):
    return tlv(0x30, b"".join(items))


def set_of(*items):
    return tlv(0x31, b"".join(sorted(items)))


def integer(n):
    return tlv(0x02, n.to_bytes(n.bit_length() // 8 + 1, "big"))


def oid(text):
    parts = [int(p) for p in text.split(".")]
    out = bytearray([parts[0] * 40 + parts[1]])
    for p in parts[2:]:
        group = [p & 0x7F]
        while p > 0x7F:
            p >>= 7
            group.append(0x80 | (p & 0x7F))
        out += bytes(reversed(group))
    return tlv(0x06, bytes(out))


NULL = b"\x05\x00"


def read_tlv(data, at=0, tag=None):
    """The value at `at`: (tag, body's start, end). Everything inside `data` or Bad."""
    if at + 2 > len(data):
        raise Bad("DER ends early")
    t, n, body = data[at], data[at + 1], at + 2
    if n & 0x80:
        k = n & 0x7F
        if not 1 <= k <= 4 or body + k > len(data):
            raise Bad("DER length")
        n = int.from_bytes(data[body:body + k], "big")
        body += k
    if body + n > len(data):
        raise Bad("DER value runs past the end")
    if tag is not None and t != tag:
        raise Bad(f"DER tag 0x{t:02x}, wanted 0x{tag:02x}")
    return t, body, body + n


def children(data, tag=0x30):
    """The values inside the one that `data` is, each whole."""
    _, at, end = read_tlv(data, 0, tag)
    out = []
    while at < end:
        _, _, e = read_tlv(data[:end], at)
        out.append(data[at:e])
        at = e
    return out


def body(data, tag=None):
    _, a, b = read_tlv(data, 0, tag)
    return data[a:b]


def number(data):
    return int.from_bytes(body(data, 0x02), "big")


# --- RSA ---

OID_RSA = "1.2.840.113549.1.1.1"
OID_SHA256_RSA = "1.2.840.113549.1.1.11"
OID_SHA256 = "2.16.840.1.101.3.4.2.1"
SHA256_ALG = seq(oid(OID_SHA256), NULL)


def probable_prime(n, rounds=40):
    for q in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47):
        if n % q == 0:
            return n == q
    d, s = n - 1, 0
    while d % 2 == 0:
        d //= 2
        s += 1
    for _ in range(rounds):
        x = pow(secrets.randbelow(n - 3) + 2, d, n)
        if x in (1, n - 1):
            continue
        for _ in range(s - 1):
            x = x * x % n
            if x == n - 1:
                break
        else:
            return False
    return True


def prime(bits, e):
    while True:
        # The two top bits set: the product of two of these has all of its bits.
        n = secrets.randbits(bits) | (3 << (bits - 2)) | 1
        if n % e != 1 and probable_prime(n):
            return n


def rsa_new(bits=2048, e=65537):
    p = prime(bits // 2, e)
    q = prime(bits // 2, e)
    while abs(p - q).bit_length() < bits // 2 - 100:
        q = prime(bits // 2, e)
    return p * q, e, pow(e, -1, (p - 1) * (q - 1)), p, q


def key_pem(key):
    n, e, d, p, q = key
    der = seq(integer(0), integer(n), integer(e), integer(d), integer(p), integer(q), integer(d % (p - 1)),
              integer(d % (q - 1)), integer(pow(q, -1, p)))
    text = base64.b64encode(der).decode()
    lines = [text[i:i + 64] for i in range(0, len(text), 64)]
    return "-----BEGIN RSA PRIVATE KEY-----\n" + "\n".join(lines) + "\n-----END RSA PRIVATE KEY-----\n"


def key_read(path):
    """(n, d) of a PEM private key, PKCS #1 or #8."""
    with open(path, encoding="ascii", errors="replace") as f:
        lines = f.read().split("\n")
    begin = next((i for i, s in enumerate(lines) if s.startswith("-----BEGIN ")), None)
    if begin is None:
        raise Bad(f"{path}: no PEM key")
    if "ENCRYPTED" in "".join(lines[begin:begin + 2]):
        raise Bad(f"{path}: the key is encrypted; this tool asks for no passphrase")
    kind = lines[begin].strip("- ")
    end = next((i for i in range(begin, len(lines)) if lines[i].startswith("-----END ")), None)
    if end is None or kind not in ("BEGIN RSA PRIVATE KEY", "BEGIN PRIVATE KEY"):
        raise Bad(f"{path}: not an RSA private key")
    der = base64.b64decode("".join(lines[begin + 1:end]))
    if kind == "BEGIN PRIVATE KEY":
        parts = children(der)
        if children(parts[1])[0] != oid(OID_RSA):
            raise Bad(f"{path}: not an RSA key; firmware takes no other")
        der = body(parts[2], 0x04)
    parts = children(der)
    n, d = number(parts[1]), number(parts[3])
    if n.bit_length() < 2048:
        raise Bad(f"{path}: RSA-{n.bit_length()}; at least 2048 bits")
    return n, d


def pkcs1(digest, size):
    info = seq(SHA256_ALG, tlv(0x04, digest))
    return b"\x00\x01" + b"\xff" * (size - len(info) - 3) + b"\x00" + info


def rsa_sign(n, d, message):
    size = (n.bit_length() + 7) // 8
    m = int.from_bytes(pkcs1(hashlib.sha256(message).digest(), size), "big")
    return pow(m, d, n).to_bytes(size, "big")


def rsa_check(n, e, message, signature):
    size = (n.bit_length() + 7) // 8
    return len(signature) == size and \
        pow(int.from_bytes(signature, "big"), e, n).to_bytes(size, "big") == pkcs1(hashlib.sha256(message).digest(), size)


# --- X.509 ---

def certificate(key, name):
    """A self-signed certificate. Its dates are fixed, and wide: firmware looks at neither."""
    n, e, d = key[:3]
    common = seq(set_of(seq(oid("2.5.4.3"), tlv(0x0C, name.encode()))))
    public = seq(seq(oid(OID_RSA), NULL), tlv(0x03, b"\x00" + seq(integer(n), integer(e))))
    serial = int.from_bytes(hashlib.sha256(public).digest()[:16], "big") >> 1
    usage = [
        seq(oid("2.5.29.19"), tlv(0x01, b"\xff"), tlv(0x04, seq())),                                 # not a CA
        seq(oid("2.5.29.15"), tlv(0x01, b"\xff"), tlv(0x04, tlv(0x03, b"\x07\x80"))),                # signs
        seq(oid("2.5.29.37"), tlv(0x04, seq(oid("1.3.6.1.5.5.7.3.3")))),                              # code
    ]
    alg = seq(oid(OID_SHA256_RSA), NULL)
    to_sign = seq(tlv(0xA0, integer(2)), integer(serial), alg, common,
                  seq(tlv(0x17, b"200101000000Z"), tlv(0x18, b"20991231235959Z")), common, public,
                  tlv(0xA3, seq(*usage)))
    return seq(to_sign, alg, tlv(0x03, b"\x00" + rsa_sign(n, d, to_sign)))


def cert_read(path):
    """(the DER, issuer, serial number, n, e)"""
    with open(path, "rb") as f:
        der = f.read()
    return (der,) + cert_fields(der, path)


def cert_fields(der, path):
    _, _, end = read_tlv(der, 0, 0x30)
    if end != len(der):
        raise Bad(f"{path}: not one DER certificate (PEM? `openssl x509 -in FILE -outform der`)")
    parts = children(children(der)[0])
    if parts[0][0] == 0xA0:
        parts = parts[1:]
    serial, issuer, public = parts[0], parts[2], parts[5]
    alg, bits = children(public)
    if children(alg)[0] != oid(OID_RSA):
        raise Bad(f"{path}: not an RSA certificate")
    n, e = (number(x) for x in children(body(bits, 0x03)[1:]))
    return issuer, serial, n, e


# --- The PE file ---

def pe_layout(data):
    """Where the checksum and the certificate directory are, and the end of what the sections and headers fill."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise Bad("not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe + 24 + 152 > len(data) or data[pe:pe + 4] != b"PE\0\0":
        raise Bad("not a PE file")
    sections, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20B:
        raise Bad("not a 64-bit PE file")
    if struct.unpack_from("<I", data, opt + 108)[0] < 5:
        raise Bad("no room for a certificate in the header")
    spans = []
    for i in range(sections):
        size, at = struct.unpack_from("<II", data, opt + optional + 40 * i + 16)
        if size:
            spans.append((at, at + size))
    # The firmware hashes the headers, then each section in the file's order. A file whose sections leave a gap has
    # bytes nobody signs, so there may be none.
    at = struct.unpack_from("<I", data, opt + 60)[0]
    for a, b in sorted(spans):
        if a != at or b > len(data):
            raise Bad("the sections do not fill the file without gaps")
        at = b
    return opt + 64, opt + 144, at


def pe_digest(data, checksum, directory, end):
    h = hashlib.sha256()
    h.update(data[:checksum])
    h.update(data[checksum + 4:directory])
    h.update(data[directory + 8:end])
    return h.digest()


OID_SPC_INDIRECT = "1.3.6.1.4.1.311.2.1.4"
OID_SPC_IMAGE = "1.3.6.1.4.1.311.2.1.15"


def indirect_data(digest):
    image = seq(tlv(0x03, b"\x00"), tlv(0xA0, tlv(0xA2, tlv(0x80, b""))))
    return seq(seq(oid(OID_SPC_IMAGE), image), seq(SHA256_ALG, tlv(0x04, digest)))


def signed_data(digest, n, d, cert, issuer, serial):
    content = indirect_data(digest)
    attributes = [
        seq(oid("1.2.840.113549.1.9.3"), set_of(oid(OID_SPC_INDIRECT))),
        seq(oid("1.2.840.113549.1.9.4"), set_of(tlv(0x04, hashlib.sha256(body(content)).digest()))),
    ]
    attributes = set_of(*attributes)
    signer = seq(integer(1), seq(issuer, serial), SHA256_ALG, b"\xa0" + attributes[1:], seq(oid(OID_RSA), NULL),
                 tlv(0x04, rsa_sign(n, d, attributes)))
    data = seq(integer(1), set_of(SHA256_ALG), seq(oid(OID_SPC_INDIRECT), tlv(0xA0, content)), tlv(0xA0, cert),
               set_of(signer))
    return seq(oid("1.2.840.113549.1.7.2"), tlv(0xA0, data))


def unsigned(data):
    """The file without a signature it may have, its end on 8 bytes, as the firmware pads it."""
    checksum, directory, end = pe_layout(data)
    at, size = struct.unpack_from("<II", data, directory)
    if at:
        if at < end or at + size != len(data):
            raise Bad("the certificate table is not at the end of the file")
        data = data[:at]
    data = bytearray(data)
    data += bytes(-len(data) % 8)
    struct.pack_into("<I", data, checksum, 0)
    struct.pack_into("<II", data, directory, 0, 0)
    return data, checksum, directory


def sign(data, n, d, cert, issuer, serial):
    data, checksum, directory = unsigned(data)
    blob = signed_data(pe_digest(bytes(data), checksum, directory, len(data)), n, d, cert, issuer, serial)
    size = 8 + len(blob)
    table = struct.pack("<IHH", size, 0x0200, 0x0002) + blob + bytes(-size % 8)
    struct.pack_into("<II", data, directory, len(data), len(table))
    return bytes(data) + table


def verify(data, cert):
    """That `data` carries a signature by `cert`'s key over what it now is. Raises Bad with the reason."""
    issuer, serial, n, e = cert_fields(cert, "certificate")
    checksum, directory, end = pe_layout(data)
    at, size = struct.unpack_from("<II", data, directory)
    if at == 0:
        raise Bad("no signature")
    if at < end or at % 8 or size < 8 or at + size != len(data):
        raise Bad("the certificate table is not at the end of the file")
    length, revision, kind = struct.unpack_from("<IHH", data, at)
    if revision != 0x0200 or kind != 0x0002 or not 8 < length <= size:
        raise Bad("not a PKCS #7 signature")
    whole = children(data[at + 8:at + length])
    parts = children(body(whole[1], 0xA0))
    content = body(children(parts[2])[1], 0xA0)
    signer = children(children(parts[-1], 0x31)[0])
    if children(signer[1]) != [issuer, serial]:
        raise Bad("signed by another key")
    attributes = b"\x31" + signer[3][1:]
    if not rsa_check(n, e, attributes, body(signer[5], 0x04)):
        raise Bad("the signature is not this key's")
    want = seq(oid("1.2.840.113549.1.9.4"), set_of(tlv(0x04, hashlib.sha256(body(content)).digest())))
    if want not in children(attributes, 0x31):
        raise Bad("the signature is over something else")
    if content != indirect_data(pe_digest(data, checksum, directory, at)):
        raise Bad("the file was changed after it was signed")


# --- Commands ---

def write(path, data, mode=0o644):
    tmp = f"{path}.tmp.{os.getpid()}"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, mode)
    with os.fdopen(fd, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("keygen")
    p.add_argument("--out-key", required=True)
    p.add_argument("--out-cert", required=True)
    p.add_argument("--name", default="CosmoOS Secure Boot, a developer's key")
    p = sub.add_parser("sign")
    p.add_argument("--key", required=True)
    p.add_argument("--cert", required=True)
    p.add_argument("--in", dest="src", required=True)
    p.add_argument("--out", required=True)
    p = sub.add_parser("verify")
    p.add_argument("--cert", required=True)
    p.add_argument("--in", dest="src", required=True)
    a = ap.parse_args()
    try:
        if a.cmd == "keygen":
            key = rsa_new()
            write(a.out_key, key_pem(key).encode(), 0o600)
            write(a.out_cert, certificate(key, a.name))
            return 0
        with open(a.src, "rb") as f:
            data = f.read()
        if a.cmd == "verify":
            with open(a.cert, "rb") as f:
                verify(data, f.read())
            print(f"{a.src}: signed by the key of {a.cert}")
            return 0
        n, d = key_read(a.key)
        cert, issuer, serial, cn, _ = cert_read(a.cert)
        if cn != n:
            raise Bad(f"{a.cert} is not the certificate of {a.key}")
        out = sign(data, n, d, cert, issuer, serial)
        verify(out, cert)
        write(a.out, out)
        return 0
    except (Bad, OSError, ValueError, IndexError, struct.error) as e:
        print(f"efisign: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
