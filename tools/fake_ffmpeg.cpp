// Test-only encoder used by the regression sample runner. It consumes the raw
// frame stream, writes a deliberately invalid output file, then exits non-zero
// only after stdin reaches EOF. Exporter must detect that final status.
#include <cstdio>

int main(int argc, char **argv) {
    unsigned char buffer[65536];
    while (std::fread(buffer, 1, sizeof(buffer), stdin) > 0) {
    }
    if (argc > 1) {
        FILE *output = std::fopen(argv[argc - 1], "wb");
        if (output) {
            std::fwrite("partial", 1, 7, output);
            std::fclose(output);
        }
    }
    std::fprintf(stderr, "fake ffmpeg finalization failure\n");
    return 7;
}
