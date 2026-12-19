#!/usr/bin/env python3
"""Prove the WRMSR memory-type checks against byte and bit field rules."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"


REFERENCE = """
// SDM Vol. 3A §§14.11.2 and 14.12.2, APM Vol. 2 Tables 7-6 and 7-9.
function legal_type(t : byte, pat : bool) -> bool =
  t == 0x00 | t == 0x01 | t == 0x04 | t == 0x05 | t == 0x06 | (pat & t == 0x07)

$property
function prop_memory_types(idx : dword, raw : qword) -> bool = {
  let pat = idx == 0x00000277;
  let fixed = idx == 0x00000250 | idx == 0x00000258 | idx == 0x00000259 |
              idx[31..3] == (0x00000268 : dword)[31..3];
  let pair = idx[31..4] == (0x00000200 : dword)[31..4];
  let defaults = idx == 0x000002FF;
  let address_fits = raw[63..sizeof(MAXPHYADDR)] == zeros();
  var valid : bool = true;
  if pat | fixed then {
    valid = legal_type(raw[7..0], pat) & legal_type(raw[15..8], pat) &
            legal_type(raw[23..16], pat) & legal_type(raw[31..24], pat) &
            legal_type(raw[39..32], pat) & legal_type(raw[47..40], pat) &
            legal_type(raw[55..48], pat) & legal_type(raw[63..56], pat)
  } else if defaults then
    valid = raw[63..12] == zeros() & raw[9..8] == 0b00 & legal_type(raw[7..0], false)
  else if pair & idx[0] == bitzero then
    valid = address_fits & raw[11..8] == 0x0 & legal_type(raw[7..0], false)
  else if pair then
    valid = address_fits & raw[10..0] == zeros();
  is_mtrr(idx) == (fixed | pair | defaults) & invalid_memory_type_write(idx, raw) == ~(valid)
}
"""


def main():
    source = (MODEL / "insn_baseline.sail").read_text()
    helpers = source[source.index("val variable_mtrr :"):
                     source.index("\n}", source.index("function invalid_memory_type_write(")) + 2]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "memory-types.sail"
        path.write_text(helpers + "\n" + REFERENCE)
        subprocess.run(["sail", "--smt", MODEL / "prelude.sail", MODEL / "core_types.sail", path],
                       cwd=tmp, check=True)
        result = subprocess.check_output(["z3", "prop_memory_types.smt2"], cwd=tmp, text=True)
        if result.strip() != "unsat":
            raise SystemExit(f"prop_memory_types returned {result}")
        print("prop_memory_types proved")


if __name__ == "__main__":
    main()
