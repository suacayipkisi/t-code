#!/usr/bin/env python3
"""SHA256SUMS.sig: the Ed25519 signature (RFC 8032) t-code checks before it installs a release file.

    tools/sign_release.py --new-key KEY    make the release signing key (never on GitHub), print its public key
    tools/sign_release.py KEY TAG          sign the release TAG's SHA256SUMS, upload SHA256SUMS.sig (gh)
    tools/sign_release.py KEY --dir DIR    sign DIR/SHA256SUMS into DIR/SHA256SUMS.sig (nothing uploaded)
    tools/sign_release.py --check DIR      fail when DIR/SHA256SUMS.sig is not the release key's

KEY holds the key's 32-byte seed in base64; t-code's RELEASE_PUBLIC_KEY (src/update/install.h) the public
key. The release workflow publishes the packages and SHA256SUMS; the maintainer signs afterwards, so the
key never leaves their machine. Until SHA256SUMS.sig is there, t-code shows only the release page.
Plain Python plus gh, no packages.
"""
import base64
import hashlib
import os
import pathlib
import re
import secrets
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
HEADER = ROOT / "src" / "update" / "install.h"

P = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493
D = -121665 * pow(121666, P - 2, P) % P
SQRT_M1 = pow(2, (P - 1) // 4, P)


def _sha512_int(data):
    return int.from_bytes(hashlib.sha512(data).digest(), "little")


def _add(a, b):
    """Points in extended coordinates (X, Y, Z, T)."""
    e1 = (a[1] - a[0]) * (b[1] - b[0]) % P
    e2 = (a[1] + a[0]) * (b[1] + b[0]) % P
    e3 = 2 * a[3] * b[3] * D % P
    e4 = 2 * a[2] * b[2] % P
    e, f, g, h = e2 - e1, e4 - e3, e4 + e3, e2 + e1
    return (e * f % P, g * h % P, f * g % P, e * h % P)


def _multiply(s, point):
    result = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            result = _add(result, point)
        point = _add(point, point)
        s >>= 1
    return result


def _equal(a, b):
    return (a[0] * b[2] - b[0] * a[2]) % P == 0 and (a[1] * b[2] - b[1] * a[2]) % P == 0


def _recover_x(y, sign):
    if y >= P:
        return None
    x2 = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P:
        x = x * SQRT_M1 % P
    if (x * x - x2) % P:
        return None
    return P - x if (x & 1) != sign else x


_GY = 4 * pow(5, P - 2, P) % P
_GX = _recover_x(_GY, 0)
BASE = (_GX, _GY, 1, _GX * _GY % P)


def _compress(point):
    zinv = pow(point[2], P - 2, P)
    x, y = point[0] * zinv % P, point[1] * zinv % P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


def _decompress(data):
    if len(data) != 32:
        return None
    y = int.from_bytes(data, "little")
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    return None if x is None else (x, y, 1, x * y % P)


def _expand(seed):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed):
    a, _ = _expand(seed)
    return _compress(_multiply(a, BASE))


def sign(seed, message):
    a, prefix = _expand(seed)
    key = _compress(_multiply(a, BASE))
    r = _sha512_int(prefix + message) % L
    big_r = _compress(_multiply(r, BASE))
    h = _sha512_int(big_r + key + message) % L
    return big_r + ((r + h * a) % L).to_bytes(32, "little")


def verify(key, message, signature):
    if len(signature) != 64:
        return False
    a, r = _decompress(key), _decompress(signature[:32])
    s = int.from_bytes(signature[32:], "little")
    if a is None or r is None or s >= L:
        return False
    h = _sha512_int(signature[:32] + key + message) % L
    return _equal(_multiply(s, BASE), _add(r, _multiply(h, a)))


def _read_b64(path, size):
    data = base64.b64decode(pathlib.Path(path).read_text().strip(), validate=True)
    if len(data) != size:
        raise ValueError(f"{path}: {size} bytes expected, {len(data)} found")
    return data


def release_key():
    match = re.search(r'#define RELEASE_PUBLIC_KEY "([^"]*)"', HEADER.read_text())
    if not match:
        sys.exit(f"no RELEASE_PUBLIC_KEY in {HEADER}")
    data = base64.b64decode(match.group(1), validate=True)
    if len(data) != 32:
        sys.exit(f"RELEASE_PUBLIC_KEY in {HEADER} is not a 32-byte key")
    return data


def sign_dir(seed, folder):
    if public_key(seed) != release_key():
        sys.exit("the key is not the one of RELEASE_PUBLIC_KEY")
    sums = pathlib.Path(folder) / "SHA256SUMS"
    signature = sign(seed, sums.read_bytes())
    out = sums.with_name("SHA256SUMS.sig")
    out.write_text(base64.b64encode(signature).decode() + "\n")
    return out


def main(argv):
    if argv[:1] == ["--new-key"] and len(argv) == 2:
        path = pathlib.Path(argv[1])
        if path.exists():
            sys.exit(f"{path} is there already: not overwriting a signing key")
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        seed = secrets.token_bytes(32)
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as out:
            out.write(base64.b64encode(seed).decode() + "\n")
        print(base64.b64encode(public_key(seed)).decode())
    elif argv[:1] == ["--check"] and len(argv) == 2:
        folder = pathlib.Path(argv[1])
        if not verify(release_key(), (folder / "SHA256SUMS").read_bytes(), _read_b64(folder / "SHA256SUMS.sig", 64)):
            sys.exit("SHA256SUMS.sig does not match SHA256SUMS")
        print("SHA256SUMS.sig is good")
    elif len(argv) == 3 and argv[1] == "--dir":
        print(f"{sign_dir(_read_b64(argv[0], 32), argv[2])} written")
    elif len(argv) == 2 and not argv[0].startswith("-") and not argv[1].startswith("-"):
        seed, tag = _read_b64(argv[0], 32), argv[1]
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run(["gh", "release", "download", tag, "--pattern", "SHA256SUMS", "--dir", folder], check=True)
            out = sign_dir(seed, folder)
            subprocess.run(["gh", "release", "upload", tag, str(out), "--clobber"], check=True)
        print(f"SHA256SUMS.sig uploaded to {tag}")
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
