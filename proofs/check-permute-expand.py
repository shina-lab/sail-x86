#!/usr/bin/env python3
"""Check two-table lane selection and the source index used by expand."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"


def between(text, start, end):
    offset = text.index(start)
    return text[offset:text.index(end, offset)].strip()


def definition(text, name):
    return between(text, f"val {name} :", "\n}\n") + "\n}"


def helpers(simd):
    bits = (MODEL / "branchless.sail").read_text()
    operands = (MODEL / "operands.sail").read_text()
    yield "type qword = bits(64)"
    yield definition(bits, "blend")
    yield definition(bits, "popcount")
    yield definition(simd, "popcount_mask")
    yield between(operands, "val velem_nat :", "// ====")


def permutations(simd):
    # Start with one arbitrary index element. Compare the model's
    # two table lookups and blend with one concatenated lookup.
    lane = definition(simd, "packed_permute2")
    select = between(lane, "let j =", "let lo =").replace("velem('eb, idx, i)", "idx")
    blend = between(lane, "blend(velem", "\n  }")
    for eb in (8, 16, 32, 64):
        for vl in (128, 256, 512):
            n = vl // eb
            body = select
            if eb == 64:
                # Sail 0.20.1 narrows the dividend to a signed 64-bit
                # integer in SMT, excluding inputs with bit 63 set.
                # Removing that bit changes the dividend by zero or
                # 2^63, both multiples of the modulus for every VL.
                if (1 << 63) % (2 * n):
                    raise ValueError(f"Unexpected index modulus {2 * n}")
                body = body.replace("unsigned(idx)", "unsigned(idx[62..0])")
            yield f"""
$property
function prop_perm_{vl}_{eb}(t1 : bits({vl}), t2 : bits({vl}), idx : bits({eb})) -> bool = {{
    let n = {n};
    {body}
    let out = {blend.replace("'eb", str(eb))};
    let expected = (t2 @ t1) >> (unsigned(idx[{n.bit_length() - 1}..0]) * {eb});
    out == expected[{eb - 1}..0]
}}
"""


def sum_bits(start, count):
    # Seven bits suffice even for the complete 64-bit mask. A balanced
    # sum keeps the depth small without sharing the model's bit tricks.
    if count == 1:
        return f"(zero_extend(x[{start}..{start}]) : bits(7))"
    half = count // 2
    return f"({sum_bits(start, half)} + {sum_bits(start + half, half)})"


def expand():
    return f"""
$property
function prop_rank(mask : qword, pos : bits(6)) -> bool = {{
  var x : qword = zeros();
  foreach (i from 0 to 63) {{
    if i < unsigned(pos) then x[i] = mask[i]
  }};
  let n : bits(7) = {sum_bits(0, 64)};
  unsigned(n) == popcount_mask(mask, unsigned(pos))
}}
"""


def main():
    simd = (MODEL / "insn_simd.sail").read_text()
    properties = [*permutations(simd), expand()]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "permute.sail"
        path.write_text("\n".join([*helpers(simd), *properties]))
        # Two ZMM tables concatenate to 1024 bits.
        subprocess.run(["sail", "--smt", "--memo-z3", "--smt-bits-size", "1024",
                        MODEL / "prelude.sail", path], cwd=tmp, check=True)
        queries = sorted(path.parent.glob("prop_*.smt2"))
        if len(queries) != len(properties):
            raise SystemExit(f"Expected {len(properties)} queries, found {len(queries)}")
        for query in queries:
            result = subprocess.check_output(["z3", query], text=True).strip()
            if result != "unsat":
                raise SystemExit(f"{query.name} returned {result}")
            print(f"{query.name} proved")


if __name__ == "__main__":
    main()
