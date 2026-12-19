#!/usr/bin/env python3
"""Prove the Group 2 register rotations with Isla and Z3."""

from isla_properties import check_properties, masked_counts


def properties():
    for digit, op in enumerate(("rol", "ror", "rcl", "rcr")):
        left = "true" if op in ("rol", "rcl") else "false"
        carry = "true" if op in ("rcl", "rcr") else "false"
        for width in (8, 16, 32, 64):
            yield (f"prop_{op}{width}", masked_counts(width),
                   "(qword, byte, bits(6))", "(x, raw, flags)",
                   f"check_rotate({digit}, {width}, {left}, {carry}, x, raw, flags)")


if __name__ == "__main__":
    check_properties("rotate", properties())
