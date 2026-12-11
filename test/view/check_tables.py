# Every one of the 162 AC symbols appears exactly once in each Huffman table
# of src/net/jpegenc.c (a missing one would make some blocks uncodable).
import re
src = open("src/net/jpegenc.c").read()
for name in ("ac_lum_v", "ac_chr_v"):
    body = src[src.index(name + "[162] = {"):]
    body = body[body.index("{") + 1: body.index("}")]
    vals = [int(v, 16) for v in re.findall(r"0x[0-9a-f]+", body)]
    want = {0x00, 0xF0} | {(r << 4) | s for r in range(16) for s in range(1, 11)}
    assert len(vals) == 162 and set(vals) == want, (name, len(vals), want - set(vals))
for name in ("ac_lum_n", "ac_chr_n"):
    body = src[src.index(name + "[16] = {"):]
    body = body[body.index("{") + 1: body.index("}")]
    assert sum(int(v, 0) for v in re.findall(r"0x[0-9a-f]+|\d+", body)) == 162, name
print("check_tables.py: AC symbol sets complete")
