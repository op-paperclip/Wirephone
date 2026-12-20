/* Minimal lprintf shim for the vendored OPL music stack on WiPhone.
 * The original PrBoom lprintf logs to console; on the embedded target we drop
 * these diagnostics. Kept as a static inline so every translation unit that
 * includes it gets a private, side-effect-free definition. */
#ifndef WIPHONE_LPRINTF_SHIM_H
#define WIPHONE_LPRINTF_SHIM_H

typedef enum {
  LO_INFO,
  LO_CONFIRM,
  LO_WARN,
  LO_ERROR,
  LO_FATAL,
  LO_DEBUG,
  LO_TABLE,
  LO_ALWAYS,
  LO_NONE,
  LO_MAX
} OutputLevels;

static inline int lprintf(OutputLevels level, const char *format, ...) {
  (void)level;
  (void)format;
  return 0;
}

#endif /* WIPHONE_LPRINTF_SHIM_H */
