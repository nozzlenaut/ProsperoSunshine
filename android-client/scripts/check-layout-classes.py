#!/usr/bin/env python3
"""Reject runtime-relative CoordinatorLayout behavior names.

The manifest merger expands activity names using the code namespace, but
CoordinatorLayout expands leading dots using Context.getPackageName() (the
application ID). These differ for Prospero Remote and would make inflation fail.
"""
import pathlib
import sys
import xml.etree.ElementTree as ET

res = pathlib.Path(__file__).resolve().parents[1] / "chiaki-up/android/app/src/main/res"
app_ns = "{http://schemas.android.com/apk/res-auto}"
errors = []
for path in sorted(res.glob("layout*/*.xml")):
    for element in ET.parse(path).iter():
        name = element.get(app_ns + "layout_behavior", "")
        if name.startswith("."):
            errors.append(f"{path.name}: {name} must be a fully qualified class")
if errors:
    sys.exit("\n".join(errors))
print("All runtime CoordinatorLayout behavior references passed.")
