#include <stdlib.h>

int main() {
    int* a = (int*)malloc(sizeof(int));
    free(a);
    a = (int*)malloc(sizeof(int));
    *a = 1;
    a = (int*)realloc(a, sizeof(int) * 2);
    int b = 0; 
    free(a);
    a = &b;
    // free(a);
}