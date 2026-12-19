#!/usr/bin/env python3
"""Check x87 image layouts and unspecified bits using the live Sail helpers."""

from pathlib import Path
import re
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"


def helper(source, name, choices=None):
    # The SMT backend lacks a generator for undefined_bitvector. Give
    # each occurrence a symbolic value by destination. No two choices
    # on the same path share a bit. A constant in place of an undefined
    # field cannot equal the reference for every assignment.
    body = source[source.index(f"val {name} :"):].split("\n\n", 1)[0]
    lines = re.sub(r"//.*", "", body).splitlines()
    for i, line in enumerate(lines):
        if "undefined" in line:
            destination = line.partition("=")[0].strip()
            lines[i] = line.replace("undefined", choices[destination])
    return "\n".join(lines)


def property_source():
    regs = (MODEL / "regs.sail").read_text()
    x87 = (MODEL / "insn_x87.sail").read_text()
    yield """
enum Vendor = { Vendor_Intel, Vendor_AMD }
register vendor : Vendor
register cur_mode : ProcessorMode
register has_fcs_fds_deprecation : bool
register has_fdp_excptn_only : bool
register SegReg : vector(6, word)
register insn_start : qword
register x87_cw : word
register x87_sw : word
register tag : word
register x87_fip : qword
register x87_fdp : qword
register x87_fcs : word
register x87_fds : word
register x87_fop : bits(11)
register padding : bits(96)
register upper_ip : word
register upper_dp : word
register op : bits(11)
register open_cs : word
register open_ds : word
register open_dp : qword

function x87_tag_word() -> word = tag
union RM = { RM_reg : GPRRef, RM_mem : MemRef }
function fixup_addr(addr : qword) -> qword = addr
"""
    yield helper(regs, "x87_saved_selector")
    yield helper(regs, "x87_real_env")
    yield helper(regs, "x87_real_pointer")
    yield helper(regs, "x87_save_env", {
        "buf[31..16]": "padding[15..0]", "buf[63..48]": "padding[31..16]",
        "buf[95..80]": "padding[47..32]", "buf[127..96]": "padding[63..48]",
        "buf[191..160]": "padding[79..64]", "buf[223..208]": "padding[95..80]",
    })
    yield helper(regs, "x87_load_pointers16", {
        "x87_fip": "trunc(upper_ip)", "x87_fdp": "trunc(upper_dp)", "x87_fop": "op",
    })
    yield helper(x87, "x87_record_last", {
        "x87_fcs": "open_cs", "x87_fds": "open_ds", "x87_fdp": "open_dp",
    })

    yield """
// SDM Vol.1 Figs. 8-9 and 8-10, APM Vol.2 Figs. 11-4 and 11-5.
$property
function prop_save(mode : ProcessorMode) -> bool = {
  cur_mode = mode;
  let buf = x87_save_env();
  let env = padding[47..32] @ tag @ padding[31..16] @ x87_sw @ padding[15..0] @ x87_cw;
  let ip = x87_fip[31..0] + ((zero_extend(x87_fcs) : dword) << 4);
  let dp = x87_fdp[31..0] + ((zero_extend(x87_fds) : dword) << 4);
  let cs = if has_fcs_fds_deprecation then 0x0000 else x87_fcs;
  let ds = if has_fcs_fds_deprecation then 0x0000 else x87_fds;
  if mode == RealMode | mode == Virtual8086Mode then
    buf == 0x0 @ dp[31..16] @ 0x000 @ padding[79..64] @ dp[15..0]
         @ 0x0 @ ip[31..16] @ bitzero @ x87_fop @ padding[63..48] @ ip[15..0] @ env
  else
    buf == padding[95..80] @ ds @ x87_fdp[31..0] @ 0b00000 @ x87_fop @ cs
         @ x87_fip[31..0] @ env
}

// SDM Vol.1 Figs. 8-11 and 8-12, APM Vol.2 Figs. 11-6 and 11-7.
$property
function prop_load16(mode : ProcessorMode, img : bits(112)) -> bool = {
  cur_mode = mode;
  x87_load_pointers16(img);
  let linear = mode == RealMode | mode == Virtual8086Mode;
  let ip : word = if linear then upper_ip[11..0] @ img[79..76] else upper_ip;
  let dp : word = if linear then upper_dp[11..0] @ img[111..108] else upper_dp;
  x87_fip == 0x00000000 @ ip @ img[63..48] & x87_fdp == 0x00000000 @ dp @ img[95..80] &
  x87_fcs == (if linear then 0x0000 else img[79..64]) &
  x87_fds == (if linear then 0x0000 else img[111..96]) &
  x87_fop == (if linear then img[74..64] else op)
}

// SDM Vol.1 §8.1.8 and APM Vol.2 §11.4.3. No address calculation.
$property
function prop_register(mode : ProcessorMode, cpu : Vendor, fault : bool) -> bool = {
  cur_mode = mode;
  vendor = cpu;
  let prev = x87_fdp @ x87_fds;
  let reg : GPRRef = struct { gpr_idx = 0, has_rex = false };
  x87_record_last(0xD9, 0xE8, RM_reg(reg), fault);
  x87_fdp @ x87_fds == (if cpu == Vendor_AMD then prev else open_dp @ open_ds)
}
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "environment.sail"
        path.write_text("\n".join(property_source()))
        subprocess.run(["sail", "--smt", MODEL / "prelude.sail", MODEL / "core_types.sail", path],
                       cwd=tmp, check=True)
        for name in ("prop_save", "prop_load16", "prop_register"):
            result = subprocess.check_output(["z3", name + ".smt2"], cwd=tmp, text=True).strip()
            if result != "unsat":
                raise SystemExit(f"{name} returned {result}")
            print(f"{name} proved")


if __name__ == "__main__":
    main()
