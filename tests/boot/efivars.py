"""efivars.py - A UEFI variable store with Secure Boot's keys in it.

`enroll(template, out, certificate)` writes a copy of an empty edk2 variable
store (OVMF_VARS*.fd, AAVMF_VARS.fd) in which `certificate` (DER) is the
platform key, the key-exchange key and the one entry of `db`: what a person
does in a machine's firmware menu, done to the flash image of a virtual one.
With it the firmware starts nothing that another key signed.

The layout is edk2's: a firmware volume header, a VARIABLE_STORE_HEADER with
the authenticated variables' GUID, then AUTHENTICATED_VARIABLE_HEADERs on 4
bytes, each followed by its name (UTF-16) and, right after that, its data
(MdeModulePkg/Include/Guid/VariableFormat.h).
"""

import struct
import uuid


def guid(text):
    return uuid.UUID(text).bytes_le


AUTHENTICATED_STORE = guid("aaf32c78-947b-439a-a180-2e144ec37792")
GLOBAL = guid("8be4df61-93ca-11d2-aa0d-00e098032b8c")
IMAGE_SECURITY = guid("d719b2cb-3d3a-4596-a3bc-dad00e67656f")
X509 = guid("a5c059a1-94e4-4aa7-87b5-ab155c2bf072")
OWNER = guid("6f3d9a42-1c0b-4d5e-9a77-434f534d4f53")   # any; it says who enrolled the key
# non-volatile, boot services, runtime, time-based authenticated writes
ATTRIBUTES = 0x01 | 0x02 | 0x04 | 0x20
ADDED = 0x3F


def signature_list(cert):
    entry = OWNER + cert
    return X509 + struct.pack("<III", 28 + len(entry), 0, len(entry)) + entry


def variable(name, vendor, data, attributes=ATTRIBUTES):
    text = name.encode("utf-16-le") + b"\0\0"
    out = struct.pack("<HBBIQ16sIII16s", 0x55AA, ADDED, 0, attributes, 0, bytes(16), 0, len(text), len(data), vendor)
    out += text + data
    return out + b"\xff" * (-len(out) % 4)


def add(template, out, data):
    """The store `template` with `data`, variables one after the other, behind those it has."""
    with open(template, "rb") as f:
        flash = bytearray(f.read())
    if flash[40:44] != b"_FVH":
        raise ValueError(f"{template}: no firmware volume")
    store = struct.unpack_from("<H", flash, 48)[0]
    size = struct.unpack_from("<I", flash, store + 16)[0]
    if flash[store:store + 16] != AUTHENTICATED_STORE:
        raise ValueError(f"{template}: not a store of authenticated variables")
    at = store + 28
    while flash[at:at + 2] == b"\xaa\x55":
        name, size_of_it = struct.unpack_from("<II", flash, at + 36)
        at = at + 60 + name + size_of_it + 3 & ~3
    if flash[at:at + 2] != b"\xff\xff":
        raise ValueError(f"{template}: the store does not end where its last variable does")
    if at + len(data) > store + size:
        raise ValueError(f"{template}: the store is too small")
    flash[at:at + len(data)] = data
    with open(out, "wb") as f:
        f.write(flash)


def enroll(template, out, cert):
    add(template, out, b"".join(variable(name, vendor, signature_list(cert))
                                for name, vendor in (("db", IMAGE_SECURITY), ("KEK", GLOBAL), ("PK", GLOBAL))))
