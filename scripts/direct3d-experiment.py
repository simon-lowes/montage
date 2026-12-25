"""Temporary: what of gpufilter.frag takes Direct3D's compiler its time."""
import importlib.util
import os
import re
import time
from concurrent.futures import ThreadPoolExecutor

spec = importlib.util.spec_from_file_location("check", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-direct3d-shaders.py"))
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)
source = next(s for n, s, p in check.shaders() if n == "FilterFrag")
lines = source.split("\n")
forms = {}


def end_of(k):
    depth = 0
    while True:
        depth += lines[k].count("{") - lines[k].count("}")
        if depth == 0 and "}" in lines[k]:
            return k
        k += 1


def without(a, b):
    return "\n".join(lines[:a] + lines[b + 1 :])


part = ""
for k, line in enumerate(lines):
    if m := re.match(r"bool (drawn\w+)\(", line):
        part = m[1]
        forms["only " + part] = None
        forms["without " + part] = "\n".join(lines[: k + 1] + ["{ return false; }"] + lines[end_of(k + 1) + 1 :])
    if m := re.match(r"( {4}| {8})if \(mode == (\d+)\)$", line):
        forms[f"{part}, without {m[2]}"] = without(k, end_of(k + 1))
bodies = {n: next(k for k, l in enumerate(lines) if l.startswith(f"bool {n}(")) for n in ("drawnFirst", "drawnSecond", "drawnThird", "drawnFourth")}
for n in bodies:
    text = source
    for o, k in bodies.items():
        if o != n:
            whole = "\n".join(lines[k + 1 : end_of(k + 1) + 1])
            text = text.replace(whole, "{ return false; }")
    forms["only " + n] = text
forms["short loops marked [unroll]"] = re.sub(r"^( *)(for \(int (\w+) = 0; \3 < [238]; \3\+\+\))$", r"\1[unroll]\n\1\2", source, flags=re.M)


def timed(item):
    name, text = item
    began = time.monotonic()
    ok, said = check.compile_with_direct3d(text, "ps_5_0")
    return time.monotonic() - began, name, ok, next((l for l in said.splitlines() if "error" in l), "")


print("alone: %.1f s" % timed(("", source))[0], flush=True)
with ThreadPoolExecutor(4) as pool:
    for took, name, ok, error in sorted(pool.map(timed, [("all of it, beside others", source), *forms.items()])):
        print(f"{took:6.1f} s  {name}{'' if ok else '  REFUSED ' + error[-120:]}")
