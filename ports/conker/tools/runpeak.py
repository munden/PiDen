#!/usr/bin/env python3
"""runpeak.py LABEL CMD...  runs CMD, then prints "LABEL: wall seconds, peak RSS of the biggest single child (MB)".

The peak is the largest resident set of any one process the command started (getrusage RUSAGE_CHILDREN), which is
what limits a build on a small machine; the sum over the -j parallel jobs is roughly that times the job count."""
import resource, subprocess, sys, time
label, cmd = sys.argv[1], sys.argv[2:]
t0 = time.time()
rc = subprocess.call(cmd)
dt = time.time() - t0
peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1024.0
print("[time] %s: %.0f s wall, largest single process %.0f MB resident" % (label, dt, peak), flush=True)
sys.exit(rc)
