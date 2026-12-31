#!/usr/bin/env python3
"""Audit Android string resources for missing translations and formatting errors.

Checks every app/src/main/res/values-*/strings.xml against
app/src/main/res/values/strings.xml and verifies that all translated locales
are registered in localeOverride_values in app/src/main/res/values/arrays.xml.
"""

import os
import re
import sys
import xml.etree.ElementTree as ET

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES_DIR = os.path.join(REPO_ROOT, "app", "src", "main", "res")
BASE_STRINGS = os.path.join(RES_DIR, "values", "strings.xml")
ARRAYS_XML = os.path.join(RES_DIR, "values", "arrays.xml")

FMT_RE = re.compile(r"%(?:\d+\$)?[-#+ 0,(]*\d*(?:\.\d+)?[a-zA-Z%]")
TAG_RE = re.compile(r"<(/?)([a-zA-Z0-9]+)([^>]*)>")
ESC_TAG_RE = re.compile(r"&lt;/?[a-zA-Z][^&]*&gt;")
VALID_ESCAPES = {"n", "t", "'", '"', "\\", "u", "?", "@"}
GITHUB_ACTIONS = os.environ.get("GITHUB_ACTIONS") == "true"


def emit_error(rel_path, message):
    if GITHUB_ACTIONS:
        print(f"::error file={rel_path}::{message}")
    print(f"ERROR [{rel_path}]: {message}", file=sys.stderr)


def parse_strings(path):
    tree = ET.parse(path)
    root = tree.getroot()
    strings = {}
    duplicates = []
    root_text_issues = []

    if root.text and root.text.strip():
        root_text_issues.append(f"Stray text inside <resources>: {root.text.strip()!r}")

    for elem in root:
        if elem.tail and elem.tail.strip():
            root_text_issues.append(
                f"Stray text after '{elem.attrib.get('name', elem.tag)}': {elem.tail.strip()!r}"
            )
        if elem.tag != "string":
            continue
        name = elem.attrib.get("name")
        if not name:
            root_text_issues.append("Found <string> without a name attribute")
            continue
        if name in strings:
            duplicates.append(name)
        raw = ET.tostring(elem, encoding="unicode")
        m = re.match(r"<string[^>]*>(.*)</string>", raw, re.S)
        val = m.group(1) if m else ""
        translatable = elem.attrib.get("translatable", "true").lower() != "false"
        strings[name] = (val, translatable)

    return strings, duplicates, root_text_issues


def format_specifiers(text):
    return sorted(m.group(0) for m in FMT_RE.finditer(text) if m.group(0) != "%%")


def has_unescaped_apostrophe(raw_inner):
    s = raw_inner.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        return False
    i = 0
    while i < len(raw_inner):
        ch = raw_inner[i]
        if ch == "\\":
            i += 2
            continue
        if ch == "'":
            return True
        i += 1
    return False


def find_bad_escapes(raw_inner):
    bad = []
    i = 0
    while i < len(raw_inner):
        if raw_inner[i] == "\\":
            if i + 1 >= len(raw_inner):
                bad.append("trailing backslash")
                i += 1
            else:
                nxt = raw_inner[i + 1]
                if nxt not in VALID_ESCAPES:
                    bad.append(f"\\{nxt}")
                i += 2
        else:
            i += 1
    return bad


def locale_dir_to_override_code(locale_dir):
    # values-ar-rSA -> ar_SA, values-fr -> fr
    code = locale_dir[len("values-"):]
    return re.sub(r"-r([A-Z]{2})$", r"_\1", code)


def load_locale_override_values():
    tree = ET.parse(ARRAYS_XML)
    root = tree.getroot()
    for arr in root.findall("string-array"):
        if arr.attrib.get("name") == "localeOverride_values":
            return [item.text or "" for item in arr.findall("item")]
    return []


