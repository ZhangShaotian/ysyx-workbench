#!/usr/bin/env python3
"""Generate compile_commands.json for clangd from `make -nB` (dry run, nothing is built).

Usage (from anywhere):  python3 $NEMU_HOME/scripts/gen-compile-commands.py
Re-run after `make menuconfig`, since the file list and -D/-I flags depend on .config.
"""
import json, os, shlex, subprocess, sys

nemu = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
out = subprocess.run(["make", "-nB"], cwd=nemu, capture_output=True, text=True)
if out.returncode != 0:
    sys.exit(out.stderr)

# Flags that only make sense for gcc or that turn clang-only warnings into red errors.
DROP = {"-Werror", "-MMD", "-MP"}

entries = []
for line in out.stdout.splitlines():
    args = shlex.split(line)
    if not args or "-c" not in args:
        continue
    src = args[-1]
    if not src.endswith((".c", ".cc", ".cpp")):
        continue
    args = [a for a in args if a not in DROP]
    entries.append({
        "directory": nemu,
        "file": os.path.join(nemu, src),
        "arguments": args,
    })

path = os.path.join(nemu, "compile_commands.json")
with open(path, "w") as f:
    json.dump(entries, f, indent=2)
print(f"wrote {len(entries)} entries to {path}")
