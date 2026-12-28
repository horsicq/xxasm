/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#include <xxasm/xxasm.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <ctype.h>

static void usage(void)
{
    puts("xxasm - pure C flat binary assembler\n"
         "Usage: xxasm [options] input.asm -o output.bin\n"
         "  -p, --processor NAME   Select a processor from --list-processors\n"
         "  --list-processors      Print accepted processor names\n"
         "  --org ADDRESS          Default origin (decimal or 0x hex)\n"
         "  --undocumented         Enable supported undocumented opcodes (default)\n"
         "  --no-undocumented      Disable catalog-gated undocumented opcodes\n"
         "  --encoding shortest|longest\n"
         "  --ia64-dependency-error Treat explicit IA-64 dependencies as errors\n"
         "  --hex                  Print hexadecimal bytes to stdout\n"
         "  --version              Print version\n"
         "Source directives can override processor, origin and encoding.");
    if (xxasm_has_ia64()) puts("IA-64: .explicit warns about dependencies; .auto inserts supported stops.");
}

static int processor(const char *name, xxasm_options *options)
{
    return xxasm_options_set_processor(options, name);
}

static void list_processors(void)
{
    size_t index;
    const char *name, *description;
    for (index = 0; (name = xxasm_processor_name(index, &description)) != NULL; ++index)
        printf("  %-18s %s\n", name, description ? description : "(no description)");
}

static void diagnostic(const xxasm_diagnostic *message, void *user)
{
    fprintf(stderr, "%s:%zu: %s: %s\n", (const char *)user, message->line,
            message->severity == XXASM_DIAGNOSTIC_ERROR ? "error" : "warning", message->message);
}

int main(int argc, char **argv)
{
    xxasm_options options;
    xxasm_result result;
    xxasm_error error;
    xx_io_device *input, *output;
    const char *input_name = NULL, *output_name = NULL;
    int index, hex = 0, ok, close_ok;
    xxasm_options_init(&options);
    for (index = 1; index < argc; ++index) {
        const char *arg = argv[index];
        if (!strcmp(arg, "-h") || !strcmp(arg, "--help")) { usage(); return 0; }
        if (!strcmp(arg, "--version")) { puts(xxasm_version_string()); return 0; }
        if (!strcmp(arg, "--ia64-dependency-error")) { options.flags |= XXASM_FLAG_IA64_DEPENDENCY_ERROR; continue; }
        if (!strcmp(arg, "--hex")) { hex = 1; continue; }
        if (!strcmp(arg, "--undocumented")) { options.flags &= ~XXASM_FLAG_NO_UNDOCUMENTED; continue; }
        if (!strcmp(arg, "--no-undocumented")) { options.flags |= XXASM_FLAG_NO_UNDOCUMENTED; continue; }
        if (!strcmp(arg, "--list-processors")) { list_processors(); return 0; }
        if (!strcmp(arg, "-o") || !strcmp(arg, "--output")) {
            if (++index == argc || output_name) goto arguments;
            output_name = argv[index];
        } else if (!strcmp(arg, "-p") || !strcmp(arg, "--processor")) {
            if (++index == argc || !processor(argv[index], &options)) goto arguments;
        } else if (!strcmp(arg, "--org")) {
            char *end;
            const char *address;
            int base;
            unsigned long long value;
            if (++index == argc) goto arguments;
            address = argv[index];
            while (isspace((unsigned char)*address)) ++address;
            if (*address == '+') ++address;
            if (*address < '0' || *address > '9') goto arguments;
            base = address[0] == '0' && (address[1] == 'x' || address[1] == 'X') ? 16 : 10;
            errno = 0;
            value = strtoull(address, &end, base);
            if (errno || end == address || *end || value > UINT64_MAX) goto arguments;
            options.origin = (uint64_t)value;
        } else if (!strcmp(arg, "--encoding")) {
            if (++index == argc) goto arguments;
            if (!strcmp(argv[index], "shortest")) options.encoding = XXASM_ENCODING_SHORTEST;
            else if (!strcmp(argv[index], "longest")) options.encoding = XXASM_ENCODING_LONGEST;
            else goto arguments;
        } else {
            if (*arg == '-' || input_name) goto arguments;
            input_name = arg;
        }
    }
    if (!input_name || (!output_name && !hex)) goto arguments;
    input = xx_io_file_open(input_name, "rb");
    if (!input) { fprintf(stderr, "Cannot open input: %s\n", input_name); return 1; }
    ok = xxasm_assemble_io_with_diagnostics(input, &options, &result, &error, diagnostic, (void *)input_name);
    close_ok = xx_io_close(input) == 0;
    if (!ok) {
        fprintf(stderr, "%s:%zu: %s\n", input_name, error.line, error.message);
        return 1;
    }
    if (!close_ok) { fprintf(stderr, "Input close failed\n"); xxasm_result_free(&result); return 1; }
    if (output_name) {
        /* Assembly is complete before the output is opened. Syntax errors leave
         * an existing destination intact; no executable headers are generated. */
        output = xx_io_file_open(output_name, "wb");
        if (!output) { fprintf(stderr, "Cannot open output: %s\n", output_name); xxasm_result_free(&result); return 1; }
        ok = xxasm_result_write(&result, output, &error);
        close_ok = xx_io_close(output) == 0;
        if (!ok || !close_ok) {
            fprintf(stderr, "%s\n", ok ? "Output close failed" : error.message);
            xxasm_result_free(&result);
            return 1;
        }
    }
    if (hex) {
        size_t offset;
        for (offset = 0; offset < result.size; ++offset) printf("%s%02X", offset ? " " : "", result.data[offset]);
        putchar('\n');
        if (fflush(stdout) != 0 || ferror(stdout)) {
            fprintf(stderr, "Hex output write failed\n");
            xxasm_result_free(&result);
            return 1;
        }
    }
    xxasm_result_free(&result);
    return 0;
arguments:
    fprintf(stderr, "Invalid arguments. Use --help.\n");
    return 2;
}
