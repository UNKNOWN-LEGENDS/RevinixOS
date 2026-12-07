// args.c - prints the arguments it was started with and exits with argc,
// so the program that started it can check the count (100 = argv is broken).
#include <stdio.h>

int main(int argc, char** argv) {
    if (argc <= 4) {
        for (int i = 0; i < argc; i++)
            printf("[args] argv[%d] = \"%s\"\n", i, argv[i]);
    } else {
        printf("[args] argc = %d, argv[0] = \"%s\", argv[%d] = \"%s\"\n",
               argc, argv[0], argc - 1, argv[argc - 1]);
    }
    if (argv[argc] != 0) {
        printf("[args] argv[argc] is not NULL!\n");
        return 100;
    }
    return argc;
}