#!/usr/bin/env python3
"""Generate the native-build resources and miniweb JavaScript prelude."""

import argparse
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
WEB = ROOT / "web"
LICENSES = ROOT / "docs" / "licenses"


def byte_array(contents):
    return "\n".join(
        "".join(f"0x{byte:02x}," for byte in contents[offset:offset + 16])
        for offset in range(0, len(contents), 16)
    )


def notices(bwrap_license):
    components = {
        "libgit2": LICENSES / "libgit2.txt",
        "libcurl": LICENSES / "libcurl.txt",
        "OpenSSL": LICENSES / "OpenSSL.txt",
        "Marked": LICENSES / "marked.txt",
        "KaTeX": LICENSES / "katex.txt",
        "QuickJS": ROOT / "miniweb" / "third_party" / "quickjs" / "LICENSE",
        "MiniWeb dependencies": LICENSES / "miniweb-dependencies.txt",
    }
    if bwrap_license:
        components["bubblewrap"] = bwrap_license

    return b"Codex.cpp third-party licenses\n" + b"".join(
        b"\n\n" + name.encode("ascii") + b":\n" + path.read_bytes()
        for name, path in components.items()
    )


def write_output(output, source):
    output.parent.mkdir(parents=True, exist_ok=True)
    # Publish complete files so an interrupted generation can safely be retried.
    temporary = output.with_suffix(".tmp")
    temporary.write_text(source, encoding="utf-8", newline="\n")
    temporary.replace(output)


def generate_resources(output, bwrap, bwrap_license):
    assets = {
        name: WEB / name
        for name in (
            "index.html", "app.js", "style.css", "plugin.js", "markdown.js",
            "math.js", "vendor/marked.umd.js", "vendor/katex.min.js",
            "vendor/katex.css",
        )
    }
    assets.update(
        (font.relative_to(WEB).as_posix(), font)
        for font in sorted((WEB / "vendor" / "fonts").glob("*.woff2"))
    )
    assets["miniweb-computer-use/SKILL.md"] = (
        ROOT / "skills" / "miniweb-computer-use" / "SKILL.md"
    )
    assets["plugin-creator/native.h"] = ROOT / "plugin" / "native.h"
    assets.update(
        (f"plugin-creator/{name}", ROOT / "plugin" / "creator" / name)
        for name in ("SKILL.md", "plugin.cpp", "CMakeLists.txt", "client.js")
    )
    if bwrap:
        assets["bwrap"] = bwrap

    resources = {name: path.read_bytes() for name, path in assets.items()}
    resources["licenses"] = notices(bwrap_license)
    source = ['#include "codex_resources.h"\n']
    cases = []
    for index, (name, contents) in enumerate(resources.items()):
        symbol = f"resource_{index}"
        source.append(f"static const unsigned char {symbol}[] = {{\n{byte_array(contents)}\n0}};")
        cases.append(
            f'  if (name == "{name}") return '
            f'{{reinterpret_cast<const char*>({symbol}), sizeof {symbol} - 1}};'
        )
    source.extend(["\nstd::string_view codex_resource(std::string_view name) {", *cases, "  return {};", "}\n"])
    write_output(output, "\n".join(source))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("resources", "prelude"))
    parser.add_argument("output", type=Path)
    parser.add_argument("--bwrap", type=Path)
    parser.add_argument("--bwrap-license", type=Path)
    args = parser.parse_args()
    if bool(args.bwrap) != bool(args.bwrap_license):
        parser.error("--bwrap and --bwrap-license must be supplied together")
    if args.kind == "resources":
        generate_resources(args.output, args.bwrap, args.bwrap_license)
    else:
        prelude = byte_array((ROOT / "miniweb" / "src" / "prelude.js").read_bytes())
        write_output(args.output, f"extern const unsigned char codex_miniweb_prelude[] = {{\n{prelude}\n0}};\n")


if __name__ == "__main__":
    main()
