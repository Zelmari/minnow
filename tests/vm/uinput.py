"""A mouse and a keyboard for the whole session. Needs root.

Reads a line for each action and answers when it is done:
  to X Y         moves the pointer to this place, in logical pixels
  click BUTTON   left, right or middle
  wheel STEPS    turns the wheel, away from the user if positive
  key CODE...    presses and releases keys, see linux/input-event-codes.h
"""

import fcntl
import os
import struct
import sys
import time

SET_EVENT, SET_KEY, SET_AXIS = 0x40045564, 0x40045565, 0x40045566
SETUP, CREATE = 0x405C5503, 0x5501
KEYS, AXES = 1, 2
WHEEL = 8
# Without a middle button libinput waits after the others, to emulate one.
BUTTONS = {"left": 0x110, "right": 0x111, "middle": 0x112}


def device(name, keys, axes=()):
    fd = os.open("/dev/uinput", os.O_WRONLY | os.O_NONBLOCK)
    fcntl.ioctl(fd, SET_EVENT, KEYS)
    for key in keys:
        fcntl.ioctl(fd, SET_KEY, key)
    if axes:
        fcntl.ioctl(fd, SET_EVENT, AXES)
        for axis in axes:
            fcntl.ioctl(fd, SET_AXIS, axis)
    number = 2 if axes else 1
    fcntl.ioctl(fd, SETUP, struct.pack("HHHH80sI", 3, 0x5EA5, number, 1, name, 0))
    fcntl.ioctl(fd, CREATE)
    return fd


def send(fd, *events):
    for event in (*events, (0, 0, 0)):
        os.write(fd, struct.pack("llHHi", 0, 0, *event))


def move(fd, x, y):
    while x or y:
        step = [max(-100, min(100, way)) for way in (x, y)]
        x, y = x - step[0], y - step[1]
        send(fd, *((AXES, axis, way) for axis, way in enumerate(step) if way))
        time.sleep(0.002)


def press(fd, key):
    send(fd, (KEYS, key, 1))
    time.sleep(0.03)
    send(fd, (KEYS, key, 0))
    time.sleep(0.03)


mouse = device(b"minnow-test-mouse", BUTTONS.values(), (0, 1, WHEEL))
keyboard = device(b"minnow-test-keyboard", range(1, 89))
time.sleep(1.5)  # until the session has found them
print("ready", flush=True)
for line in sys.stdin:
    action, *values = line.split()
    if action == "to":
        move(mouse, -9000, 0)
        move(mouse, 0, -9000)
        # Along the top edge first: between monitors of different heights Seaside keeps
        # the pointer at the same part of the height, not at the same pixel.
        move(mouse, int(values[0]), 0)
        move(mouse, 0, int(values[1]))
    elif action == "click":
        press(mouse, BUTTONS[values[0]])
    elif action == "wheel":
        steps = int(values[0])
        for _ in range(abs(steps)):
            send(mouse, (AXES, WHEEL, 1 if steps > 0 else -1))
            time.sleep(0.03)
    elif action == "key":
        for code in values:
            press(keyboard, int(code))
    print("done", flush=True)
