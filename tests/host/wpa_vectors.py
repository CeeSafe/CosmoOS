#!/usr/bin/env python3
"""wpa_vectors.py - writes tests/host/wpa_vectors.h: a WPA2 handshake and CCMP frames as an access point and a station
make them, computed with Python's hashlib and hmac and with the `cryptography` package's AES (OpenSSL's), none of it
this tree's code. test_wpa.c holds wpa.cee to them, and test_wlansta.c the station (wlansta.cee). Run it by hand when a vector is added; the header is committed, so
no build needs the package.

    python3 tests/host/wpa_vectors.py > tests/host/wpa_vectors.h
"""
import hashlib
import hmac
import struct

from cryptography.hazmat.primitives.ciphers.aead import AESCCM
from cryptography.hazmat.primitives.keywrap import aes_key_wrap


def prf(key, label, data, n):
    out = b""
    i = 0
    while len(out) < n:
        out += hmac.new(key, label + b"\0" + data + bytes([i]), hashlib.sha1).digest()
        i += 1
    return out[:n]


def eapol_key(version, info, key_len, replay, nonce, rsc, data, kck=None):
    body = bytes([2]) + struct.pack(">HHQ", info, key_len, replay) + nonce + bytes(16) + rsc + bytes(8) + bytes(16)
    body += struct.pack(">H", len(data)) + data
    frame = bytes([version, 3]) + struct.pack(">H", len(body)) + body
    if kck is not None:
        mic = hmac.new(kck, frame, hashlib.sha1).digest()[:16]
        frame = frame[:81] + mic + frame[97:]
    return frame


def pad(kde):
    """12.7.2: key data that is wrapped is padded with 0xdd and zeros to a multiple of eight, sixteen at least."""
    if len(kde) % 8 != 0 or len(kde) < 16:
        kde += b"\xdd"
        while len(kde) % 8 != 0 or len(kde) < 16:
            kde += b"\0"
    return kde


def ccmp(tk, header, pn, key_id, body):
    """12.5.3: the frame after its header: CCMP's eight bytes, the encrypted body, the check."""
    fc0, fc1 = header[0], header[1]
    qos = bool(fc0 & 0x80)
    four = (fc1 & 3) == 3
    aad = bytes([fc0 & 0x8F, (fc1 & (0x47 if qos else 0xC7)) | 0x40]) + header[4:22] + bytes([header[22] & 0x0F, 0])
    if four:
        aad += header[24:30]
    tid = 0
    if qos:
        tid = header[-2] & 0x0F
        aad += bytes([tid, 0])
    pn_bytes = pn.to_bytes(6, "big")
    nonce = bytes([tid]) + header[10:16] + pn_bytes
    head = bytes([pn_bytes[5], pn_bytes[4], 0, 0x20 | (key_id << 6), pn_bytes[3], pn_bytes[2], pn_bytes[1], pn_bytes[0]])
    return head + AESCCM(tk, tag_length=8).encrypt(nonce, body, aad)


def c_hex(name, value):
    print(f'static const char {name}[] = "{value.hex()}";')


