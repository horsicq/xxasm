/* Copyright (c) 2026 hors<horsicq@gmail.com> */
#include "xxasm_internal.h"
#if XXASM_ENABLE_SH
int xc_encode_sh(xc_context *ctx, const char *word, const char *text) { (void)word; (void)text; return xc_error(ctx, "todo"); }
int xc_sh_processor_valid(xc_context *ctx) { return 1; }
#else
int xc_encode_sh(xc_context *ctx, const char *word, const char *text) { (void)word; (void)text; return xc_error(ctx, "SuperH support is disabled in this xxasm build"); }
int xc_sh_processor_valid(xc_context *ctx) { return xc_error(ctx, "SuperH support is disabled in this xxasm build"); }
#endif
