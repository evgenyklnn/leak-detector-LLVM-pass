#include <stdlib.h>

int main() {
    int* a;
    free(a);
    a = (int*)malloc(sizeof(int));
    a = NULL;
    a = (int*)realloc(a, sizeof(int) * 2);
    int b = 0; 
    free(a);
    a = &b;
}