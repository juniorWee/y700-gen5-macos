# Reads the packets in a .rd of the rig. usage: python3 -I pm4look.py FILE...
import collections, struct, sys
CONTEXT_BUNCH, DRAW_INDX_OFFSET, DRAW_AUTO, EXEC_CS, SET_DRAW_STATE = (0x5c, 0x5d), 0x38, 0x24, 0x33, 0x43
f = lambda v: struct.unpack('<f', struct.pack('<I', v))[0]
for path in sys.argv[1:]:
    data, at, buffers = open(path, 'rb').read(), 0, []
    while at + 8 <= len(data):
        kind, size = struct.unpack_from('<II', data, at)
        if kind == 0xffffffff: at += 8; continue
        body = data[at + 8:at + 8 + size]; at += 8 + size
        if kind == 12: buffers.append(body)     # RD_BUFFER_CONTENTS
    regs, ops, draws, live = collections.defaultdict(list), collections.Counter(), [], collections.Counter()
    now = lambda: tuple((regs.get(r) or [None])[-1] for r in (0x8200, 0x82d3, 0x82d4, 0x82d5))
    for body in buffers:
        w = struct.unpack(f'<{len(body) // 4}I', body[:len(body) // 4 * 4]); i = 0
        while i < len(w):
            h = w[i]
            if h >> 28 == 4:
                n = h & 0x7f; reg = h >> 8 & 0x3ffff
                for k in range(n): regs[reg + k].append(w[i + 1 + k] if i + 1 + k < len(w) else 0)
                i += n + 1
            elif h >> 28 == 7:
                n = h & 0x7fff; op = h >> 16 & 0x7f; ops[op] += 1; p = w[i + 1:i + 1 + n]
                if op in CONTEXT_BUNCH:
                    for k in range(0 if op == 0x5c else 1, len(p) - 1, 2): regs[p[k] & 0x3ffff].append(p[k + 1])
                if op == DRAW_INDX_OFFSET: draws.append((p[0] & 0x3f, p[0] >> 6 & 3, p[1], p[2])); live[now()] += 1
                i += n + 1
            else: i += 1
    print(path.split('/')[-1], 'ops', dict((hex(k), v) for k, v in ops.items()))
    print('  draws (primitive, source, instances, indices):', collections.Counter(draws).most_common(4))
    for v, n in live.items(): print(f'  in force at {n} draws: CL_CNTL', hex(v[0] or 0), 'YSCALE', f(v[1] or 0), 'ZOFFSET', f(v[2] or 0), 'ZSCALE', f(v[3] or 0))
    for name, reg, form in (('CL_CNTL', 0x8200, hex), ('VP_XSCALE', 0x82d1, f), ('VP_YOFFSET', 0x82d2, f), ('VP_YSCALE', 0x82d3, f), ('VP_ZOFFSET', 0x82d4, f), ('VP_ZSCALE', 0x82d5, f)):
        if regs.get(reg): print(f'  {name}:', sorted(set(map(str, map(form, regs[reg])))))
