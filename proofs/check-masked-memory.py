#!/usr/bin/env python3
"""Compare the model's masked memory calculations with lane-by-lane scans."""

from pathlib import Path
import subprocess
import tempfile


MODEL = Path(__file__).resolve().parents[1] / "model"

# Element bits, input bits and minimum VL over floating-point and integer
# broadcasts. The integer I32X2 form accepts VL=128 as well.
BROADCASTS = (
    (8, 8, 128), (16, 16, 128), (32, 32, 128), (64, 64, 128),
    (32, 64, 128), (32, 128, 256), (64, 128, 256),
    (32, 256, 512), (64, 256, 512),
)


def fragment(source, start, end):
    offset = source.index(start)
    return source[offset:source.index(end, offset)].strip()


def helpers():
    yield "type qword = bits(64)"
    source = (MODEL / "branchless.sail").read_text()
    for name in ("popcount", "clz"):
        yield fragment(source, f"val {name} :", "\n}\n") + "\n}"


def store_property():
    # Express the vector length in elements. The number of active
    # mask bits ranges from zero to 64, including the full-width shift.
    source = (MODEL / "insn_simd.sail").read_text()
    store = fragment(source, "function simd_masked_store_run", "\n}\n")
    truncate = fragment(store, "let active =", "simd_check_masked_addresses")
    select = fragment(store, "var k : qword =", "while off").replace("var k", "let k")
    return f"""
function pass_mask(active : qword, pass : int) -> qword = {{
  let intel = true;
  {select}
  k
}}

$property
function prop_store(mask : qword, n : bits(7)) -> bool = {{
  let elem_bytes = 1;
  let nbytes = unsigned(n);
  {truncate}
  var first : qword = zeros();
  var last : qword = zeros();
  var all_lanes : qword = zeros();
  foreach (i from 0 to 63) {{
    if i < nbytes & mask[i] == bitone then {{
      last = 0x0000000000000001 << i;
      all_lanes[i] = bitone
    }};
    if (63 - i) < nbytes & mask[63 - i] == bitone then
      first = 0x8000000000000000 >> i
  }};
  first == pass_mask(active, 0) & last == pass_mask(active, 1)
    & all_lanes == pass_mask(active, 2)
}}
"""


def broadcast_properties():
    source = (MODEL / "insn_evex_perm.sail").read_text()
    load = fragment(source, "function evex_broadcast_input", "simd_masked_load(")
    fold = load[load.index("var mask : qword"):]
    for eb, size, minimum in BROADCASTS:
        for vl in (128, 256, 512):
            if vl < minimum:
                continue
            inputs = size // eb
            # Each destination lane requests one input by its index
            # modulo the tuple length. Ignore bits outside the tuple.
            yield f"""
$property
function prop_broadcast_{vl}_{size}_{eb}(k : qword) -> bool = {{
  let size = {size};
  let eb = {eb};
  {fold.replace('evex_vl(pfx)', str(vl))}
  var wanted : bits({inputs}) = zeros();
  foreach (j from 0 to {vl // eb - 1}) {{
    let lane = j % {inputs};
    wanted[lane] = wanted[lane] | k[j]
  }};
  wanted == mask[{inputs - 1}..0]
}}
"""


def main():
    properties = [store_property(), *broadcast_properties()]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "masked.sail"
        path.write_text("\n".join([*helpers(), *properties]))
        subprocess.run(["sail", "--smt", "--smt-bits-size", "128", MODEL / "prelude.sail", path],
                       cwd=tmp, check=True)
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
