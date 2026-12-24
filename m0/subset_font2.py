import sys, os
sys.path.insert(0, r"D:\文档\deepseek-harness\default-workspace\psv\02_移植项目\SuperCat\旧移植\m0\pylib")
from fontTools import subset
chars=set(chr(c) for c in range(0x20,0x7f))
for hi in range(0xB0,0xD8):
    for lo in range(0xA1,0xFF):
        try: chars.add(bytes((hi,lo)).decode("gb2312"))
        except Exception: pass
for ch in "，。！？：；、“”‘’（）《》—…·￥％":
    chars.add(ch)
text="".join(sorted(chars))
d=r"dist\ux0_data\supercat\assets\res"
out=os.path.join(d,"sub.ttf")
subset.main([r"C:\Windows\Fonts\simhei.ttf","--text="+text,"--layout-features=*","--output-file="+out])
print("subset size", os.path.getsize(out))
data=open(out,"rb").read()
for f in ("pxll.ttf","pxllx.ttf","Clear Sans Medium.ttf","Novecento wide.ttf","Gotham.ttf","Lot.ttf"):
    open(os.path.join(d,f),"wb").write(data)
    e=os.path.join(r"E:\data\supercat\assets\res",f)
    if os.path.exists(os.path.dirname(e)): open(e,"wb").write(data)
print("done")
