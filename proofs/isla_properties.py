"""Run one Isla property per instruction and width, checking each masked count."""

from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SAIL_SRC = Path(os.environ.get("SAIL_SRC", Path.home() / "sail-github"))
ISLA_DIR = Path(os.environ.get("ISLA_DIR", Path.home() / "isla"))
SAIL = SAIL_SRC / "_build/default/src/bin/sail.exe"
PLUGIN = ISLA_DIR / "isla-sail/_build/default/sail_plugin_isla.cmxs"
CHECKER = ISLA_DIR / "target/release/isla-property"
CONFIG = ROOT / "verify/x86_config_ours.toml"


def check_properties(family, cases):
    for tool in (SAIL, PLUGIN, CHECKER):
        if not tool.is_file():
            raise SystemExit(f"Missing {tool}. Set SAIL_SRC and ISLA_DIR to matching builds.")

    # Use the same list of source files as the model build. Append the
    # reference and fixed-width entry points without overriding any code.
    os.environ["SAIL_DIR"] = str(SAIL_SRC)
    model = ROOT / "model"
    sources = subprocess.check_output(
        [SAIL, "--all-modules", "--list-files", "x86.sail_project"], cwd=model, text=True)
    out = ROOT / "build" / f"{family}-proof"
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        wrapper = Path(tmp) / "properties.sail"
        prefix = Path(tmp) / family
        properties = {}
        with wrapper.open("w") as f:
            for name, width, types, params, body in cases:
                properties[name] = 64 if width == 64 else 32
                print(f"val {name} : {types} -> bool", file=f)
                print(f"function {name}{params} = {body}", file=f)
        args = [SAIL, "--plugin", PLUGIN, "--isla", "-D", "ISLA",
                "--memo-z3-path", out / "sail_smt_cache", "-o", prefix]
        for name in properties:
            args.extend(["--isla-preserve", name])
        subprocess.run([*args, *shlex.split(sources), ROOT / f"proofs/prop_{family}.sail", wrapper],
                       cwd=model, check=True)

        # The reference loop has one feasible exit per masked count.
        # Reject missing paths and unexpected solver responses as well
        # as counterexamples or execution failures.
        for name, expected in properties.items():
            result = subprocess.run([CHECKER, "-A", prefix.with_suffix(".ir"), "-C", CONFIG,
                                     "--verbose", "-T", "1", "-p", name],
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            paths = result.stdout.count("Got unsat") + result.stdout.count("Got true")
            if result.returncode or paths != expected or not result.stdout.endswith("ok\n"):
                raise SystemExit(f"{name} failed ({paths}/{expected} paths)\n{result.stdout}")
            print(f"{name} passed ({paths} paths)", flush=True)
