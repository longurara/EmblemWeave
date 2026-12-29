#!/usr/bin/env python3
"""Build a Naga-RT WGSL override for a SPIR-V shader the main Tint cache missed.

Some NVN2 compute shaders use an unknown-format storage image (SPV_EXT_descriptor_indexing +
StorageImageReadWithoutFormat).  Tint rejects them and the plain Naga conversion rejects the unknown
image format too, so no <hash>.wgsl lands in work/shaders/cache_web and the runtime skips the dispatch
(for Fortune's Weave's auto-exposure pre-pass, hash bb2933bb746192a8, that leaves the 16x16 scene
luminance texture black and the whole battle washed out).

This helper takes the already-translated local SPIR-V cache entry, applies the same capability/format
cleanup as convert_tint.py, splits sampled images for Naga, runs spv2wgsl, and post-processes the result
the same way as the other Naga-RT overrides (transform_naga_rt.py).  It only uses local files generated
from the user's own dump; nothing game-derived is checked in.

Requires the local tooling under work/web-c2/tools (convert_tint.py, preprocess_spv.py,
transform_naga_rt.py and spv2wgsl/target/release/spv2wgsl.exe).

Usage:
  python web/c2/convert_missing_spv.py bb2933bb746192a8
  python web/c2/convert_missing_spv.py bb2933bb746192a8 --out work/shaders/cache_web/bb2933bb746192a8.wgsl
"""
import argparse
import pathlib
import subprocess
import sys
import tempfile


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("hash")
    ap.add_argument("--cache", default="work/shaders/cache_web")
    ap.add_argument("--tools", default="work/web-c2/tools")
    ap.add_argument("--out", default="")
    a = ap.parse_args()

    repo = pathlib.Path(__file__).resolve().parents[2]
    tools = (repo / a.tools).resolve() if not pathlib.Path(a.tools).is_absolute() else pathlib.Path(a.tools)
    sys.path.insert(0, str(tools))
    import convert_tint as ct
    import transform_naga_rt as tn
    from preprocess_spv import split_sampled_images

    cache = (repo / a.cache).resolve() if not pathlib.Path(a.cache).is_absolute() else pathlib.Path(a.cache)
    src = cache / (a.hash + ".spv")
    if not src.exists():
        raise SystemExit(f"missing SPIR-V cache entry: {src}")
    exe = tools / "spv2wgsl" / "target" / "release" / "spv2wgsl.exe"
    if not exe.exists():
        raise SystemExit(f"missing spv2wgsl tool: {exe}")

    cleaned = ct.clean_spv(src.read_bytes())
    split, nsplit = split_sampled_images(cleaned)
    with tempfile.TemporaryDirectory() as td:
        tmp_spv = pathlib.Path(td) / (a.hash + ".spv")
        tmp_wgsl = pathlib.Path(td) / (a.hash + ".naga.wgsl")
        tmp_spv.write_bytes(split)
        p = subprocess.run([str(exe), str(tmp_spv), str(tmp_wgsl)], capture_output=True, text=True)
        if p.returncode != 0 or not tmp_wgsl.exists():
            raise SystemExit(f"spv2wgsl failed ({p.returncode}): {(p.stderr or p.stdout).strip()[:800]}")
        raw = tmp_wgsl.read_text(encoding="utf-8")

    out, decls, unresolved = tn.transform(raw)
    out = tn.ensure_enable(tn.sanitize_nonfinite(out))
    out = out.replace("subgroupBallot()", "subgroupBallot(true)")
    lines = out.splitlines()
    body = [l for l in lines if not l.startswith("enable ") and not l.startswith("diagnostic(") and l.strip() != "// nxrt-naga-rt"]
    head = [
        "// nxrt-naga-rt",
        "enable subgroups;",
        "enable chromium_experimental_resource_table;",
        "diagnostic(off, derivative_uniformity);",
        "diagnostic(off, subgroup_uniformity);",
    ]
    final = "\n".join(head + body) + "\n"

    dst = pathlib.Path(a.out) if a.out else (cache / (a.hash + ".wgsl"))
    if not dst.is_absolute():
        dst = repo / dst
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(final, encoding="utf-8")
    print(f"wrote {dst} ({len(final)} chars, split_sampled={nsplit}, decls={decls}, unresolved={unresolved})")


if __name__ == "__main__":
    main()