def main():
    print("/* wpa_vectors.h - written by tests/host/wpa_vectors.py, which says how; do not edit. */")
    print()
    ssid = b"CosmoNet"
    pmk = hashlib.pbkdf2_hmac("sha1", b"correct horse battery", ssid, 4096, 32)
    aa = bytes.fromhex("001d7eaabbcc")
    spa = bytes.fromhex("3ca9f4123456")
    anonce = hashlib.sha256(b"the access point's number").digest()
    snonce = hashlib.sha256(b"the station's number").digest()
    rsn = bytes.fromhex("30140100000fac040100000fac040100000fac020000")
    gtk = hashlib.sha256(b"the group's key").digest()[:16]
    gtk2 = hashlib.sha256(b"the group's next key").digest()[:16]
    data = min(aa, spa) + max(aa, spa) + min(anonce, snonce) + max(anonce, snonce)
    ptk = prf(pmk, b"Pairwise key expansion", data, 48)
    kck, kek, tk = ptk[:16], ptk[16:32], ptk[32:]
    rsc = bytes.fromhex("0a00000000000000")
    pmkid = hmac.new(pmk, b"PMK Name" + aa + spa, hashlib.sha1).digest()[:16]
    msg1 = eapol_key(2, 0x008A, 16, 1, anonce, bytes(8), bytes.fromhex("dd14000fac04") + pmkid)
    msg2 = eapol_key(1, 0x010A, 0, 1, snonce, bytes(8), rsn, kck)
    kde3 = rsn + bytes.fromhex("dd16000fac010100") + gtk
    msg3 = eapol_key(2, 0x13CA, 16, 2, anonce, rsc, aes_key_wrap(kek, pad(kde3)), kck)
    msg4 = eapol_key(1, 0x030A, 0, 2, bytes(32), bytes(8), b"", kck)
    group1 = eapol_key(2, 0x1382, 16, 3, bytes(32), rsc, aes_key_wrap(kek, pad(bytes.fromhex("dd16000fac010200") + gtk2)), kck)
    group2 = eapol_key(1, 0x0302, 0, 3, bytes(32), bytes(8), b"", kck)
    for name, value in (
        ("V_PMK", pmk), ("V_AA", aa), ("V_SPA", spa), ("V_ANONCE", anonce), ("V_SNONCE", snonce), ("V_RSN", rsn),
        ("V_GTK", gtk), ("V_GTK2", gtk2), ("V_KCK", kck), ("V_KEK", kek), ("V_TK", tk), ("V_MSG1", msg1),
        ("V_MSG2", msg2), ("V_MSG3", msg3), ("V_MSG4", msg4), ("V_GROUP1", group1), ("V_GROUP2", group2),
        ("V_KDE3", pad(kde3)),
    ):
        c_hex(name, value)
    print()
    # Data frames under the pairwise key: plain, QoS (traffic class 5), with four addresses, and both; flags that a
    # retransmission sets (retry, power management, more data) are set, since the check must not cover them.
    body = bytes(range(1, 71))
    plain = bytes.fromhex("0841") + bytes.fromhex("2c00") + aa + spa + bytes.fromhex("ffffffffffff") + bytes.fromhex("5012")
    retried = bytes([plain[0], plain[1] | 0x38]) + plain[2:22] + bytes.fromhex("f0ab")  # another sequence number, the same fragment
    qos = bytes.fromhex("8842") + bytes.fromhex("2c00") + spa + aa + bytes.fromhex("0200deadbeef") + bytes.fromhex("6034") + bytes.fromhex("d500")
    four = bytes.fromhex("0843") + bytes.fromhex("0000") + aa + spa + bytes.fromhex("0200deadbeef") + bytes.fromhex("0000") + bytes.fromhex("0200c0ffee01")
    both = bytes.fromhex("8843") + bytes.fromhex("0000") + aa + spa + bytes.fromhex("0200deadbeef") + bytes.fromhex("0000") + bytes.fromhex("0200c0ffee01") + bytes.fromhex("0300")
    c_hex("V_BODY", body)
    for name, header, pn, key_id in (
        ("PLAIN", plain, 1, 0), ("RETRIED", retried, 1, 0), ("QOS", qos, 0x0000A1B2C3D4, 0), ("FOUR", four, 0xFFFFFFFFFFFE, 0),
        ("BOTH", both, 0x010203040506, 2),
    ):
        c_hex(f"V_{name}_HEADER", header)
        c_hex(f"V_{name}_SEALED", ccmp(tk, header, pn, key_id, body))
    c_hex("V_EMPTY_SEALED", ccmp(tk, plain, 2, 0, b""))
    print()
    # A station's life after that handshake, frame by frame as test_wlansta.c plays it: whole frames, each with the
    # packet number its sender has reached. `up` is the station's, to the access point; `down` the access point's.
    snap = bytes.fromhex("aaaa03000000")
    far = bytes.fromhex("0200deadbeef")
    everyone = bytes.fromhex("ffffffffffff")

    def up(dst, pn, body):
        header = bytes.fromhex("0841") + bytes(2) + aa + spa + dst + bytes(2)
        return header + ccmp(tk, header, pn, 0, body)

    def down(key, key_id, dst, src, pn, body, tid=None):
        header = bytes([0x08 if tid is None else 0x88, 0x42]) + bytes(2) + dst + aa + src + bytes.fromhex("1000")
        if tid is not None:
            header += bytes([tid, 0])
        return header + ccmp(key, header, pn, key_id, body)

    payload_up = bytes(range(100, 160))
    payload_down = bytes(range(200, 250))
    ip = bytes.fromhex("0800")
    msg3b = eapol_key(2, 0x13CA, 16, 4, anonce, rsc, aes_key_wrap(kek, pad(kde3)), kck)
    msg4b = eapol_key(1, 0x030A, 0, 4, bytes(32), bytes(8), b"", kck)
    eapol = bytes.fromhex("888e")
    for name, value in (
        ("S_FAR", far), ("S_PAYLOAD_UP", payload_up), ("S_PAYLOAD_DOWN", payload_down),
        ("S_UP1", up(far, 1, snap + ip + payload_up)),
        ("S_DOWN1", down(tk, 0, spa, far, 1, snap + ip + payload_down)),
        ("S_DOWN_QOS", down(tk, 0, spa, far, 2, snap + ip + payload_down, tid=3)),
        ("S_GROUP_OK", down(gtk, 1, everyone, far, 11, snap + ip + payload_down)),
        ("S_GROUP_OLD", down(gtk, 1, everyone, far, 10, snap + ip + payload_down)),
        ("S_GROUP_ECHO", down(gtk, 1, everyone, spa, 12, snap + ip + payload_down)),
        ("S_REKEY_IN", down(tk, 0, spa, aa, 3, snap + eapol + group1)),
        ("S_REKEY_OUT", up(aa, 2, snap + eapol + group2)),
        ("S_GROUP2_OK", down(gtk2, 2, everyone, far, 11, snap + ip + payload_down)),
        ("S_MSG3_AGAIN", down(tk, 0, spa, aa, 4, snap + eapol + msg3b)),
        ("S_MSG4_AGAIN", up(aa, 3, snap + eapol + msg4b)),
        ("S_UP2", up(far, 4, snap + ip + payload_up)),
    ):
        c_hex(name, value)


main()
