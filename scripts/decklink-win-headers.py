#!/usr/bin/env python3
# Montage — writes third_party/decklink/win/: the DeckLink SDK 12.0 interfaces as Windows declares them, from the
# Linux headers in third_party/decklink/linux/ (Blackmagic's header licence, which allows derivative works). The SDK
# generates all three platforms' headers from one description, so each interface has the same methods in the same
# order; Windows differs in its types: BOOL for bool, BSTR for strings, Windows' own IUnknown and GUIDs, and the
# iterator made by COM (CoCreateInstance of CLSID_CDeckLinkIterator, the SDK's coclass ids below) instead of an exported
# function. Nothing here is compiled with MIDL, so the Windows build needs no IDL compiler.
#
#   scripts/decklink-win-headers.py third_party/decklink/linux third_party/decklink/win
#   scripts/decklink-win-headers.py --check <idl folder> third_party/decklink/win   (each interface's methods against
#                                                                                   the SDK's IDL, in order)
import os
import re
import sys

HEADERS = ["DeckLinkAPI.h", "DeckLinkAPIConfiguration.h", "DeckLinkAPIDeckControl.h", "DeckLinkAPIDiscovery.h",
           "DeckLinkAPIModes.h", "DeckLinkAPITypes.h", "DeckLinkAPIVersion.h"]

# The SDK 12.0 IDL's coclasses (DeckLinkAPI.idl).
CLSIDS = [("CDeckLinkIterator", "BA6C6F44-6DA5-4DCE-94AA-EE2D1372A676"),
          ("CDeckLinkAPIInformation", "263CA19F-ED09-482E-9F9D-84005783A237"),
          ("CDeckLinkGLScreenPreviewHelper", "F63E77C7-B655-4A4A-9AD0-3CA85D394343"),
          ("CDeckLinkVideoConversion", "7DBBBB11-5B7B-467D-AEA4-CEA468FD368C"),
          ("CDeckLinkDiscovery", "22FBFC33-8D07-495C-A5BF-DAB5EA9B82DB"),
          ("CDeckLinkVideoFrameAncillaryPackets", "F891AD29-D0C2-46E9-A926-4E2D0DD8CFAD")]


def guid(text):
    p = text.split("-")
    tail = p[3] + p[4]
    data4 = ", ".join("0x" + tail[i:i + 2] for i in range(0, 16, 2))
    return "{0x%s, 0x%s, 0x%s, {%s}}" % (p[0], p[1], p[2], data4)


def convert(name, text):
    out = text
    # Windows' own COM declarations in place of LinuxCOM.h.
    out = out.replace('#include "LinuxCOM.h"', "#include <windows.h>\n#include <unknwn.h>\n#include <oleauto.h>")
    # Interface ids as Windows GUIDs.
    out = re.sub(r"BMD_CONST REFIID (\w+)(\s*)= /\* ([0-9A-F-]{36}) \*/ \{[^}]*\};",
                 lambda m: "BMD_CONST IID %s%s= %s;" % (m.group(1), m.group(2), guid(m.group(3))), out)
    out = out.replace("#define BMD_CONST __declspec(selectany) static const", "#define BMD_CONST static const")
    # BOOL and BSTR, as the IDL has them.
    out = re.sub(r"\bconst char\s*\*\*", "BSTR*", out)
    out = re.sub(r"\bconst char\s*\*", "BSTR", out)
    out = re.sub(r"\bbool\b", "BOOL", out)
    # COM's calling convention on each method.
    out = re.sub(r"virtual (\w+\*?) (\w+) \(", r"virtual \1 STDMETHODCALLTYPE \2 (", out)
    # No destructors: Linux's headers give each interface a virtual one, which takes a place in its method table, and
    # the interfaces of Windows' driver, made from the IDL, have none (every method after it would be another's).
    out = re.sub(r"\n(?:protected|private|public):\n    virtual ~\w+ \(\) \{\}[^\n]*(?=\n\};)", "", out)
    out = re.sub(r"\n+(?=\n\};)", "", out)
    # The objects COM makes, in place of the Linux library's functions.
    out = re.sub(r'extern "C" \{.*?\n\}\n', lambda m: "", out, flags=re.S)
    if name == "DeckLinkAPI.h":
        ids = "\n".join("BMD_CONST CLSID CLSID_%s = %s;" % (c, guid(u)) for c, u in CLSIDS)
        out = out.replace("#endif /* defined(__cplusplus) */\n#endif /* defined(BMD_DECKLINKAPI_H) */",
                          "// The SDK's coclasses (CoCreateInstance(CLSID_CDeckLinkIterator, ..., IID_IDeckLinkIterator, ...)).\n" +
                          ids + "\n\n#endif /* defined(__cplusplus) */\n#endif /* defined(BMD_DECKLINKAPI_H) */")
    banner = ("/* Montage: written by scripts/decklink-win-headers.py from the Linux header of the same name (the SDK's types\n"
              " * as Windows declares them: BOOL, BSTR, GUIDs, STDMETHODCALLTYPE, no destructors). Do not edit; run the script again. */\n")
    return banner + out


def interfaces_h(text):
    out = {}
    for m in re.finditer(r"class BMD_PUBLIC (\w+) : public \w+\s*\{(.*?)\n\};", text, re.S):
        out[m.group(1)] = re.findall(r"virtual [\w\*]+ (?:STDMETHODCALLTYPE )?(\w+) \(", m.group(2))
    return out


def interfaces_idl(text):
    out = {}
    for m in re.finditer(r"\]\s*interface (\w+) : \w+\s*\{(.*?)\n\};", text, re.S):
        out[m.group(1)] = re.findall(r"^\s*[\w\*][\w\* ]*?\s(\w+) ?\(", m.group(2), re.M)
    return out


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--check":
        idl = {}
        for f in os.listdir(sys.argv[2]):
            if f.endswith(".idl"):
                idl.update(interfaces_idl(open(os.path.join(sys.argv[2], f), encoding="utf-8", errors="replace").read()))
        bad = 0
        for f in HEADERS:
            for name in re.findall(r"virtual ~(\w+)", open(os.path.join(sys.argv[3], f), encoding="utf-8").read()):
                print("%s: %s has a destructor in its method table" % (f, name))
                bad += 1
            for name, methods in interfaces_h(open(os.path.join(sys.argv[3], f), encoding="utf-8").read()).items():
                if name not in idl:
                    print("%s: %s not in the IDL" % (f, name))
                    bad += 1
                elif idl[name] != methods:
                    print("%s: %s differs\n  IDL: %s\n  .h:  %s" % (f, name, idl[name], methods))
                    bad += 1
        print("%d differences" % bad)
        return 1 if bad else 0
    if len(sys.argv) != 3:
        print(__doc__ or "usage: decklink-win-headers.py <linux dir> <win dir>", file=sys.stderr)
        return 2
    os.makedirs(sys.argv[2], exist_ok=True)
    for f in HEADERS:
        text = open(os.path.join(sys.argv[1], f), encoding="utf-8").read()
        with open(os.path.join(sys.argv[2], f), "w", encoding="utf-8", newline="\n") as w:
            w.write(convert(f, text))
    return 0


if __name__ == "__main__":
    sys.exit(main())
