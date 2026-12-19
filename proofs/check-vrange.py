#!/usr/bin/env python3
"""Check VRANGE lane bits and the requested IE/DE flags using Sail and Z3."""

from pathlib import Path
import subprocess
import tempfile

from fpclass_smt import MODEL, fpclass_helpers


def helpers():
    # Supply the lane's MXCSR input and observe the flags before masking
    # and SAE. Use the actual classifier, comparison and result helpers.
    yield from fpclass_helpers()
    yield """
type dword = bits(32)
register control : dword
register raised : bits(6)
function __stmxcsr() -> dword = control
function __put_fp_flags(f : bits(6)) -> unit = { raised = raised | f }
"""
    branchless = (MODEL / "branchless.sail").read_text()
    imm = (MODEL / "insn_evex_imm.sail").read_text()
    # As for fpclass, Sail's SMT backend needs fixed widths here for
    # sign extension in the comparison keys and blend masks.
    names = ("is_gt_u", "blend", "avx_range_key", "avx_range_elem")
    for width in (32, 64):
        for name in names:
            text = imm if name.startswith("avx") else branchless
            op = text[text.index("val " + name + " :"):].split("\n}", 1)[0] + "\n}"
            op = op[:op.index("forall")] + op[op.index(". ") + 2:]
            op = op.replace("'eb", str(width)).replace("'n", str(width))
            for call in names:
                op = op.replace(call, f"{call}{width}")
            yield op


def property_source(width):
    # SDM Vol. 2C pp. 5-662–663, Tables 5-21–23. Order signs and
    # magnitudes directly, without constructing unsigned sort keys.
    top = width - 1
    hi = top - 1
    inf = "0x7F800000" if width == 32 else "0x7FF0000000000000"
    quiet = "0x00400000" if width == 32 else "0x0008000000000000"
    normal = "0x00800000" if width == 32 else "0x0010000000000000"
    return f"""
$property
function prop_vrange{width}(a : bits({width}), b : bits({width}),
                            imm : byte, mxcsr : dword) -> bool = {{
  control = mxcsr;
  raised = 0b000000;
  let result = avx_range_elem{width}(a, b, imm);
  let daz = mxcsr[6] == 0b1;
  let ma = 0b0 @ a[{hi}..0];
  let mb = 0b0 @ b[{hi}..0];
  let nan_a = unsigned(ma) > unsigned({inf});
  let nan_b = unsigned(mb) > unsigned({inf});
  let snan_a = nan_a & (ma & {quiet}) == zeros();
  let snan_b = nan_b & (mb & {quiet}) == zeros();
  let den_a = ma != zeros() & unsigned(ma) < unsigned({normal});
  let den_b = mb != zeros() & unsigned(mb) < unsigned({normal});
  let x = if den_a & daz then a[{top}] @ zeros({top}) else a;
  let y = if den_b & daz then b[{top}] @ zeros({top}) else b;
  let abs_x = unsigned(x[{hi}..0]);
  let abs_y = unsigned(y[{hi}..0]);
  let xneg = x[{top}] == 0b1;
  let less =
    if imm[1] == 0b1 & abs_x != abs_y then abs_x < abs_y
    else if x[{top}] != y[{top}] then xneg
    else if xneg then abs_x > abs_y else abs_x < abs_y;
  let selected = if nan_b then x else if nan_a then y
                 else if less == (imm[0] == 0b0) then x else y;
  let sign = if imm[3] == 0b1 then imm[2]
             else if imm[2] == 0b1 then selected[{top}] else a[{top}];
  let expected = if snan_a then a | {quiet} else if snan_b then b | {quiet}
                 else sign @ selected[{hi}..0];
  let status = if snan_a | snan_b then 0b000001
               else if nan_a | nan_b | daz then 0b000000
               else if den_a | den_b then 0b000010 else 0b000000;
  result == expected & raised == status
}}
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "vrange.sail"
        path.write_text("\n".join(helpers()) + property_source(32) + property_source(64))
        subprocess.run(["sail", "--smt", MODEL / "prelude.sail", path], cwd=tmp, check=True)
        for width in (32, 64):
            query = f"prop_vrange{width}.smt2"
            result = subprocess.check_output(["z3", query], cwd=tmp, text=True).strip()
            if result != "unsat":
                raise SystemExit(f"{query} returned {result}")
            print(f"{query} proved")


if __name__ == "__main__":
    main()
