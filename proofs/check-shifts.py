#!/usr/bin/env python3
"""Prove scalar single and double register shifts with Isla and Z3."""

from isla_properties import check_properties, masked_counts


def properties():
    # Both /4 (documented SHL/SAL) and /6 (hardware alias) shift left.
    for digit, op in enumerate(("shl", "shr", "shl_alias", "sar"), 4):
        left = "true" if digit in (4, 6) else "false"
        arithmetic = "true" if op == "sar" else "false"
        for width in (8, 16, 32, 64):
            yield (f"prop_{op}{width}", masked_counts(width),
                   "(qword, byte, bits(6))", "(x, raw, flags)",
                   f"check_group2_shift({digit}, {width}, {left}, {arithmetic}, x, raw, flags)")
    for op, left in (("shld", "true"), ("shrd", "false")):
        for width in (16, 32, 64):
            yield (f"prop_{op}{width}", masked_counts(width),
                   "(qword, qword, byte, bits(6))", "(x, y, raw, flags)",
                   f"check_double_shift({width}, {left}, x, y, raw, flags)")


if __name__ == "__main__":
    check_properties("shift", properties())
