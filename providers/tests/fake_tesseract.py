#!/usr/bin/python3
"""Finds a word in each gray bar of a picture on standard input. The word is the shade of the bar."""
import os
import sys

if sys.argv[1:] == ["--list-langs"]:
    if not os.getenv("NO_PACKS"):
        print("eng\njpn\nchi_sim\nchi_tra\nkor\nosd")
    sys.exit()
assert sys.argv[1:] == ["-", "stdout", "-l", "jpn+eng", "tsv"] and os.environ["OMP_THREAD_LIMIT"] == "1"
print("chatter", file=sys.stderr)
kind, size, depth, pixels = sys.stdin.buffer.read().split(b"\n", 3)
width, height = map(int, size.split())
assert (kind, depth, len(pixels)) == (b"P5", b"255", width * height)
print("level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext")
if height == 16:
    print("4\t1\t1\t1\t1\t0\t2\t2\t15\t10\t-1\t")
    print("5\t1\t1\t1\t1\t1\t2\t2\t5\t10\t90.00000\t猫")
    print("5\t1\t1\t1\t1\t2\t8\t2\t9\t10\t75.00000\tcat")
    print("4\t1\t1\t1\t2\t0\t2\t12\t9\t1\t-1\t")
    print("5\t1\t1\t1\t2\t1\t2\t12\t9\t1\t95.00000\t ")
    # Another line: three characters that belong together, a full stop, a Latin word and a Korean pair.
    print("4\t1\t1\t1\t2\t0\t2\t13\t28\t3\t-1\t")
    for i, word in enumerate(["今日", "は", "。", "a", "가", "나"]):
        print(f"5\t1\t1\t1\t2\t{i + 1}\t{2 + 4 * i}\t13\t4\t3\t75.00000\t{word}")
    sys.exit()
column = pixels[width // 2 :: width]
top = 0
for y in range(1, height + 1):
    if y == height or column[y] != column[top]:
        if column[top] != 255:
            print(f"4\t1\t1\t1\t1\t0\t4\t{top}\t{width - 8}\t{y - top}\t-1\t")
            print(f"5\t1\t1\t1\t1\t1\t4\t{top}\t{width - 8}\t{y - top}\t90.0\tb{column[top]}")
        top = y
