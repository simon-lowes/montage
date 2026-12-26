"""Temporary: the splat shader's blend written other ways."""
import sys
d = sys.argv[1]
s = open(d + "/SplatsortComp.cs_5_0.hlsl").read()
def put(name, *changes):
    t = s
    for a, b in changes:
        assert t.count(a) == 1, (name, a, t.count(a))
        t = t.replace(a, b)
    open(f"{d}/{name}.hlsl", "w").write(t)
head = "k_1 < _69.Load((tile + 1u) * 4 + 0); k_1++)"
leave = "stopped = true;\n                                                break;"
put("condition", (head, "k_1 < _69.Load((tile + 1u) * 4 + 0) && !stopped; k_1++)"), (leave, "stopped = true;\n                                                continue;"))
put("noif", ("if (st.w > 0.0f)", "if (true)"), ("float T = st.w;", "float T = abs(st.w);"), ("bool stopped = false;", "bool stopped = !(st.w > 0.0f);"),
    (head, "k_1 < _69.Load((tile + 1u) * 4 + 0) && !stopped; k_1++)"), (leave, "stopped = true;\n                                                continue;"))
put("noifbreak", ("if (st.w > 0.0f)", "if (true)"), ("float T = st.w;", "float T = abs(st.w);"), ("bool stopped = false;", "bool stopped = !(st.w > 0.0f);"),
    (head, "k_1 < _69.Load((tile + 1u) * 4 + 0) && !stopped; k_1++)"))
put("ends", ("[loop]", "uint last_1 = _69.Load((tile + 1u) * 4 + 0);\n                                        [loop]"), (head, "k_1 < last_1; k_1++)"))
