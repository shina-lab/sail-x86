#!/usr/bin/env python3
"""Check every VFPCLASS predicate and DAZ setting with Sail and Z3."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"
WIDTHS = {16: 10, 32: 23, 64: 52}


def property_source():
    yield "type byte = bits(8)"
    yield "type zmmword = bits(512)"
    helpers = (MODEL / "branchless.sail").read_text()
    yield helpers[helpers.index("val or_reduce :"):helpers.index("val is_eq :")]
    fp = (MODEL / "insn_sse_fp.sail").read_text()
    # Sail 0.20.1's SMT backend needs fixed widths for the complement
    # of the exponent. Specialize the live helper at each call site.
    classifier = fp[fp.index("function fpclass("):].split("\n\n", 1)[0]
    dispatch = fp[fp.index("val fpclass_elem_daz :"):].split("\n\n", 1)[0]
    for width, frac in WIDTHS.items():
        name = f"fpclass{width}"
        yield f"val {name} : (bit, bits({width - 1 - frac}), bits({frac}), byte, bit) -> bit"
        yield classifier.replace("fpclass(", name + "(").replace("'f", str(frac))
        dispatch = dispatch.replace(f"{width} => fpclass(", f"{width} => {name}(")
    yield dispatch

    # SDM Vol. 2C Tables 5-11 and 5-12. Order positive bit patterns by
    # magnitude, independently of the model's exponent and fraction masks.
    for width, frac in WIDTHS.items():
        normal = 1 << frac
        infinity = (1 << (width - 1)) - normal
        quiet = infinity + normal // 2
        flush = "false" if width == 16 else "daz == bitone"
        yield f"""
$property
function prop_fpclass{width}(x : bits({width}), imm : byte, daz : bit) -> bool = {{
  let neg = x[{width - 1}] == bitone;
  let mag = unsigned(x[{width - 2}..0]);
  let flags : byte =
    if mag >= {quiet} then 0x01
    else if mag > {infinity} then 0x80
    else if mag == {infinity} then (if neg then 0x10 else 0x08)
    else if mag == 0 | (mag < {normal} & {flush}) then (if neg then 0x04 else 0x02)
    else if mag < {normal} then (if neg then 0x60 else 0x20)
    else if neg then 0x40 else 0x00;
  (fpclass_elem_daz(x, imm, daz) == bitone) == ((flags & imm) != 0x00)
}}
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "fpclass.sail"
        path.write_text("\n".join(property_source()))
        subprocess.run(["sail", "--smt", MODEL / "prelude.sail", path],
                       cwd=tmp, check=True)
        for width in WIDTHS:
            query = f"prop_fpclass{width}.smt2"
            result = subprocess.check_output(["z3", query], cwd=tmp, text=True).strip()
            if result != "unsat":
                raise SystemExit(f"{query} returned {result}")
            print(f"{query} proved")


if __name__ == "__main__":
    main()
