FILE=test.c

all: test.ll LeakDetector.so

test.ll: $(FILE)
	clang -S -emit-llvm -O0 -Xclang -disable-O0-optnone -fno-discard-value-names $< -o test.ll

LeakDetector.so: LeakDetector.cpp
	clang++ -shared -fPIC -std=c++17 LeakDetector.cpp -o LeakDetector.so `llvm-config --cxxflags --ldflags --system-libs --libs core analysis`

run: all
	opt -load-pass-plugin=./LeakDetector.so -passes=leak-detect -disable-output test.ll

clean:
	rm test.ll LeakDetector.so