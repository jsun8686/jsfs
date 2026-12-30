import os
import sys

import jsfs

fsid = int(os.environ.get("JSFS_IT_FSID", "0"), 0)
store_url = os.environ.get("JSFS_IT_STORE", "")
jsfs.init(fsid=fsid, store_url=store_url)

payload = bytes((i * 37 + 11) & 0xFF for i in range(1024 * 256 + 977))
offset = 4096

buf = bytearray(payload)
jsfs.register_buffer(buf, jsfs.ADDR_HOST)
hole = bytearray(offset)
jsfs.register_buffer(hole, jsfs.ADDR_HOST)
readback = bytearray(len(payload))
jsfs.register_buffer(readback, jsfs.ADDR_HOST)

f = jsfs.open("/train.bin", jsfs.OPEN_READ | jsfs.OPEN_WRITE)

jsfs.prepare_write(f, offset, len(payload))
jsfs.submit(f, [(offset, buf, 0, len(payload), 1)], jsfs.ADDR_HOST)
jsfs.commit(f)

jsfs.submit(f, [(0, hole, 0, offset, 0)], jsfs.ADDR_HOST)
assert hole == bytes(offset), "hole not zero"

jsfs.submit(f, [(offset, readback, 0, len(payload), 0)], jsfs.ADDR_HOST)
assert readback == payload, "read mismatch"

jsfs.close(f)
jsfs.unregister_buffer(readback)
jsfs.unregister_buffer(hole)
jsfs.unregister_buffer(buf)
jsfs.uninit()
print("py_training ok")
sys.exit(0)
