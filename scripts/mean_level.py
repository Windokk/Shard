#!/usr/bin/env python3
"""mean_level.py picture.png [...] : the mean and the brightest level (0-255) of each picture, over the three channels. A quick number for a "this room must stay dark" check."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compare_frames as cf

for path in sys.argv[1:]:
    width, height, rgb = cf.read_picture(path)
    print(f"{os.path.basename(path)} : mean {sum(rgb) / len(rgb):.2f}  max {max(rgb)}")
