#!/usr/bin/env python3
"""Image regression harness for the GI refactor (docs/design/realtime-gi-roadmap.md, phase -1).

  python scripts/gi_baseline.py capture [--tag NAME]     renders the matrix and stores it as the reference NAME (default "main")
  python scripts/gi_baseline.py check   [--tag NAME]     renders the matrix again and compares it with the reference NAME
  python scripts/gi_baseline.py selfcheck                renders the matrix twice and compares : measures the run to run noise
  python scripts/gi_baseline.py list                     the stored references

The references live OUTSIDE the repository : $SHARD_GI_BASELINE_DIR, default ~/shard_gi_baselines (no spaces : the paths go through the
engine console). To regenerate a reference for an older commit, check that commit out (git worktree), build it, and run capture with
--build <its build folder>.

The matrix is world x api x pipeline (--only filters : "sponza", "vulkan", "deferred", "sponza/opengl.forward_plus"...). --baked adds
sponza_baked : Sponza with baked lightmaps, in a scratch project outside the repo (python scripts/gi_baked_project.py setup, then bake).
Limits (--max-mean default 1.0 level of 255, the phase 0 criterion) apply per picture ; a blank picture always fails.
Rendering reuses compare_frames.py, so the pictures are the ones `parity_test.sh` would produce.
"""
import argparse
import datetime
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import compare_frames as cf  # noqa: E402

SPONZA_VIEWS = [
    {"name": "camera", "view": None},     # None = the world's camera
    {"name": "atrium", "view": "-12 1.7 0 12 4 0 70"},
    {"name": "sky", "view": "0 1.7 -3 2 12 4 75"},
    {"name": "gallery", "view": "-8 7 -4 6 3 4 70"},
]
# cell name -> world file, views, project ("baked" : the scratch project of gi_baked_project.py, Sponza with baked lightmaps ; None : example_project)
WORLDS = {
    "sponza": {"world": "sponza.world", "views": SPONZA_VIEWS, "project": None},
    "sponza_baked": {"world": "sponza.world", "views": SPONZA_VIEWS, "project": "baked"},
    # SSR is off in the world : this covers the screen-space reflections (Hi-Z, colour pyramid, trace, temporal)
    # Screen-space GI model (gi.model ssgi) : trace, temporal accumulation, a-trous, upsample
    "sponza_ssgi": {"world": "sponza.world", "views": SPONZA_VIEWS, "project": None, "commands": ["gi.model ssgi"]},
    "sponza_ssr": {"world": "sponza.world", "views": SPONZA_VIEWS, "project": "ssr", "commands": ["render.ssr on maxRoughness 1 intensity 1"]},
}
SIDES = ["opengl:forward_plus", "opengl:deferred", "vulkan:forward_plus", "vulkan:deferred"]


def baseline_root():
    root = os.environ.get("SHARD_GI_BASELINE_DIR") or os.path.join(os.path.expanduser("~"), "shard_gi_baselines")
    root = os.path.abspath(root).replace("\\", "/")
    if " " in root:
        sys.exit(f"[ERROR] the reference folder cannot contain spaces (console paths) : {root} (set SHARD_GI_BASELINE_DIR)")
    if os.path.commonpath([root, ROOT.replace("\\", "/")]) == ROOT.replace("\\", "/"):
        sys.exit(f"[ERROR] the references must live outside the repository : {root}")
    return root


def git(*args):
    try:
        return subprocess.run(["git", "-C", ROOT, *args], capture_output=True, text=True, check=False).stdout.strip()
    except OSError:
        return ""


def matrix(args):
    items = []
    for wname, entry in WORLDS.items():
        world, views = entry["world"], entry["views"]
        if entry["project"] == "baked" and not args.baked:
            continue
        if entry["project"] == "ssr" and args.no_ssr:
            continue
        for side in SIDES:
            label = cf.parse_side(side, None)[2]
            key = f"{wname}/{label}"
            if args.only and not any(token in key for token in args.only):
                continue
            items.append((world, wname, side, label, views))
    if not items:
        sys.exit(f"[ERROR] --only {args.only} matches nothing ; the matrix is {[f'{w}/{s}' for w in WORLDS for s in SIDES]} (sponza_baked needs --baked)")
    return items


