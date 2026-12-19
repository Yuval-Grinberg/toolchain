#!/usr/bin/env python3
"""Syntax-check the code samples of the USB documentation with ez80-clang.

Samples come from the Doxygen \\code blocks of usbdrvce.h, msddrvce.h and
srldrvce.h, and from the ``.. code-block:: c`` blocks of their rst pages
(and basicusb.rst).  Each is compiled with -fsyntax-only against this
tree's headers (src/<lib>), not the installed ones:

- a sample with an #include is compiled as it is (plus a main);
- any other sample is the body of a function, after #include <usbdrvce.h>,
  with `hub` (a usb_device_t parameter) and `handle()` declared.

    doc_samples.py [--cc PATH]     exit 1 if any sample fails
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

TESTS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(TESTS, "..", ".."))
HEADERS = ["src/usbdrvce/usbdrvce.h", "src/msddrvce/msddrvce.h", "src/srldrvce/srldrvce.h"]
PAGES = ["docs/libraries/usbdrvce.rst", "docs/libraries/msddrvce.rst",
         "docs/libraries/srldrvce.rst", "docs/headers/sys/basicusb.rst"]
INCLUDES = ["src/usbdrvce", "src/msddrvce", "src/srldrvce", "src/ce/include"]
BODY_PRELUDE = ("#include <usbdrvce.h>\n"
                "static void handle(usb_device_t device) { (void)device; }\n"
                "void sample(usb_device_t hub);\n"
                "void sample(usb_device_t hub) {\n(void)hub;\n")


def header_samples(path):
    """\\code ... \\endcode blocks of a header, without the comment prefix."""
    lines = open(os.path.join(ROOT, path)).read().splitlines()
    out, block, start = [], None, 0
    for n, line in enumerate(lines, 1):
        text = re.sub(r"^\s*\*\s?", "", line)
        if text.strip() == "\\code":
            block, start = [], n
        elif text.strip() == "\\endcode" and block is not None:
            out.append((f"{path}:{start}", "\n".join(block)))
            block = None
        elif block is not None:
            block.append(text)
    return out


def rst_samples(path):
    """C code-block bodies of an rst page."""
    full = os.path.join(ROOT, path)
    if not os.path.exists(full):
        return []
    lines = open(full).read().splitlines()
    out, n = [], 0
    while n < len(lines):
        if re.match(r"^\.\. code-block::\s*c\s*$", lines[n]):
            start, n, block = n + 1, n + 1, []
            while n < len(lines) and (not lines[n].strip() or lines[n].startswith((" ", "\t"))):
                block.append(lines[n])
                n += 1
            out.append((f"{path}:{start}", "\n".join(l[4:] if l.startswith("    ") else l.lstrip()
                                                    for l in block).strip()))
        else:
            n += 1
    return out


def source(sample):
    if "#include" in sample:
        return sample + "\nint main(void) { return 0; }\n"
    return BODY_PRELUDE + sample + "\n}\n"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cc", default=shutil.which("ez80-clang") or "ez80-clang")
    args = ap.parse_args()
    cedev = os.path.dirname(os.path.dirname(os.path.realpath(args.cc)))
    flags = ["-fsyntax-only", "-nostdinc", "-D__TICE__=1", "-Wall", "-Wextra", "-Werror",
             "-isystem", os.path.join(cedev, "include")]
    for inc in INCLUDES:
        flags += ["-I", os.path.join(ROOT, inc)]
    samples = [s for h in HEADERS for s in header_samples(h)] + \
              [s for p in PAGES for s in rst_samples(p)]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for where, sample in samples:
            path = os.path.join(tmp, "sample.c")
            with open(path, "w") as f:
                f.write(source(sample))
            r = subprocess.run([args.cc, *flags, path], capture_output=True, text=True)
            ok = r.returncode == 0
            failed += not ok
            print(f"{'ok  ' if ok else 'FAIL'}  {where}")
            if not ok:
                print("      " + r.stderr.strip().replace("\n", "\n      "))
    print(f"{len(samples) - failed} of {len(samples)} samples compile")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
