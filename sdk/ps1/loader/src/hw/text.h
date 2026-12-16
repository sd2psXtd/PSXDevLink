#ifndef DL_PS1_TEXT_H
#define DL_PS1_TEXT_H

#include <stdbool.h>
#include <stdint.h>

/* Polling on-screen log: a coloured status bar and a scrolling text area.
   Colours use the GPU's 24-bit 0xBBGGRR order, as dl_display_color does. */
void dl_text_init(void);
void dl_text_status(uint32_t rgb, const char *status);
/* printf subset: %s %c %u %d %x %X with optional zero padding and width. */
void dl_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

void dl_text_emitted(const char *line);
/* Optional copy of every log line (e.g. to DevLink TTY); NULL by default. */
extern void (*dl_log_copy)(const char *line);
/* GPUSTAT now, and whether writes fell back to fixed pacing. */
uint32_t dl_text_gpu_status(bool *paced);

#endif
