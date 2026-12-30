# SPDX-License-Identifier: MIT
"""A minimal typed-pointer LLVM bitstream for comparing two store encodings."""


class Block:
    def __init__(self, width):
        self.width = width
        self.bits = 0
        self.size = 0

    def put(self, n, width):
        if not 0 <= n < 1 << width:
            raise ValueError("field outside declared width")
        self.bits |= n << self.size
        self.size += width

    def vbr(self, n, width=6):
        high = 1 << (width - 1)
        while n >= high:
            self.put((n & (high - 1)) | high, width)
            n >>= width - 1
        self.put(n, width)

    def align(self):
        self.size = (self.size + 31) // 32 * 32

    def record(self, kind, *values):
        self.put(3, self.width)  # UNABBREV_RECORD
        for x in (kind, len(values), *values):
            self.vbr(x)

    def child(self, kind, block):
        self.put(1, self.width)  # ENTER_SUBBLOCK
        self.vbr(kind, 8)
        self.vbr(block.width, 4)
        self.align()
        block.put(0, block.width)  # END_BLOCK
        block.align()
        self.put(block.size // 32, 32)
        self.put(block.bits, block.size)

    def data(self):
        return self.bits.to_bytes((self.size + 7) // 8, 'little')


def module(old, *, forward=False, align=3, volatile=1, records=(), omit_flag=False):
    root, mod, types, fn = Block(2), Block(3), Block(4), Block(4)
    mod.record(1, 1)  # version 1 uses relative value IDs
    types.record(1, 4)
    types.record(2)            # type 0, void
    types.record(7, 32)        # type 1, i32
    types.record(8, 1, 0)      # type 2, i32*
    types.record(21, 0, 0, 2, 1)  # type 3, void(i32*, i32)
    mod.child(17, types)
    mod.record(8, 3, 0, 0, 0, 0, 0, 0, 0)
    fn.record(1, 3 if forward else 1)
    if forward:
        fn.record(11, 2)  # entry goes to block 2
    # The legacy value always occupies a single field. A forward reference
    # in the newer format has a second field containing the type ID.
    value = [0] if forward else [1]
    if forward and not old:
        value.append(1)
    fields = [2, *value, align]
    if not omit_flag:
        fields.append(volatile)
    fn.record(24 if old else 44, *fields)
    for record in records:
        fn.record(*record)
    fn.record(10)
    if forward:
        fn.record(2, 1, 1, 0)  # value 3 adds argument 2 to itself
        fn.record(11, 1)       # feed the store in block 1
    mod.child(12, fn)
    root.child(8, mod)
    return b'BC\xc0\xde' + root.data()
