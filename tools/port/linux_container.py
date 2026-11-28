#!/usr/bin/env python3
"""Run a command in the Linux build container over this checkout
(tools/port/linux-release.Dockerfile; Docker or OrbStack): the release's
Linux packages (release.py) and local CI's Linux stages (ci.yml's Linux job)
both run there. x86-64 by default (emulated on Apple silicon); --arch arm64
for the linux-arm64 packages (native on Apple silicon, emulated elsewhere).

  linux_container.py [--arch amd64|arm64] [--env NAME=VALUE ...] -- COMMAND...

The checkout is mounted at /src (the working directory). $TTYD_LOCAL_DATA,
the disc images and extracted discs (tools/port/ci_link_data.py), is mounted
at its own path, so the links into it work in and out of the container.
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
IMAGE = "ttyd-port-linux"
ARCHES = ("amd64", "arm64")


def image(arch):
    """The image's name: ttyd-port-linux (x86-64, as before), ttyd-port-linux-arm64."""
    return IMAGE if arch == "amd64" else f"{IMAGE}-{arch}"


def docker():
    found = shutil.which("docker")
    if found is None:
        sys.exit("linux_container: no docker (install Docker or OrbStack)")
    return found


def build_image(arch="amd64"):
    """The image (Ubuntu's packages: apt downloads, retried as local CI's
    downloading steps are)."""
    import local_ci
    cmd = [docker(), "build", "--platform", f"linux/{arch}", "-t", image(arch),
           "-f", os.path.join(ROOT, "tools", "port", "linux-release.Dockerfile"), os.path.join(ROOT, "tools", "port")]
    if not local_ci.retrying(lambda: subprocess.run(cmd).returncode == 0, "docker build"):
        sys.exit("linux_container: the image's build failed")


def run(command, env=(), arch="amd64"):
    """The command's exit status, run in the container (built if need be)."""
    if arch not in ARCHES:
        sys.exit(f"linux_container: no {arch} container (only {', '.join(ARCHES)})")
    build_image(arch)
    args = [docker(), "run", "--rm", "--platform", f"linux/{arch}", "-v", f"{ROOT}:/src", "-w", "/src"]
    data = os.environ.get("TTYD_LOCAL_DATA")
    if data and os.path.isdir(data):
        args += ["-v", f"{data}:{data}", "-e", f"TTYD_LOCAL_DATA={data}"]
    # the host's shared dependency cache (tools/port/deps_cache) at /papercut-deps, so the builds in here
    # take their FetchContent sources and packages from it (and release.py stores what they had to download)
    # instead of downloading them all on every run; PAPERCUT_NODEPCACHE passes through
    if os.environ.get("PAPERCUT_NODEPCACHE", "") in ("", "0"):
        deps = os.environ.get("PAPERCUT_DEPS") or os.path.join(os.path.expanduser("~"), ".papercut-deps")
        os.makedirs(deps, exist_ok=True)
        args += ["-v", f"{deps}:/papercut-deps", "-e", "PAPERCUT_DEPS=/papercut-deps"]
    else:
        args += ["-e", f"PAPERCUT_NODEPCACHE={os.environ['PAPERCUT_NODEPCACHE']}"]
    for e in env:
        args += ["-e", e]
    print("$", " ".join(args + [image(arch)] + list(command)), flush=True)
    return subprocess.run(args + [image(arch)] + list(command)).returncode


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arch", choices=ARCHES, default="amd64", help="the container's architecture")
    ap.add_argument("--env", action="append", default=[], help="NAME=VALUE in the container")
    ap.add_argument("command", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    command = a.command[1:] if a.command[:1] == ["--"] else a.command
    if not command:
        ap.error("no command")
    return run(command, a.env, a.arch)


if __name__ == "__main__":
    sys.exit(main())
