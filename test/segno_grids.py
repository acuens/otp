"""Cross-check for the QR decoder against an independent encoder, segno.

    python -I test/segno_grids.py <folder holding the segno package> build/grids
    ./build.sh test build/grids/grid_*.txt

segno (pure Python, BSD licence) is not part of the build: download its
wheel from PyPI and unzip it anywhere. This writes, for each case N,
grid_N.txt (rows of 0/1, no quiet zone) and want_N.txt (the text, UTF-8);
test_qr renders each grid, decodes it and compares the result with the
want file next to it. Only the module matrix is used, so segno's image
writers (which need zlib) are replaced by an empty module.
"""
import os
import random
import sys
import types

sys.path.insert(0, sys.argv[1])
sys.modules["segno.writers"] = types.ModuleType("segno.writers")
import segno  # noqa: E402

out = sys.argv[2]
os.makedirs(out, exist_ok=True)
rnd = random.Random(7)

cases = [
    # links as sites and Google Authenticator make them
    ("otpauth://totp/GitHub:alice%40example.com?secret=JBSWY3DPEHPK3PXP&issuer=GitHub", {}),
    ("otpauth://totp/%E6%8B%9B%E5%95%86%E9%93%B6%E8%A1%8C:%E5%BC%A0%E4%B8%89?secret=JBSWY3DPEHPK3PXP", {"error": "h"}),
    ("otpauth://totp/阿里云:李四?secret=GEZDGNBVGY3TQOJQ&issuer=阿里云", {"encoding": "utf-8"}),
    ("otpauth://totp/招商银行:张三?secret=GEZDGNBVGY3TQOJQ", {"encoding": "utf-8", "eci": True}),
    ("otpauth-migration://offline?data="
     + "".join(rnd.choice("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789%") for _ in range(600)),
     {"error": "m"}),
    # numeric and alphanumeric segments, mixed modes
    ("0123456789" * 30, {}),
    ("HELLO WORLD $%*+-./: 12345", {"error": "q"}),
    ("ABC123abc" * 20, {}),
]
# every version and level
for v in range(1, 41):
    for err in "lmqh":
        n = rnd.randint(5, 40)
        text = "".join(rnd.choice("abcdefghijklmnopqrstuvwxyz0123456789:/?&=") for _ in range(n)) * (1 + v // 3)
        cases.append((text, {"version": v, "error": err, "mask": rnd.randint(0, 7), "boost_error": False}))

made = 0
for i, (text, kw) in enumerate(cases):
    try:
        q = segno.make_qr(text, **kw)
    except Exception:  # too long for that version
        continue
    with open(os.path.join(out, "grid_%d.txt" % i), "w") as f:
        for row in q.matrix:
            f.write("".join("1" if c else "0" for c in row) + "\n")
    with open(os.path.join(out, "want_%d.txt" % i), "wb") as f:
        f.write(text.encode("utf-8"))
    made += 1
print("wrote %d grids to %s" % (made, out))
