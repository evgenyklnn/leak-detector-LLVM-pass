import os
import sys
import re
import subprocess

def build_one_dir():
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
    
    subprocess.run(["llvm-link"] + [f.replace(".c", ".ll") for f in c_files] + ["-o", dir.split('/')[-1] + ".bc"])
    result = subprocess.run(["opt", "-load-pass-plugin=./LeakDetector.so", "-passes=leak-detect", "-disable-output", "linked.bc"], stderr=subprocess.PIPE).stderr.decode("utf-8")
    print(result, file=output)

if __name__ == "__main__":
    build_one_dir()

# def build_recursive():
#     argc = len(sys.argv)
#     if argc == 2:
#         dir = sys.argv[1]
#     elif argc == 1:
#         dir = os.path.curdir
#     else:
#         print("Usage: run_pass.py [dir]")
#         return
    
#     c_files: list[str] = []
#     h_files: list[str] = []
#     include: set[str] = set()

#     for root, dirs, files in os.walk(dir):
#         for f in files:
#             full_path = os.path.join(root, f)
#             if re.match(".*\.h$", f):
#                 h_files.append(full_path)

#     for f in h_files:
#         include_dir = f.rsplit('/', 1)[0]
#         include.add(f"-I {include_dir}")

#     for root, dirs, files in os.walk(dir):
#         for f in files:
#             full_path = os.path.join(root, f)
#             if re.match(".*\.c$", f):
#                 c_files.append(full_path)
#                 # subprocess.run(["make", f"FILE={full_path}"])
#                 subprocess.run(["clang", "-S", "-emit-llvm", "-O0", "-g", "-fno-discard-value-names"] + list(include) + [full_path, "-o", full_path.replace('.c', '.ll')])

#     subprocess.run(["llvm-link"] + [f.replace(".c", ".ll") for f in c_files] + ["-o", "linked.bc"])
#     result = subprocess.run(["opt", "-load-pass-plugin=./LeakDetector.so", "-passes=leak-detect", "-disable-output", "linked.bc"], stderr=subprocess.PIPE).stderr.decode("utf-8")

#     output = open("pass_result.txt", "w")
#     print(result, file=output)