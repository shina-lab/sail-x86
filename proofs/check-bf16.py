#!/usr/bin/env python3
"""Check FP32 to BF16 rounding and special values with Sail and Z3."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"


def property_source():
    yield "type byte = bits(8)"
    yield "type word = bits(16)"
    yield "type dword = bits(32)"
    yield "type zmmword = bits(512)"
    helpers = (MODEL / "branchless.sail").read_text()
    yield helpers[helpers.index("val or_reduce :"):helpers.index("val is_eq :")]
    yield helpers[helpers.index("val blend :"):].split("\n\n", 1)[0]
    ops = (MODEL / "insn_simd.sail").read_text()
    yield ops[ops.index("val convert_fp32_to_bf16 :"):].split("\n\n", 1)[0]

    # SDM Vol. 2C p. 5-38. Classify by magnitude and compare the discarded
    # bits with half a unit in the last place. The model uses a bias add.
    yield """
$property
function prop_bf16_round(x : dword) -> bool = {
  let mag = x & 0x7FFFFFFF;
  let high : word = x[31..16];
  let tail : word = x[15..0];
  let rounded : word =
    if unsigned(mag) < unsigned(0x00800000) then high & 0x8000
    else if unsigned(mag) > unsigned(0x7F800000) then high | 0x0040
    else if unsigned(tail) > unsigned(0x8000) | (tail == 0x8000 & high[0] == 0b1)
         then high + 0x0001
    else high;
  convert_fp32_to_bf16(x) == rounded
}
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "bf16.sail"
        path.write_text("\n".join(property_source()))
        subprocess.run(["sail", "--smt", MODEL / "prelude.sail", path],
                       cwd=tmp, check=True)
        query = "prop_bf16_round.smt2"
        result = subprocess.check_output(["z3", query], cwd=tmp, text=True).strip()
        if result != "unsat":
            raise SystemExit(f"{query} returned {result}")
        print(f"{query} proved")


if __name__ == "__main__":
    main()
