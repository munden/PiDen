#!/usr/bin/env python3 -s
"""Drive a running pilotwings-pi through the PiDen remote channel (the fifo `in` in PIDEN_RUN).

    drive.py RUNDIR STEP...      steps:
      wait:SECS                  sleep
      press:BTN[+BTN]:SECS       hold buttons (a b x y lb rb back start up down left right guide) then release
      stick:LX:LY:SECS           left stick -1..1 held for SECS
      shot:FILE.bmp              ask for a 640 px preview (frame.bmp) and copy it to FILE.bmp
      quit                       send `q`
Standard library only. Used for the tests in README.md ("Testing").
"""
import os, shutil, sys, time

BITS = dict(a=1, b=2, x=4, y=8, lb=16, rb=32, back=64, start=128, up=256, down=512, left=1024, right=2048,
            lstick=4096, rstick=8192, guide=16384)


def main():
    run = sys.argv[1]
    fd = os.open(os.path.join(run, "in"), os.O_RDWR | os.O_NONBLOCK)

    def send(s):
        os.write(fd, (s + "\n").encode())

    def held(mask, lx=0.0, ly=0.0):
        send("p 0 %g %g 0 0 0 0 %d" % (lx, ly, mask))

    for step in sys.argv[2:]:
        f = step.split(":")
        if f[0] == "wait":
            time.sleep(float(f[1]))
        elif f[0] == "press":
            mask = 0
            for b in f[1].split("+"):
                mask |= BITS[b]
            held(mask)
            time.sleep(float(f[2]) if len(f) > 2 else 0.15)
            send("P 0")
            time.sleep(0.15)
        elif f[0] == "stick":
            held(0, float(f[1]), float(f[2]))
            time.sleep(float(f[3]))
            send("P 0")
        elif f[0] == "shot":
            bmp = os.path.join(run, "frame.bmp")
            try:
                os.unlink(bmp)
            except FileNotFoundError:
                pass
            send("s 640")
            for _ in range(100):
                if os.path.exists(bmp):
                    break
                time.sleep(0.05)
            time.sleep(0.1)
            shutil.copy(bmp, f[1])
        elif f[0] == "quit":
            send("q")
        else:
            sys.exit("unknown step " + step)


main()
