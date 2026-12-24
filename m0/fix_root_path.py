import re, os
for f in ("m0/build_m0.py", "m0/build_link.py"):
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), os.path.basename(f))
    d = open(p, "rb").read()
    d2 = re.sub(rb'ROOT = r"G:[^\r\n]*"', b'ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))', d)
    if d2 != d:
        open(p, "wb").write(d2)
        print("patched", f)
    else:
        print("no change", f)
