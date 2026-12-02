"""Generate the documented W1, W2 and W4 inputs and copy Phase 2 W3."""
import argparse
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[1]
SEEDS = {"W1": 43301, "W2": 43302, "W3": 433, "W4": 43304}
PHASE_CHANGE = 160


def draws(seed):
    """Fixed 32-bit LCG. Workload generation does not depend on Python random."""
    state = seed
    while True:
        state = (1664525 * state + 1013904223) & 0xFFFFFFFF
        yield state


def w1(seed):
    rng = draws(seed)
    for i in range(10):
        arrival = 2 * i + next(rng) % 3
        priority = next(rng) % 6
        if i % 2 == 0:
            bursts = (1 + next(rng) % 3, 3 + next(rng) % 6,
                      1 + next(rng) % 3, 4 + next(rng) % 6, 1 + next(rng) % 3)
        else:
            bursts = (12 + next(rng) % 17,)
        yield (i + 1, arrival, priority, *bursts)


def w2(seed):
    rng = draws(seed)
    yield (1, 0, 9, 42)
    yield (2, 0, 8, 30)
    for i in range(3, 15):
        yield (i, i - 2, next(rng) % 3, 1 + next(rng) % 4)


def w4(seed):
    rng = draws(seed)
    for i in range(8):
        yield (i + 1, 3 * i, next(rng) % 5, 1 + next(rng) % 3,
               5 + next(rng) % 6, 1 + next(rng) % 3, 3 + next(rng) % 6,
               1 + next(rng) % 3)
    for i in range(12):
        yield (9 + i, PHASE_CHANGE + 2 * i, next(rng) % 5,
               14 + next(rng) % 12, 1 + next(rng) % 3, 18 + next(rng) % 16)


def generate(destination):
    destination.mkdir(parents=True, exist_ok=True)
    desc = {
        "W1": "mixed interactive and CPU-heavy, 10 processes",
        "W2": "convoy and prolonged low-priority ready waits, 14 processes",
        "W4": f"interactive then CPU-heavy arrivals starting at tick {PHASE_CHANGE}, 20 processes",
    }
    for key, fn in (("W1", w1), ("W2", w2), ("W4", w4)):
        with (destination / f"{key}.csv").open("w", encoding="ascii", newline="\n") as stream:
            stream.write(f"# {key}: {desc[key]}; LCG seed {SEEDS[key]}\n")
            stream.write("# pid,arrival,priority,cpu[,io,cpu...]\n")
            for process in fn(SEEDS[key]):
                stream.write(",".join(map(str, process)) + "\n")
    shutil.copyfile(ROOT / "fcfs" / "workloads" / "stress_seed_433.csv", destination / "W3.csv")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", nargs="?", type=Path, default=ROOT / "workloads")
    generate(parser.parse_args().destination)
