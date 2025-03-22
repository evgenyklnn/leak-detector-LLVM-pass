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
    c_files: list[str] = []

    output = open("pass_result.txt", "w")
    
    for f in files:
        full_path = os.path.join(dir, f)
        if re.match(".*\.c$", f):
            c_files.append(full_path)
            subprocess.run(["make", f"FILE={full_path}"])

    subprocess.run(["llvm-link"] + [f.replace(".c", ".ll") for f in c_files] + ["-o", "linked.bc"])
    result = subprocess.run(["opt", "-load-pass-plugin=./LeakDetector.so", "-passes=leak-detect", "-disable-output", "linked.bc"], stderr=subprocess.PIPE).stderr.decode("utf-8")
    print(result, file=output)

if __name__ == "__main__":
    main()