"""Checks that the game does what its options say: test.py [exe] (default: build_x64/dx11_game.exe).

Takes about a minute. The game runs behind the other windows and does not take the focus. Run it on an idle PC: it measures times.
"""
import csv, os, shutil, statistics, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FOLDER = tempfile.TemporaryDirectory()  # a copy: next to the exe there can be ReShade
EXE = shutil.copy2(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "build_x64", "dx11_game.exe"), FOLDER.name)
LOG = os.path.join(FOLDER.name, "log.csv")
failed = 0


def run(options, seconds=3):
    """(frames as dicts of numbers, output). The first second is left out: the GPU load settles there."""
    done = subprocess.run([EXE, "--background", "1", "--seconds", str(seconds), "--log", LOG, *options.split()],
                          capture_output=True, text=True, timeout=seconds + 30)
    if done.returncode:
        return [], done.stdout
    with open(LOG) as file:
        rows = [{name: float(value) for name, value in row.items()} for row in csv.DictReader(file)]
    return [row for row in rows if row["start_ms"] > rows[0]["start_ms"] + 1000], done.stdout


def frame_times(rows):
    return [b["start_ms"] - a["start_ms"] for a, b in zip(rows, rows[1:])]


def check(name, value, low, high):
    global failed
    good = low <= value <= high
    failed += not good
    print("%s  %-46s %8.2f  (%g to %g)" % ("PASS" if good else "FAIL", name, value, low, high), flush=True)


def around(name, values, wanted, tolerance):
    check(name, statistics.median(values) if values else -1, wanted - tolerance, wanted + tolerance)


rows, _ = run("--vsync 0 --cpu 5")
around("cpu 5: frame time", frame_times(rows), 5, 0.2)

rows, _ = run("--vsync 0 --gpu 5")
around("gpu 5: GPU time", [row["gpu_measured_ms"] for row in rows if row["gpu_measured_ms"]], 5, 0.5)
around("gpu 5: frame time", frame_times(rows), 5, 0.6)

rows, _ = run("--vsync 1 --gpu 5")
around("vsync 1, gpu 5: GPU time", [row["gpu_measured_ms"] for row in rows if row["gpu_measured_ms"]], 5, 0.5)

rows, _ = run("--vsync 0 --cpu 3 --gpu 6")
around("cpu 3, gpu 6: frame time", frame_times(rows), 6, 0.7)

rows, _ = run("--vsync 0 --cpu 4,alternate")
times = sorted(frame_times(rows))
around("cpu 4,alternate: short frames", times[:len(times) // 2], 2, 0.2)
around("cpu 4,alternate: long frames", times[len(times) // 2:], 6, 0.2)

rows, _ = run("--vsync 0 --gpu 2,spike,4,50")
gpu = [(row["gpu_ms"], row["gpu_measured_ms"]) for row in rows if row["gpu_measured_ms"]]
around("gpu 2,spike,4: GPU time of normal frames", [measured for wanted, measured in gpu if wanted == 2], 2, 0.4)
around("gpu 2,spike,4: GPU time of the spikes", [measured for wanted, measured in gpu if wanted == 8], 8, 1.6)

rows, _ = run("--vsync 0 --cpu 4,random,0.5")
work = [row["cpu_ms"] for row in rows]
check("cpu 4,random,0.5: shortest", min(work, default=-1), 2, 2.2)
check("cpu 4,random,0.5: longest", max(work, default=-1), 5.8, 6)

rows, _ = run("--vsync 0 --fps 100")
times = sorted(frame_times(rows))
around("fps 100: frame time", times, 10, 0.05)
check("fps 100: 95 of 100 frames below", times[len(times) * 95 // 100] if times else -1, 9.9, 10.5)

rows, _ = run("--vsync 1")
shortest = statistics.median(frame_times(rows)) if rows else -1
rows, _ = run("--vsync 2")
around("vsync 2: twice the frame time of vsync 1", frame_times(rows), 2 * shortest, 0.2)

for options in ("--swap flip_sequential", "--swap discard --buffers 1", "--swap sequential --buffers 2", "--window borderless",
                "--tearing 0", "--hud 0", "--scale 1", "--aniso 1", "--camera 7"):
    rows, _ = run("--vsync 0 --cpu 5 " + options, 2)
    around(options[2:] + ": frame time", frame_times(rows), 5, 0.3)

rows, _ = run("--vsync 0 --cpu 3 --gpu 3 --waitable 1 --latency 1")
around("waitable 1, latency 1: CPU and GPU take turns", frame_times(rows), 6.4, 0.7)

rows, output = run("--cpu 5 --vsync 0 --at 1.2 --recreate 1 --at 1.5 --size 640x480 --at 1.8 --window borderless --at 2.1 --swap discard")
check("swapchain changes: all four done", output.count("--"), 4, 4)
around("swapchain changes: frame time", frame_times(rows), 5, 0.3)

rows, _ = run("--cpu 5 --vsync 0 --at 1.5 --loading 0.7")
check("loading 0.7: longest frame", max(frame_times(rows), default=-1), 690, 760)

rows, _ = run("--unfocused pause --cpu 5 --vsync 0 --at 2 --unfocused run", 4)
check("unfocused pause: no frames until second 2", len(rows), 150, 210)  # one second of frames, see run()

for options in ("--vsync 9", "--gpu abc", "--at x", "--fps", "--character test.py"):  # an error, and no message box that waits
    check(options + ": exit code", subprocess.run([EXE, "--background", "1", *options.split()], capture_output=True, cwd=HERE, timeout=20).returncode, 1, 1)

print("%d failed" % failed)
sys.exit(1 if failed else 0)
