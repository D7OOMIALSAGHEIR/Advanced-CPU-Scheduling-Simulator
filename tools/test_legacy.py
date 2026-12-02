"""Build and run each Phase 2 harness in an isolated build directory."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess

ROOT = Path(__file__).resolve().parents[1]
EXE = ".exe" if os.name == "nt" else ""
STRICT = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
          "-Wconversion", "-Wshadow", "-O2"]


def build(cc, module, output, includes, sources, strict=False):
    flags = STRICT if strict else ["-std=c11", "-Wall", "-Wextra", "-g"]
    argv = cc + flags + [f"-I{include}" for include in includes]
    argv += [*sources, "-o", str(output)]
    print(subprocess.list2cmdline(argv), flush=True)
    subprocess.run(argv, cwd=ROOT / module, check=True)


def run(path, cwd):
    print(f"Running {path.name}", flush=True)
    subprocess.run([str(path)], cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    cc = shlex.split(args.cc)
    scratch = ROOT / "build" / "legacy"
    fcfs = scratch / "fcfs"
    for dirname in ("build", "workloads", "evidence"):
        (fcfs / dirname).mkdir(parents=True, exist_ok=True)
    core = ["src/fcfs.c", "src/simulation.c", "src/workload.c", "src/results.c"]
    cli = fcfs / "build" / f"fcfs{EXE}"
    tests = fcfs / "build" / f"test_fcfs{EXE}"
    adapter = fcfs / "build" / f"test_team_adapter{EXE}"
    build(cc, "fcfs", cli, ["include"], [*core, "src/main.c"], strict=True)
    build(cc, "fcfs", tests, ["include"], [*core, "tests/test_fcfs.c"], strict=True)
    run(tests, fcfs)
    build(cc, "fcfs", adapter, ["include", "integration", "integration/observed_headers"],
          ["src/fcfs.c", "integration/team_fcfs.c", "tests/test_team_adapter.c"], strict=True)
    run(adapter, fcfs)
    for module, test, sources in (
        ("priority", "test_priority", ["src/priority.c"]),
        ("round_robin", "test_rr", ["src/rr.c"]),
        ("sjf_srtf", "test_schedulers", ["src/sjf.c", "src/srtf.c"]),
    ):
        binary = scratch / (test + EXE)
        build(cc, module, binary, ["include"], [*sources, f"tests/{test}.c"])
        run(binary, scratch)
    print("All Phase 2 harnesses passed.")


if __name__ == "__main__":
    main()
