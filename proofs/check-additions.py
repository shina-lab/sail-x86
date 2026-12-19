#!/usr/bin/env python3
"""Check the long-mode ADC, ADD, ADCX and ADOX encodings with Isla and Z3."""

from isla_properties import ROOT, check_properties


def encodings():
    # ModR/M selects RAX as destination, RBX as register source and
    # [RDI] as the only memory operand. Group 1 uses /0 or /2.
    for width in (8, 16, 32, 64):
        prefix = {8: [], 16: [0x66], 32: [], 64: [0x48]}[width]
        for name, base in (("ADD", 0), ("ADC", 0x10)):
            op = base + (width != 8)
            full = min(32, width)
            yield name, width, "RegImm", prefix + [op + 4], full
            for dest, rm in (("RegImm", 0xC0), ("MemImm", 0x07)):
                form = 0x80 if width == 8 else 0x81
                yield name, width, dest, prefix + [form, base | rm], full
                if width != 8:
                    yield name, width, dest, prefix + [0x83, base | rm], 8
            yield name, width, "RegReg", prefix + [op, 0xD8], 0
            yield name, width, "MemReg", prefix + [op, 0x1F], 0
            yield name, width, "RegReg", prefix + [op + 2, 0xC3], 0
            yield name, width, "RegMem", prefix + [op + 2, 0x07], 0
        if width >= 32:
            for name, mp in (("ADCX", 0x66), ("ADOX", 0xF3)):
                opcode = [mp] + prefix + [0x0F, 0x38, 0xF6]
                yield name, width, "RegReg", opcode + [0xC3], 0
                yield name, width, "RegMem", opcode + [0x07], 0


def properties():
    for name, width, kind, code, size in encodings():
        prop = f"prop_{name.lower()}{width}_{bytes(code).hex()}"
        length = len(code) + size // 8
        encoded = "0x" + bytes(reversed(code)).hex()
        source = "zeros()"
        inputs = "(qword, qword, qword, bits(6))"
        params = "(a, b, m, flags)"
        if size:
            inputs = "(qword, qword, qword, qword, bits(6))"
            params = "(a, b, m, imm, flags)"
            encoded = f"imm[{size-1}..0] @ {encoded}"
            source = f"sign_extend(imm[{size-1}..0])"
        yield (prop, 1, inputs, params,
               f"check_addition(Ref{name}, {width}, {kind}, zero_extend({encoded}), "
               f"{length}, a, b, m, {source}, flags)")


if __name__ == "__main__":
    check_properties("additions", properties(), splice=ROOT / "proofs/splice-additions.sail")
