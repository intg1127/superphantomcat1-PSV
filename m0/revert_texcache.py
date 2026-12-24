# -*- coding: utf-8 -*-
import io

p = r"m0\build_m0.py"
s = io.open(p, encoding="utf-8").read()
s2 = s.replace(', "-DHAVE_TEX_CACHE"', "")
print("changed:", s != s2)
io.open(p, "w", encoding="utf-8").write(s2)
