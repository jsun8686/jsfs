import os
import sys

import jsfs

fsid = int(os.environ.get("JSFS_IT_FSID", "0"), 0)
rank = int(os.environ.get("JSFS_RANK", "1"), 0)
store_url = os.environ.get("JSFS_IT_STORE", "")
jsfs.init(fsid=fsid, rank=rank, store_url=store_url)

payload = bytes((i * 37 + 11) & 0xFF for i in range(1024 * 256 + 977))
offset = 4096

f = jsfs.open("/train.bin", "rw")
f.write(offset, payload)
f.close()

f = jsfs.open("/train.bin", "r")
head = f.read(0, offset)
assert head == bytes(offset), "hole not zero"
data = f.read(offset, len(payload))
assert data == payload, "read mismatch"
f.close()

f = jsfs.open("/train.bin", "rw")
g = jsfs.open("/train.bin", "rw")
lock = f.lock("ex", 5000)
try:
    g.lock("ex", 5000)
    raise AssertionError("second lock must fail")
except RuntimeError:
    pass
lock.release()
lock2 = g.lock("ex", 5000)
lock2.release()
f.close()
g.close()

jsfs.uninit()
print("py_training ok")
sys.exit(0)
