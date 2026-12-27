#!/usr/bin/python3
import os
import sys

if sys.argv[1:] == ["--list-langs"]:
    if not os.getenv("NO_PACKS"):
        print("eng\njpn\nchi_sim\nchi_tra\nkor\nosd")
    sys.exit()
assert sys.argv[2:] == ["stdout", "-l", "jpn+eng", "tsv"]
print("level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext")
print("4\t1\t1\t1\t1\t0\t2\t2\t15\t10\t-1\t")
print("5\t1\t1\t1\t1\t1\t2\t2\t5\t10\t90.00000\t猫")
print("5\t1\t1\t1\t1\t2\t8\t2\t9\t10\t75.00000\tcat")
