/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#include <stdio.h>
#include <xxasm/xxasm.h>

static void report_error(const char *path, const xxasm_error *error)
{
    if (error->line)
        fprintf(stderr, "%s:%zu: %s\n", path, error->line, error->message);
    else
        fprintf(stderr, "%s: %s\n", path, error->message);
}

int main(int argc, char **argv)
{
    xxasm_options options;
    xxasm_result result = {0};
    xxasm_error error = {0};
    xx_io_device *input, *output;
    int assembled, written;

    if (argc != 3) {
        fprintf(stderr, "Usage: %s input.asm output.bin\n", argv[0]);
        return 2;
    }

    input = xx_io_file_open(argv[1], "rb");
    if (!input) {
        fprintf(stderr, "%s: cannot open input file\n", argv[1]);
        return 1;
    }

    /* Defaults to x86, 32-bit; processor and org directives override them. */
    xxasm_options_init(&options);
    assembled = xxasm_assemble_io(input, &options, &result, &error);
    if (!assembled)
        report_error(argv[1], &error);
    if (xx_io_close(input) != 0) {
        fprintf(stderr, "%s: cannot close input file\n", argv[1]);
        assembled = 0;
    }
    if (!assembled) {
        xxasm_result_free(&result);
        return 1;
    }

    /* Opening the output only now preserves it when assembly fails. */
    output = xx_io_file_open(argv[2], "wb");
    if (!output) {
        fprintf(stderr, "%s: cannot open output file\n", argv[2]);
        xxasm_result_free(&result);
        return 1;
    }

    written = xxasm_result_write(&result, output, &error);
    if (!written)
        report_error(argv[2], &error);
    if (xx_io_close(output) != 0) {
        fprintf(stderr, "%s: cannot close output file\n", argv[2]);
        written = 0;
    }
    xxasm_result_free(&result);
    return written ? 0 : 1;
}
