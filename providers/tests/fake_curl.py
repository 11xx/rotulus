#!/usr/bin/python3
import sys

assert sys.argv[1:6] == ["-q", "--proto", "=https", "--proto-redir", "=https"]
assert sys.argv[-1].startswith("https://")
sys.stdout.buffer.write(bytes(7798730))
