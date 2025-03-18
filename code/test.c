#include <stdlib.h>

char* global_str;
int** global_array;

struct some_struct_1 {
    int* c;
    int* d;
};

struct some_struct_2 {
    struct some_struct_1* a;
    int* b;
};

void cleanup() {
    free(global_str);
}

void* my_malloc(size_t size) {
    return malloc(size);
}

void foo(int n, int* ptr) {
    switch (n) {
        case 0:
            free(ptr);
            break;
        case 1:
            free(ptr);
            break;
        case 2:
            free(ptr);
            break;
        default:
            return; // ptr is not freed
    }
}

void bar(struct some_struct_1* ptr) {
    free(ptr);
    free(ptr->c);
}

void add_and_free(int* a, int* b) {
    if (a && b) {
        for (int i = 0; i < 10; i++) {
            b[i] += a[i];
        }
        free(a);
    } // a is not freed if b == NULL
}

int main() {
    global_str = (char*)calloc(100, sizeof(char));
    global_array = (int**)calloc(2, sizeof(int*));
    if (global_array) { // Null check
        global_array[0] = (int*)calloc(10, sizeof(int));
        global_array[1] = (int*)calloc(10, sizeof(int));
    }

    global_str = NULL; // 1. Lost access (override)
    cleanup();

    add_and_free(global_array[0], global_array[1]); // 2. global_array[0] free is not guaranteed

    free(global_array[1]);
    free(global_array); // No leak

    struct some_struct_2* struct_instance = (struct some_struct_2*)malloc(sizeof(struct some_struct_2));
    struct_instance->a = (struct some_struct_1*)malloc(sizeof(struct some_struct_1));
    struct_instance->b = (int*)my_malloc(sizeof(int)); // 3. struct_instance->b is not freed
    struct_instance->a->c = (int*)my_malloc(sizeof(int));
    struct_instance->a->d = (int*)my_malloc(sizeof(int));

    foo(100, struct_instance->a->d); // 4. struct_instance->a->d is not freed
    bar(struct_instance->a); // 5. Lost access to struct_instance->a->c
    free(struct_instance);
}