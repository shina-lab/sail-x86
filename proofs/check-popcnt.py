#!/usr/bin/env python3
"""Prove the count and zero test used by POPCNT with Sail and Z3."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"
WIDTHS = (16, 32, 64)


def properties():
    # Use the implementation in the model. The older branchless3.sail
    # checks a different population-count algorithm.
    source = (MODEL / "branchless.sail").read_text()
    yield "type qword = bits(64)"
    yield "type zmmword = bits(512)"
    yield source[source.index("val popcount :"):source.index("val is_eq :")]

    # Sum individual bits as integers in a balanced tree.
    yield "val total_1 : bits(1) -> range(0, 1)"
    yield "function total_1(v) = unsigned(v)"
    for n in (2, 4, 8, *WIDTHS):
        h = n // 2
        yield f"val total_{n} : bits({n}) -> range(0, {n})"
        yield (f"function total_{n}(v) = "
               f"total_{h}(v[{n - 1}..{h}]) + total_{h}(v[{h - 1}..0])")

    for n in WIDTHS:
        yield f"""
$property
function prop_popcnt_{n}(v : bits({n})) -> bool =
  popcount(zero_extend(v) : qword) == total_{n}(v) &
  is_zero(v) == bool_to_bit(v == zeros())
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "popcnt.sail"
        path.write_text("\n".join(properties()))
        subprocess.run(["sail", "--smt", MODEL / "prelude.sail", path],
                       cwd=tmp, check=True)
        for width in WIDTHS:
            query = f"prop_popcnt_{width}.smt2"
            result = subprocess.check_output(["z3", query], cwd=tmp, text=True).strip()
            if result != "unsat":
                raise SystemExit(f"{query} returned {result}")
            print(f"{query} proved")


if __name__ == "__main__":
    main()
