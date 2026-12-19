#!/usr/bin/env python3
"""Check ALU arithmetic and all six flags against a bit-by-bit reference."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"
WIDTHS = (8, 16, 32, 64)
OPS = ("SUB", "SBB", "CMP", "ADD", "ADC")


def implementation():
    # The SMT queries start with resolved values, after operand fetch.
    # Retain the five arithmetic arms and their flag registers. The
    # SMT backend cannot compile undefined AF in the logic operations.
    yield "type byte = bits(8)"
    yield "enum ALUOp = { " + ", ".join("ALU_" + op for op in OPS) + " }"
    flags = (MODEL / "rflags.sail").read_text()
    yield flags[flags.index("register CF :"):flags.index("register DF :")]
    yield flags[flags.index("val compute_PF :"):flags.index("// Evaluate an x86 condition")]
    alu = (MODEL / "insn_alu.sail").read_text()
    yield alu[alu.index("val alu_compute :"):alu.index("    ALU_ADD =>")]
    for op in OPS:
        start = alu.index(f"    ALU_{op} =>")
        yield alu[start:alu.index("    },", start) + 6]
    yield "  }\n}"


def properties():
    for op in OPS:
        for n in WIDTHS:
            # Majority of x, y and carry gives carry-out. Complement x
            # for borrow-out. A change at the sign bit detects overflow.
            lhs = "a[i]" if op in ("ADD", "ADC") else "~(a[i])"
            initial = "flags[0]" if op in ("SBB", "ADC") else "bitzero"
            yield f"""
$property
function prop_{op}_{n}(a : bits({n}), b : bits({n}), flags : bits(6)) -> bool = {{
  CF = flags[0]; PF = flags[1]; AF = flags[2];
  ZF = flags[3]; SF = flags[4]; OF = flags[5];
  let (result, writeback) = alu_compute(ALU_{op}, a, b, {n});
  var carry = {initial};
  var parity = bitone;
  var overflow = bitzero;
  var aux = bitzero;
  var expected : bits({n}) = zeros();
  foreach (i from 0 to {n - 1}) {{
    let next = ({lhs} & (b[i] | carry)) | (b[i] & carry);
    expected[i] = a[i] ^ b[i] ^ carry;
    if i == 3 then aux = next;
    if i < 8 then parity = parity ^ expected[i];
    if i == {n - 1} then overflow = carry ^ next;
    carry = next
  }};
  writeback == {str(op != "CMP").lower()} & result == expected &
    CF == carry & OF == overflow & PF == parity & AF == aux &
    SF == expected[{n - 1}] & ZF == bool_to_bit(expected == zeros())
}}
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "arithmetic.sail"
        path.write_text("\n".join([*implementation(), *properties()]))
        # A 64-bit result uses 65-bit temporaries for CF and ZF.
        subprocess.run(["sail", "--smt", "--smt-bits-size", "128", MODEL / "prelude.sail", path],
                       cwd=tmp, check=True)
        for op in OPS:
            for width in WIDTHS:
                query = f"prop_{op}_{width}.smt2"
                result = subprocess.check_output(["z3", query], cwd=tmp, text=True).strip()
                if result != "unsat":
                    raise SystemExit(f"{query} returned {result}")
                print(f"{query} proved")


if __name__ == "__main__":
    main()
