"""Check the KVM CTest registration against a listing from the same host."""

import argparse
from collections import Counter, defaultdict
from pathlib import Path
import re


def check(listing, registration):
    counts = Counter()
    sources = defaultdict(set)
    inputs = {"zero": [], "ones": []}
    with listing.open() as f:
        for line in f:
            if line.startswith(("#", "template\t")):
                continue
            source, fill, category, rest = line.split("\t", 3)
            if source != "kvm-variants.cpp":
                fields = rest.split("\t", 9)
                # Code bytes, compatibility mode and system mode decide
                # which template inputs can supply variants.
                inputs[fill].append((fields[1], fields[2], fields[8]))
            counts[category] += 1
            sources[category].add(source)
    if not counts:
        raise ValueError("no KVM cases in the listing")

    def slices(category):
        return (counts[category] + 1499) // 1500

    expected = {(c, i, slices(c)) for c in counts for i in range(slices(c))}
    identical = inputs["zero"] == inputs["ones"]
    seen = Counter()
    for line in registration.read_text().splitlines():
        if not line.startswith("add_test("):
            continue
        name, _, *args = re.findall(r"\[==\[(.*?)\]==\]", line)

        def values(key):
            return [a.removeprefix(key) for a in args if a.startswith(key)]

        categories = values("--category=")
        files = set(values("--template="))
        batch = values("--batch=")
        if "--first-fill-sources" in args and (not batch or files or not identical):
            raise ValueError(f"cannot reuse first-fill sources in {name}")
        if batch and files:
            if categories or len(files) != 1:
                raise ValueError(f"invalid template batch {name}")
            categories = [c for c in counts if sources[c] & files]
        elif len(categories) != 1:
            raise ValueError(f"missing or ambiguous category in {name}")
        if not categories:
            raise ValueError(f"empty batch {name}")
        for c in categories:
            if sources[c] != (files or {"kvm-variants.cpp"}):
                raise ValueError(f"wrong source files for {c} in {name}")
            if batch:
                if values("--slice="):
                    raise ValueError(f"unexpected slice in {name}")
                for i in range(slices(c)):
                    seen[c, i, slices(c)] += 1
            else:
                spec, = values("--slice=")
                i, n = map(int, spec.split("/"))
                seen[c, i, n] += 1
    missing = expected - set(seen)
    extra = set(seen) - expected
    duplicates = [k for k in seen if seen[k] > 1]
    if missing or extra or duplicates:
        raise ValueError(f"{missing=}, {extra=}, {duplicates=}")
    print(f"{len(counts)} categories, {len(seen)} slices, {sum(counts.values())} cases")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("listing", type=Path)
    parser.add_argument("registration", type=Path)
    args = parser.parse_args()
    check(args.listing, args.registration)