def main():
    failures = 0

    try:
        base_all, base_dups, base_root_issues = parse_strings(BASE_STRINGS)
    except ET.ParseError as exc:
        emit_error("app/src/main/res/values/strings.xml", f"XML parse error: {exc}")
        return 1

    base_rel = "app/src/main/res/values/strings.xml"
    for issue in base_root_issues:
        emit_error(base_rel, issue)
        failures += 1
    for dup in base_dups:
        emit_error(base_rel, f"Duplicate string key '{dup}'")
        failures += 1

    base_trans = {k: v for k, (v, translatable) in base_all.items() if translatable}
    locale_overrides = set(load_locale_override_values())

    locale_dirs = sorted(
        d
        for d in os.listdir(RES_DIR)
        if d.startswith("values-") and os.path.isdir(os.path.join(RES_DIR, d))
    )

    print(f"Base strings: {len(base_trans)} translatable keys across {len(locale_dirs)} locales")

    for locale_dir in locale_dirs:
        rel_path = f"app/src/main/res/{locale_dir}/strings.xml"
        full_path = os.path.join(RES_DIR, locale_dir, "strings.xml")

        override_code = locale_dir_to_override_code(locale_dir)
        if override_code not in locale_overrides:
            emit_error(
                "app/src/main/res/values/arrays.xml",
                f"Locale '{override_code}' (for {locale_dir}) is missing from localeOverride_values",
            )
            failures += 1

        if not os.path.exists(full_path):
            emit_error(rel_path, "Missing strings.xml file")
            failures += 1
            continue

        try:
            loc_all, loc_dups, loc_root_issues = parse_strings(full_path)
        except ET.ParseError as exc:
            emit_error(rel_path, f"XML parse error: {exc}")
            failures += 1
            continue

        loc_failures = 0

        for issue in loc_root_issues:
            emit_error(rel_path, issue)
            loc_failures += 1

        for dup in loc_dups:
            emit_error(rel_path, f"Duplicate string key '{dup}'")
            loc_failures += 1

        missing = [k for k in base_trans if k not in loc_all]
        extra = [k for k in loc_all if k not in base_trans]

        if missing:
            preview = ", ".join(missing[:10])
            more = f" (+{len(missing) - 10} more)" if len(missing) > 10 else ""
            emit_error(rel_path, f"Missing {len(missing)} translation(s): {preview}{more}")
            loc_failures += len(missing)

        if extra:
            preview = ", ".join(extra[:10])
            more = f" (+{len(extra) - 10} more)" if len(extra) > 10 else ""
            emit_error(rel_path, f"Obsolete/extra {len(extra)} key(s) not in base strings.xml: {preview}{more}")
            loc_failures += len(extra)

        for key, base_val in base_trans.items():
            if key not in loc_all:
                continue
            loc_val, _ = loc_all[key]

            if loc_val.strip() == "":
                emit_error(rel_path, f"Empty translation for '{key}'")
                loc_failures += 1
                continue

            base_fmts = format_specifiers(base_val)
            loc_fmts = format_specifiers(loc_val)
            if base_fmts != loc_fmts:
                emit_error(
                    rel_path,
                    f"Format specifier mismatch in '{key}': expected {base_fmts}, got {loc_fmts}",
                )
                loc_failures += 1

            if base_val.count("%%") != loc_val.count("%%"):
                emit_error(
                    rel_path,
                    f"Literal '%%' count mismatch in '{key}': expected {base_val.count('%%')}, got {loc_val.count('%%')}",
                )
                loc_failures += 1

            if ESC_TAG_RE.search(loc_val) and not ESC_TAG_RE.search(base_val):
                emit_error(rel_path, f"Escaped HTML tag found in '{key}'")
                loc_failures += 1

            base_tags = [m.group(0) for m in TAG_RE.finditer(base_val)]
            loc_tags = [m.group(0) for m in TAG_RE.finditer(loc_val)]
            if base_tags != loc_tags:
                emit_error(
                    rel_path,
                    f"Inline HTML tags mismatch in '{key}': expected {base_tags}, got {loc_tags}",
                )
                loc_failures += 1

            if has_unescaped_apostrophe(loc_val):
                emit_error(rel_path, f"Unescaped apostrophe in '{key}'")
                loc_failures += 1

            bad_esc = find_bad_escapes(loc_val)
            if bad_esc:
                emit_error(rel_path, f"Invalid escape(s) {bad_esc} in '{key}'")
                loc_failures += 1

        if loc_failures == 0:
            print(f"  [OK] {locale_dir} ({len(loc_all)}/{len(base_trans)})")
        else:
            print(f"  [FAIL] {locale_dir} ({loc_failures} issue(s))")
            failures += loc_failures

    if failures > 0:
        print(f"\nTranslation check FAILED with {failures} total issue(s).", file=sys.stderr)
        return 1

    print(f"\nTranslation check PASSED: all {len(locale_dirs)} locales have {len(base_trans)}/{len(base_trans)} valid translations.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
