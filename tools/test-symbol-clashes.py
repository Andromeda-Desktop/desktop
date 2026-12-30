#!/usr/bin/env python3
"""Check each grouped shell test program's own object files before COMDAT folding."""

from collections import defaultdict
import json
from pathlib import Path
import subprocess
import sys


def check(nm, program, objects):
    if not objects:
        sys.exit(f"{program}: no objects in the compile database")
    definitions = defaultdict(dict)
    output = subprocess.check_output(
        [nm, "-A", "-g", "-l", "--defined-only", *objects], text=True
    )
    for line in output.splitlines():
        obj, rest = line.split(":", 1)
        symbol_info, _, location = rest.partition("\t")
        _, kind, symbol = symbol_info.split(maxsplit=2)
        source = Path(location.rsplit(":", 1)[0]).resolve() if location else None
        definitions[symbol][obj] = (kind, source)

    failed = False
    for symbol, copies in definitions.items():
        strong = sum(kind not in "WwVvu" for kind, _ in copies.values())
        sources = {source for _, source in copies.values() if source is not None}
        own_sources = {source for obj, (_, source) in copies.items() if source == objects[obj]}
        if strong > 1 or (own_sources and len(sources) > 1):
            name = subprocess.check_output(["c++filt", symbol], text=True).strip()
            print(f"{program}: {name} defined in {', '.join(copies)}", file=sys.stderr)
            failed = True
    return failed


def main():
    nm, *programs = sys.argv[1:]
    groups = defaultdict(dict)
    for command in json.loads(Path("compile_commands.json").read_text()):
        directory = Path(command["directory"])
        object_path = (directory / command["output"]).resolve()
        if object_path.suffix == ".o":
            groups[object_path.parent][str(object_path)] = (directory / command["file"]).resolve()
    failed = False
    for program in programs:
        failed |= check(nm, program, groups[Path(program + ".p").resolve()])
    return failed


if __name__ == "__main__":
    sys.exit(main())
