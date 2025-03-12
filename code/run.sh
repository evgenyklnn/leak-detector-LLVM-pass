clang -S -emit-llvm -O0 -Xclang -disable-O0-optnone -fno-discard-value-names test.c -o test.ll
clang++ -shared -fPIC -g -O1 LeakDetector.cpp -o LeakDetector.so `llvm-config --cxxflags --ldflags --system-libs --libs core`
opt -load-pass-plugin=./LeakDetector.so -passes=leak-detect -disable-output test.ll