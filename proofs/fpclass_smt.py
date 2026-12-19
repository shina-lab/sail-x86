"""Extract the model classifier for SMT checks at fixed widths."""

from pathlib import Path

MODEL = Path(__file__).resolve().parents[1] / "model"
WIDTHS = {16: 10, 32: 23, 64: 52}


def fpclass_helpers():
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

    yield fp[fp.index("val fpclass_elem :"):].split("\n\n", 1)[0]
