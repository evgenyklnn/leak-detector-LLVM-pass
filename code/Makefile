FILE=test.c
IR=$(patsubst %.c,%.ll,$(FILE))
PASS_SOURCE=LeakDetector.cpp
PASS=$(patsubst %.cpp,%.so,$(PASS_SOURCE))

all: $(PASS)

$(IR): $(FILE)
	clang -S -emit-llvm -O0 -g -Xclang -disable-O0-optnone -fno-discard-value-names $< -o $@

$(PASS): $(PASS_SOURCE)
	clang++ -shared -fPIC -std=c++17 $< -o $@ `llvm-config --cxxflags --ldflags --system-libs --libs core analysis`

run: all $(IR)
	opt -load-pass-plugin=./$(PASS) -passes=leak-detect -disable-output $(IR)

clean:
	rm *.ll $(PASS)