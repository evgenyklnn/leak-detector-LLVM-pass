import os
import sys
import re
import subprocess

def main():
    argc = len(sys.argv)
    if argc == 2:
        dir = sys.argv[1]
    elif argc == 1:
        dir = os.path.curdir
    else:
        print("Usage: run_pass.py [dir]")
        return

    files = [f for f in os.listdir(dir) if os.path.isfile(os.path.join(dir, f))]

    output = open("pass_result.txt", "w")
    
    for f in files:
        full_path = os.path.join(dir, f)
        if re.match(".*\.c$", f):
            result = subprocess.run(["make", "run", f"FILE={full_path}"], stderr=subprocess.PIPE)
            print(f"File: {f}", file=output, end='')
            print(result.stderr.decode("utf-8"), file=output)
            subprocess.run(["rm", full_path.replace(".c", ".ll")])

if __name__ == "__main__":
    main()