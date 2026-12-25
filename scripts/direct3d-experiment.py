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


begin = source.index("        if (mode == 65)\n")
end = source.index("        if (mode == 66)\n")
block = source[begin:end]
head = block[: block.index("            [loop]\n")]
tail = block[block.index("            float4 _11387;"):]
c, a = re.search(r"float4 (c_\w+) = 0", head)[1], re.search(r"float (a_\w+) = 0", head)[1]
ends = "min((y1_3 + 1), (y0_4 + ((y_11 + 1) * f_11)))", "min((x1_3 + 1), (x0_4 + ((xx_1 + 1) * f_11)))"
assert ends[0] in block and ends[1] in block


def with_block(new):
    return source[:begin] + new + source[end:]


def body(way, x="x2", y="yy"):
    t = f"float4 b = extra.Load(int3({x} + SW, {y}, 0)); int bk = int(b.x);\n"
    if way == "function":
        t = f"float4 b = extra.Load(int3({x} + SW, {y}, 0));\n"
        w = "float w = lbWeight(b, k_28) * _1076_p[3].z;\n"
    elif way == "sum":
        w = "float w = (float(bk == k_28) * (1.0f - b.y) + float(bk + 1 == k_28) * b.y) * _1076_p[3].z;\n"
    else:
        w = "float w = ((bk == k_28) ? (1.0f - b.y) : ((bk + 1 == k_28) ? b.y : 0.0f)) * _1076_p[3].z;\n"
    if way == "continue":
        return t + w + f"if (w <= 0.0f) {{ continue; }}\n{a} += w; {c} += extra.Load(int3({x}, {y}, 0)) * w;\n"
    if way == "plain":
        return t + w + f"{a} += w; {c} += extra.Load(int3({x}, {y}, 0)) * w;\n"
    return t + w + f"if (w > 0.0f) {{ {a} += w; {c} += extra.Load(int3({x}, {y}, 0)) * w; }}\n"


def nested(way, attribute="[loop]", ye=ends[0], xe=ends[1], before=""):
    return (head + before + f"{attribute}\nfor (int yy = y0_4 + (y_11 * f_11); yy < {ye}; yy++)\n{{\n{attribute}\n"
            f"for (int x2 = x0_4 + (xx_1 * f_11); x2 < {xe}; x2++)\n{{\n" + body(way) + "}\n}\n" + tail)


hoist = f"int ye = {ends[0]}; int xe = {ends[1]};\n"
flat = (f"int xb = x0_4 + (xx_1 * f_11); int yb = y0_4 + (y_11 * f_11); int across = max(0, {ends[1]} - xb); int down = max(0, {ends[0]} - yb);\n"
        "int count = across * down;\n[loop]\nfor (int i = 0; i < count; i++)\n{\nint x2 = xb + i % across; int yy = yb + i / across;\n")
forms = {
    "as it is": source,
    "nothing in 65": with_block(head + tail),
    "nested, if": with_block(nested("if")),
    "nested, if, function": with_block(nested("function")),
    "nested, if, sum": with_block(nested("sum")),
    "nested, continue": with_block(nested("continue")),
    "nested, no branch": with_block(nested("plain")),
    "nested, ends before, if": with_block(nested("if", ye="ye", xe="xe", before=hoist)),
    "nested, ends before, continue": with_block(nested("continue", ye="ye", xe="xe", before=hoist)),
    "nested, ends before, no branch": with_block(nested("plain", ye="ye", xe="xe", before=hoist)),
    "nested, unmarked, ends before, if": with_block(nested("if", "", "ye", "xe", hoist)),
    "flat, if": with_block(head + flat + body("if") + "}\n" + tail),
    "flat, continue": with_block(head + flat + body("continue") + "}\n" + tail),
    "flat, no branch": with_block(head + flat + body("plain") + "}\n" + tail),
    "nested, if, no choice after": with_block(nested("if").replace(tail, f"fragColor = {c} + {a};\nreturn;\n}}\n")),
    "nested, counted from 0, if": with_block(
        head + "int wide = f_11;\n[loop]\nfor (int dy = 0; dy < wide; dy++)\n{\n[loop]\nfor (int dx = 0; dx < wide; dx++)\n{\n"
        "int yy = y0_4 + (y_11 * f_11) + dy; int x2 = x0_4 + (xx_1 * f_11) + dx;\nif (yy <= y1_3 && x2 <= x1_3)\n{\n" + body("if") + "}\n}\n}\n" + tail),
}
passed = {name: tell(name, text) for name, text in forms.items()}

# Each loop refused, one after another: the one named is given no rounds, and the rest asked again.
print("---- every loop refused, from the shader as it is")
text = source
for _ in range(12):
    ok, at = tell("so far", text)
    if ok or not at:
        break
    lines = text.split("\n")
    m = re.match(r"(\s*)for \((.*?); (.*); (.*)\)$", lines[at - 1])
    if m:
        lines[at - 1] = f"{m[1]}for ({m[2]}; false; {m[4]})"
    elif "while (" in lines[at - 1]:
        lines[at - 1] = re.sub(r"while \(.*\)", "while (false)", lines[at - 1])
    else:
        break
    text = "\n".join(lines)
