#include <stdlib.h>

int* int_mal() {
    int* ptr = (int*)malloc(sizeof(int));
    *ptr = 0;
    return ptr;
}

void int_fr(int* ptr) {
    free(ptr);
}

int main() {
    int* a = int_mal();
    *a = 100;
    int_fr(a);
    return 0;
}