def project_of(args, wname):
    kind = WORLDS[wname]["project"]
    if kind == "baked":
        path = baked_project_file()
        if not os.path.isfile(path):
            sys.exit(f"[ERROR] no scratch project {path} : python scripts/gi_baked_project.py setup && python scripts/gi_baked_project.py bake")
        if not any(f.endswith(".lightmap") for f in os.listdir(os.path.join(os.path.dirname(path), "resources", "lightmaps"))):
            sys.exit(f"[ERROR] the scratch project has no baked lightmap : python scripts/gi_baked_project.py bake")
        return path
    if kind == "ssr":
        path = os.path.join(baseline_root(), "_projects", "sponza_ssr", "example_project.json").replace("\\", "/")
        if not os.path.isfile(path):
            sys.exit(f"[ERROR] no scratch project {path} : python scripts/gi_baked_project.py setup --ssr")
        return path
    return os.path.abspath(args.project)


def baked_project_file():
    return os.path.join(baseline_root(), "_projects", "sponza_baked", "example_project.json").replace("\\", "/")


def render_args(args, world, wname):
    commands = list(args.command) + list(WORLDS[wname].get("commands", []))
    return argparse.Namespace(build=os.path.abspath(args.build), project=project_of(args, wname), world=world, warmup=args.warmup,
                              width=args.width, height=args.height, seed=args.seed, timeout=args.timeout, command=commands,
                              raytrace=None, verbose=args.verbose)


def render_matrix(args, out):
    """Renders every cell of the matrix into <out>/<world>/<label>/<view>.png, returns the cells"""
    cells = matrix(args)
    start = time.time()
    for index, (world, wname, side, label, views) in enumerate(cells, 1):
        print(f"[INFO] ({index}/{len(cells)}) {wname}/{label}   [{int(time.time() - start)} s]", flush=True)
        side_tuple = cf.parse_side(side, None)
        # run_api writes <out>/<label>/<view>.png : give it the world's own folder
        cf.run_api(render_args(args, world, wname), f"{out}/{wname}", side_tuple, views)
    return cells


def write_meta(path, args):
    meta = {"date": datetime.datetime.now().isoformat(timespec="seconds"), "commit": git("rev-parse", "HEAD"),
            "dirty_files": len([l for l in git("status", "--porcelain").splitlines() if l.strip()]),
            "worktree_diff_hash": git("diff", "HEAD", "--stat").splitlines()[-1] if git("diff", "HEAD", "--stat") else "",
            "width": args.width, "height": args.height, "warmup": args.warmup, "seed": args.seed, "commands": args.command,
            "player_mtime": datetime.datetime.fromtimestamp(os.path.getmtime(cf.find_player(os.path.abspath(args.build)))).isoformat(timespec="seconds")}
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(meta, f, indent=2)


def capture(args):
    root = baseline_root()
    dest = f"{root}/{args.tag}"
    if os.path.isdir(dest) and not args.force:
        sys.exit(f"[ERROR] the reference {args.tag!r} exists ({dest}) : --force to replace it, or pick another --tag")
    scratch = f"{dest}.new"
    shutil.rmtree(scratch, ignore_errors=True)
    os.makedirs(scratch)
    render_matrix(args, scratch)
    write_meta(f"{scratch}/meta.json", args)
    shutil.rmtree(dest, ignore_errors=True)
    os.rename(scratch, dest)
    print(f"[INFO] reference {args.tag!r} stored in {dest}")


def compare_folders(args, ref_dir, new_dir, cells, title):
    diff_args = argparse.Namespace(block=16, gain=32, max_mean=args.max_mean, max_p99=args.max_p99, max_over=args.max_over, allow_blank=False)
    rows, failed = [], []
    for world, wname, side, label, views in cells:
        for view in views:
            a = f"{ref_dir}/{wname}/{label}/{view['name']}.png"
            b = f"{new_dir}/{wname}/{label}/{view['name']}.png"
            name = f"{wname}/{label}/{view['name']}"
            if not os.path.isfile(a):
                failed.append(f"{name} : no reference picture ({a})")
                continue
            if not os.path.isfile(b):
                failed.append(f"{name} : no new picture")
                continue
            metrics, reasons = cf.compare_two(a, b, "ref/" + name, "new/" + name, f"{new_dir}/{wname}/{label}", diff_args, f"diff.{view['name']}")
            rows.append((name, metrics))
            failed += [f"{name} : {r}" for r in reasons]
    print(f"\n=== {title} ===")
    print(f"{'picture':<44} {'mean':>8} {'rmse':>8} {'p99':>5} {'max':>5} {'>8':>8}")
    for name, m in rows:
        print(f"{name:<44} {m['mean_abs']:>8.3f} {m['rmse']:>8.3f} {m['p99']:>5} {m['max']:>5} {m['over']['8'] * 100:>7.2f}%")
    if rows:
        print(f"{'worst mean':<44} {max(m['mean_abs'] for _, m in rows):>8.3f}")
    with open(f"{new_dir}/report.json", "w", encoding="utf-8", newline="\n") as f:
        json.dump({"title": title, "rows": {n: {k: m[k] for k in ('mean_abs', 'rmse', 'p99', 'max', 'over')} for n, m in rows}, "failures": failed}, f, indent=2)
    return failed


