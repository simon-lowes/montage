"""Temporary: which way of writing Lens Blur's layer sum (gpufilter.frag's mode 65) Direct3D's compiler takes."""
import importlib.util
import os
import re
import sys

spec = importlib.util.spec_from_file_location("check", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-direct3d-shaders.py"))
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)
source = next(s for n, s, p in check.shaders() if n == "FilterFrag")


def tell(name, text):
    ok, said = check.compile_with_direct3d(text, "ps_5_0")
    lines = text.split("\n")
    print(f"== {name}: {'compiled' if ok else 'REFUSED'}", flush=True)
    at = 0
    for line in [l for l in said.splitlines() if "error" in l][:3]:
        print("   " + line[-200:])
        m = re.search(r"\((\d+),", line)
        if m:
            at = int(m[1])
            print("   > " + lines[at - 1].strip(), flush=True)
    return ok, at


block = source.index("        if (mode == 58)\n")
after = source.index("        if (mode == 59)\n")
sixty_five = source.index("        if (mode == 65)\n")
inside = source[block:after]
loop = re.search(r"( +)for \(int (\w+) = 0; \2 < 3; \2\+\+\)\n +\{\n(.*?)\n\1\}\n", inside, re.S)
assert loop, inside
print(loop[0])
by_hand = "".join("{\n" + loop[3].replace(f"[{loop[2]}]", "." + "xyz"[k]) + "\n}\n" for k in range(3))


def in_58(new):
    return source[:block] + inside.replace(loop[0], new) + source[after:]


def marked(text):
    """Every short loop of a fixed length told to be unrolled."""
    return re.sub(r"^( *)(for \(int (\w+) = 0; \3 < [23]; \3\+\+\))$", r"\1[unroll]\n\1\2", text, flags=re.M)


def every(name, text):
    """Each loop refused, one after another: the one named goes round once, and the rest are asked again."""
    for k in range(14):
        ok, at = tell(name if k == 0 else name + ", and the next", text)
        if ok or not at:
            return
        lines = text.split("\n")
        if "[loop]" in lines[at - 2]:
            lines[at - 2] = ""
        m = re.match(r"(\s*)for \(int (\w+) = ", lines[at - 1])
        if m:
            lines[at - 1] = f"{m[1]}for (int {m[2]} = 0; {m[2]} < 1; {m[2]}++)"
        elif "while (" in lines[at - 1]:
            lines[at - 1] = "for (int once = 0; once < 1; once++)"
        else:
            return
        text = "\n".join(lines)


every("as it is", source)
every("58's loop written out", in_58(by_hand))
every("58's loop marked [unroll]", in_58(loop[0].replace("for (", "[unroll]\nfor (", 1)))
every("every short loop marked [unroll]", marked(source))
every("no 58", source[:block] + source[after:])
every("no 58 to 64", source[:block] + source[sixty_five:])
every("right worked out without a branch", source.replace("""        int _10760;
        if (right)
        {
            _10760 = x_10 - W_1;
        }
        else
        {
            _10760 = x_10;
        }
""", "        int _10760 = x_10 - (int(right) * W_1);\n"))
every("the block's condition by one comparison", source.replace("if (((mode >= 58) && (mode <= 69)) && (mode != 62))", "if (mode >= 58)"))
