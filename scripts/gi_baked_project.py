#!/usr/bin/env python3
"""Builds the OUTSIDE-the-repo project the GI harness uses to cover the Baked model (docs/design/realtime-gi-roadmap.md, phase -1).

example_project has no baked lightmaps in a checkout (resources/lightmaps is a Git LFS folder, empty here), so Sponza renders with
probes only. This makes a scratch copy of the project where the heavy folders are Windows junctions / symlinks to the real ones
and what the bake writes (data/, the world, lightmaps/) is real files : the checkout is never touched.

  python scripts/gi_baked_project.py setup  [--dest DIR] [--force] [--ssr]   builds the scratch project (--ssr : the variant with screen-space reflections allowed)
  python scripts/gi_baked_project.py bake   [--dest DIR] [--samples N] [--texels N] [--bounces N]   bakes sponza.world in it with ShardGame, saves the world
  python scripts/gi_baked_project.py path                               prints the project file to pass to --project

DIR defaults to $SHARD_GI_BASELINE_DIR/_projects/sponza_baked (see gi_baseline.py).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import compare_frames as cf  # noqa: E402

SRC = os.path.join(ROOT, "example_project")
# copied for real : what a bake rewrites
REAL_TOP = {"data", "project.cfg", "example_project.json", "plugin-trust.json", "plugins.lock", "plugins"}
REAL_RESOURCES = {"lightmaps", "sponza.world", "probes"}


def default_dest(name="sponza_baked"):
    base = os.environ.get("SHARD_GI_BASELINE_DIR") or os.path.join(os.path.expanduser("~"), "shard_gi_baselines")
    return os.path.abspath(os.path.join(base, "_projects", name)).replace("\\", "/")


def link(target, name):
    """A directory junction on Windows (no admin needed), else a symlink"""
    if os.name == "nt":
        result = subprocess.run(["cmd", "/c", "mklink", "/J", name.replace("/", chr(92)), target.replace("/", chr(92))], capture_output=True, text=True)
        if result.returncode != 0:
            sys.exit(f"[ERROR] mklink /J failed for {name} : {result.stdout} {result.stderr}")
    else:
        os.symlink(target, name, target_is_directory=True)


def place(src, dst):
    if os.path.isdir(src):
        if os.path.basename(src) in REAL_TOP or os.path.basename(src) in REAL_RESOURCES:
            shutil.copytree(src, dst)
        else:
            link(src, dst)
    else:
        shutil.copy2(src, dst)


def setup(args):
    dest = args.dest
    if os.path.exists(dest):
        if not args.force:
            sys.exit(f"[ERROR] {dest} exists : --force to rebuild it")
        remove(dest)
    os.makedirs(dest)
    for name in os.listdir(SRC):
        if name == "resources":
            continue
        place(os.path.join(SRC, name), os.path.join(dest, name))
    os.makedirs(os.path.join(dest, "resources"))
    for name in os.listdir(os.path.join(SRC, "resources")):
        place(os.path.join(SRC, "resources", name), os.path.join(dest, "resources", name))
    if args.ssr:
        # The example project turns SSR off and runs the "low" quality preset, which forbids it : this variant allows it (screen-space reflections cell of the GI harness)
        path = f"{dest}/example_project.json"
        with open(path, encoding="utf-8") as f:
            project = json.load(f)
        project.setdefault("rendering", {})["ssr"] = True
        project["quality"] = {"preset": "high"}
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(project, f, separators=(",", ":"))
    print(f"[INFO] scratch project : {dest}/example_project.json")


def remove(path):
    """Removes a tree without following the junctions into the real project"""
    # the links this script made are exactly the directories of SRC that are not copied for real : rmdir removes a junction, never its target
    for folder, real in ((path, REAL_TOP), (os.path.join(path, "resources"), REAL_RESOURCES)):
        if os.path.isdir(folder):
            for name in os.listdir(folder):
                full = os.path.join(folder, name)
                if name not in real and name != "resources" and os.path.isdir(full):
                    try:
                        os.rmdir(full) if os.path.isdir(os.path.join(SRC, os.path.relpath(full, path))) else None
                    except OSError:
                        sys.exit(f"[ERROR] cannot unlink {full} : remove the scratch project by hand")
    shutil.rmtree(path, ignore_errors=True)


def bake(args):
    build = os.path.abspath(args.build)
    player = cf.find_player(build)
    if not player:
        sys.exit("[ERROR] no ShardGame in the build folder")
    project = f"{args.dest}/example_project.json"
    if not os.path.isfile(project):
        sys.exit(f"[ERROR] no scratch project : run setup first ({project})")
    script = f"{args.dest}/bake_commands.txt"
    # the bake is spread over frames ; world.save once it is done. Status lines are logged so the result can be checked.
    lines = ["0 timescale 0", f"2 lightmaps.bake {args.samples} {args.texels} {args.bounces}"]
    for frame in range(100, args.frames - 10, 100):
        lines.append(f"{frame} lightmaps.status")
    lines += [f"{args.frames - 6} lightmaps.status", f"{args.frames - 4} world.save"]
    with open(script, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    cmd = [player, "--project", project, "--api", args.api, "--world", "sponza.world", "--frames", str(args.frames),
           "--width", "640", "--height", "360", "--vsync", "0", "--script", script, "--seed", "7"]
    print(f"[INFO] baking ({args.samples} samples, {args.texels} texels/m, {args.bounces} bounces, {args.frames} frames max)", flush=True)
    log = f"{args.dest}/bake.log"
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        status = subprocess.run(cmd, cwd=build, env=cf.player_env(build), stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=args.timeout).returncode
    text = open(log, encoding="utf-8", errors="replace").read()
    last = [l for l in text.splitlines() if "Script @" in l and "lightmaps" in l.lower() or "baking :" in l or "no bake running" in l or "world uses" in l]
    print("\n".join(last[-6:]))
    files = os.listdir(os.path.join(args.dest, "resources", "lightmaps"))
    print(f"[INFO] exit {status}, lightmaps/: {files}   log: {log}")
    if status != 0 or not any(f.endswith(".lightmap") for f in files):
        sys.exit("[ERROR] the bake produced no lightmap file : see the log (raise --frames ?)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=["setup", "bake", "path"])
    parser.add_argument("--dest", default=None, help="default : $SHARD_GI_BASELINE_DIR/_projects/sponza_baked (sponza_ssr with --ssr)")
    parser.add_argument("--ssr", action="store_true", help="setup : the variant where screen-space reflections are allowed (project ssr on, quality high)")
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--api", default="opengl", choices=["opengl", "vulkan"])
    parser.add_argument("--samples", type=int, default=128)
    parser.add_argument("--texels", type=int, default=32)
    parser.add_argument("--bounces", type=int, default=3)
    parser.add_argument("--frames", type=int, default=3000, help="frames the bake may take")
    parser.add_argument("--timeout", type=int, default=3600)
    args = parser.parse_args()
    args.dest = (args.dest or default_dest("sponza_ssr" if args.ssr else "sponza_baked")).replace("\\", "/")
    if " " in args.dest:
        sys.exit(f"[ERROR] no spaces in {args.dest} (console paths)")
    if args.action == "path":
        print(f"{args.dest}/example_project.json")
    else:
        {"setup": setup, "bake": bake}[args.action](args)


if __name__ == "__main__":
    main()