def check(args):
    root = baseline_root()
    ref_dir = f"{root}/{args.tag}"
    if not os.path.isdir(ref_dir):
        sys.exit(f"[ERROR] no reference {args.tag!r} in {root} : run `capture` first")
    out = os.path.abspath(os.path.join(args.build, "gi_check")).replace("\\", "/")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    cells = render_matrix(args, out)
    failed = compare_folders(args, ref_dir, out, cells, f"check against {args.tag!r}")
    print(f"\n[INFO] pictures and difference maps : {out}")
    if failed:
        sys.exit("[GI CHECK FAILED]\n  " + "\n  ".join(failed))
    print("[GI CHECK PASSED]")


def selfcheck(args):
    out = os.path.abspath(os.path.join(args.build, "gi_selfcheck")).replace("\\", "/")
    shutil.rmtree(out, ignore_errors=True)
    first, second = f"{out}/run1", f"{out}/run2"
    os.makedirs(first)
    os.makedirs(second)
    render_matrix(args, first)
    cells = render_matrix(args, second)
    failed = compare_folders(args, first, second, cells, "run 1 against run 2 (noise floor)")
    if failed:
        sys.exit("[SELFCHECK FAILED]\n  " + "\n  ".join(failed))
    print("[SELFCHECK PASSED] the runs are repeatable within the limits")


def list_refs(args):
    root = baseline_root()
    print(f"[INFO] {root}")
    for name in sorted(os.listdir(root)) if os.path.isdir(root) else []:
        meta_path = f"{root}/{name}/meta.json"
        if os.path.isfile(meta_path):
            with open(meta_path, encoding="utf-8") as f:
                m = json.load(f)
            print(f"  {name:<16} {m.get('date')}  commit {m.get('commit', '')[:8]}  +{m.get('dirty_files')} modified file(s)  {m.get('width')}x{m.get('height')}  warm-up {m.get('warmup')}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=["capture", "check", "selfcheck", "list"])
    parser.add_argument("--tag", default="main", help="name of the reference")
    parser.add_argument("--only", action="append", default=[], help="keep the cells whose 'world/api.pipeline' contains this (repeatable)")
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--project", default=os.path.join(ROOT, "example_project", "example_project.json"))
    parser.add_argument("--width", type=int, default=640)
    parser.add_argument("--height", type=int, default=360)
    parser.add_argument("--warmup", type=int, default=900, help="frames before the captures : live DDGI needs ~800 in a Debug build")
    parser.add_argument("--seed", type=int, default=7)
    parser.add_argument("--timeout", type=int, default=3600)
    parser.add_argument("--command", action="append", default=[], help="console command run at the start of every render (repeatable)")
    parser.add_argument("--max-mean", type=float, default=1.0, help="per picture, levels of 255 (default 1 : the phase 0 criterion)")
    parser.add_argument("--max-p99", type=int, default=None)
    parser.add_argument("--max-over", type=float, default=None)
    parser.add_argument("--no-ssr", action="store_true", help="skip sponza_ssr (it needs `gi_baked_project.py setup --ssr`)")
    parser.add_argument("--baked", action="store_true", help="also render sponza_baked (the scratch project with baked lightmaps, see gi_baked_project.py)")
    parser.add_argument("--force", action="store_true", help="capture : replace an existing reference")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    {"capture": capture, "check": check, "selfcheck": selfcheck, "list": list_refs}[args.action](args)


if __name__ == "__main__":
    main()
