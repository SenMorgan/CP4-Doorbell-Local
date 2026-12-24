/* Prints the discovery document for the golden files (make golden). */
#include <stdio.h>
#include <string.h>

#include "contract.h"

int main(int argc, char **argv) {
    static char b[16384];
    int with_upload = !(argc > 1 && !strcmp(argv[1], "--no-upload"));
    if (discovery_build(b, sizeof b, SERIAL_PLACEHOLDER, with_upload) < 0) return 1;
    puts(b);
    return 0;
}
