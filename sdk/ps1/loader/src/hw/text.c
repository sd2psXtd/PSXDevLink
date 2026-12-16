/* On-screen log: a status bar plus a scrolling text area, drawn with
   CPU-to-VRAM row uploads. Designed for a cold GPU at mid-boot: the bring-up
   is write-only and GP0 words are never dropped (docs/hardware-notes.md). */
#include "text.h"
#include "regs.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>


/* TVs and grabbers crop the outer lines: keep text inside a safe area. */
enum {
    WIDTH = 320, CELL_W = 6, CELL_H = 9, LEFT = 8, SAFE_TOP = 16, SAFE_BOTTOM = 232,
    COLUMNS = (WIDTH - 2 * LEFT) / CELL_W,
    BAR_Y = SAFE_TOP, BAR_H = 12, LOG_TOP = BAR_Y + BAR_H + 3,
    ROWS = (SAFE_BOTTOM - LOG_TOP) / CELL_H,
    FOREGROUND = 0x7fff, BACKGROUND = 0x0842,
};

/* Compact 5x7 glyphs from ps1-exe-loader (MIT, same author): rows, MSB left. */
static const uint8_t glyphs[][7] = {
    {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
    {14,17,17,15,1,1,14},
    {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},
    {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
    {7,2,2,2,18,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4},{17,17,17,21,21,27,17},{17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4},{31,1,2,4,8,16,31},
    {0,0,0,31,0,0,0},{0,0,0,0,0,0,31},{0,4,4,0,4,4,0},
    {0,0,0,0,0,4,4},{0,4,4,0,4,4,8},{1,2,2,4,8,8,16},
    {16,8,8,4,2,2,1},{8,4,2,1,2,4,8},{2,4,8,16,8,4,2},
    {14,17,1,2,4,0,4},{4,4,4,4,4,0,4},{0,4,4,31,4,4,0},
    {0,0,31,0,31,0,0},{6,8,8,8,8,8,6},{12,2,2,2,2,2,12},
    {0,10,31,10,31,10,0},{0,21,14,31,14,21,0},{0,0,0,0,0,0,0},
};
static const char punctuation[] = "-_:.;/\\><?!+=()#* ";

static char lines[ROWS][COLUMNS + 1];
static unsigned line_count;
static char status_text[COLUMNS + 1];
static uint16_t bar_color = 0x5000;
static uint16_t pixels[CELL_H][WIDTH];
static bool ready;

/* Emulator and debugger hook: called once with every new log or status line. */
void __attribute__((noinline)) dl_text_emitted(const char *line)
{
    __asm__ volatile("" : : "r"(line) : "memory");
}

void (*dl_log_copy)(const char *line);

static unsigned missed_ready;
static bool paced;

static void gpu_delay(unsigned spins)
{
    for (volatile unsigned i = 0; i < spins; ++i) {
    }
}

static void gp0(uint32_t word)
{
    /* Never drop a word: a lost word desynchronizes the GP0 stream. Poll the
       ready bits briefly; when GPUSTAT keeps reporting busy (seen after a cold
       mid-boot start), stop polling and pace the writes with fixed delays. */
    if (!paced) {
        unsigned attempts = 4096;
        while (!(GPU_GP1 & ((UINT32_C(1) << 26) | (UINT32_C(1) << 28)))) {
            if (--attempts == 0) {
                if (++missed_ready >= 16)
                    paced = true;
                break;
            }
        }
    } else {
        gpu_delay(48);
    }
    GPU_GP0 = word;
}

static uint16_t vram_color(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 3) & 31) | (((rgb >> 11) & 31) << 5) | (((rgb >> 19) & 31) << 10));
}

static int glyph_index(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    for (unsigned i = 0; punctuation[i]; ++i)
        if (punctuation[i] == c) return 36 + (int)i;
    return 45;                                      /* Unknown: '?' */
}

static void draw_row(unsigned y, const char *s, uint16_t fg, uint16_t bg)
{
    for (unsigned row = 0; row < CELL_H; ++row)
        for (unsigned x = 0; x < WIDTH; ++x)
            pixels[row][x] = bg;
    for (unsigned column = 0; column < COLUMNS && s[column]; ++column) {
        const uint8_t *g = glyphs[glyph_index(s[column])];
        for (unsigned row = 0; row < 7; ++row)
            for (unsigned col = 0; col < 5; ++col)
                if (g[row] & (16u >> col))
                    pixels[row + 1][LEFT + column * CELL_W + col] = fg;
    }
    gp0(UINT32_C(0x01000000));                      /* Clear the texture cache. */
    gp0(UINT32_C(0xa0000000));                      /* CPU to VRAM copy. */
    gp0(y << 16);
    gp0(WIDTH | ((uint32_t)CELL_H << 16));
    const uint16_t *p = &pixels[0][0];
    for (unsigned i = 0; i < WIDTH * CELL_H; i += 2)
        gp0(p[i] | ((uint32_t)p[i + 1] << 16));
    if (paced)
        gpu_delay(2048);
}

static void fill(unsigned y, unsigned h, uint16_t color)
{
    uint32_t rgb = ((uint32_t)(color & 31) << 3) | ((uint32_t)((color >> 5) & 31) << 11) |
                   ((uint32_t)((color >> 10) & 31) << 19);
    gp0(UINT32_C(0x02000000) | rgb);
    gp0(y << 16);
    gp0((h << 16) | WIDTH);
    if (paced)
        gpu_delay(h * 256);                         /* Let the fill finish. */
}

static void draw_bar(void)
{
    fill(BAR_Y, BAR_H, bar_color);
    draw_row(BAR_Y + 1, status_text, FOREGROUND, bar_color);
}

static void draw_log(void)
{
    for (unsigned i = 0; i < ROWS; ++i)
        draw_row(LOG_TOP + i * CELL_H, i < line_count ? lines[i] : "", FOREGROUND, BACKGROUND);
}

void dl_text_init(void)
{
    /* Write-only bring-up, as in ps1-exe-loader: reset, let the GPU settle,
       then reset the command FIFO before the first GP0 word. */
    unsigned pal = BIOS_REGION == 'E';
    unsigned top = pal ? 34 : 16;
    GPU_GP1 = UINT32_C(0x00000000);                  /* Reset GPU. */
    gpu_delay(20000);
    GPU_GP1 = UINT32_C(0x01000000);                  /* Reset the command FIFO. */
    GPU_GP1 = UINT32_C(0x02000000);                  /* Acknowledge a stale GPU IRQ. */
    GPU_GP1 = UINT32_C(0x03000001);                  /* Display off while configuring. */
    GPU_GP1 = UINT32_C(0x04000000);                  /* No DMA. */
    GPU_GP1 = UINT32_C(0x05000000);                  /* Display VRAM origin (0,0). */
    GPU_GP1 = UINT32_C(0x06c60260);                  /* Horizontal range for 320 pixels. */
    GPU_GP1 = UINT32_C(0x07000000) | ((top + 240) << 10) | top;
    GPU_GP1 = UINT32_C(0x08000001) | (pal << 3);      /* 320 x 240, 15-bit color. */
    gpu_delay(2000);
    gp0(UINT32_C(0xe1000400));                      /* Draw to the displayed area. */
    gp0(UINT32_C(0xe3000000));                      /* Drawing area 0,0 .. 1023,511. */
    gp0(UINT32_C(0xe4000000) | 1023u | (511u << 10));
    gp0(UINT32_C(0xe5000000));
    gp0(UINT32_C(0xe6000000));                      /* No mask bits. */
    fill(0, 240, BACKGROUND);
    GPU_GP1 = UINT32_C(0x03000000);                  /* Enable display. */
    ready = true;
    draw_bar();
    draw_log();
}

uint32_t dl_text_gpu_status(bool *was_paced)
{
    *was_paced = paced;
    return GPU_GP1;
}

void dl_text_status(uint32_t rgb, const char *status)
{
    size_t i = 0;
    for (; status[i] && i < COLUMNS; ++i)
        status_text[i] = status[i];
    status_text[i] = 0;
    bar_color = vram_color(rgb);
    dl_text_emitted(status_text);
    if (ready)
        draw_bar();
}

static void put(char *out, size_t *n, char c)
{
    if (*n < COLUMNS)
        out[(*n)++] = c;
}

static void put_number(char *out, size_t *n, uint32_t value, unsigned base, unsigned width,
                       char pad, bool upper)
{
    char digits[12];
    unsigned count = 0;
    const char *set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        digits[count++] = set[value % base];
        value /= base;
    } while (value && count < sizeof(digits));
    while (width > count && width--)
        put(out, n, pad);
    while (count)
        put(out, n, digits[--count]);
}

void dl_log(const char *format, ...)
{
    char out[COLUMNS + 1];
    size_t n = 0;
    va_list args;
    va_start(args, format);
    for (const char *f = format; *f; ++f) {
        if (*f != '%') {
            put(out, &n, *f);
            continue;
        }
        char pad = ' ';
        unsigned width = 0;
        if (*++f == '0') {
            pad = '0';
            ++f;
        }
        while (*f >= '0' && *f <= '9')
            width = width * 10 + (unsigned)(*f++ - '0');
        switch (*f) {
        case 's':
            for (const char *s = va_arg(args, const char *); s && *s; ++s)
                put(out, &n, *s);
            break;
        case 'c':
            put(out, &n, (char)va_arg(args, int));
            break;
        case 'd': {
            int v = va_arg(args, int);
            if (v < 0) {
                put(out, &n, '-');
                v = -v;
            }
            put_number(out, &n, (uint32_t)v, 10, width, pad, false);
            break;
        }
        case 'u':
            put_number(out, &n, va_arg(args, unsigned), 10, width, pad, false);
            break;
        case 'x':
        case 'X':
            put_number(out, &n, va_arg(args, unsigned), 16, width, pad, *f == 'X');
            break;
        case '%':
            put(out, &n, '%');
            break;
        default:
            --f;
            break;
        }
        if (!*f)
            break;
    }
    va_end(args);
    out[n] = 0;
    if (dl_log_copy)
        dl_log_copy(out);

    if (line_count == ROWS) {
        for (unsigned i = 1; i < ROWS; ++i)
            for (unsigned j = 0; j <= COLUMNS; ++j)
                lines[i - 1][j] = lines[i][j];
        --line_count;
    }
    for (size_t i = 0; i <= n; ++i)
        lines[line_count][i] = out[i];
    ++line_count;
    dl_text_emitted(lines[line_count - 1]);
    if (!ready)
        return;
    if (line_count == ROWS)
        draw_log();
    else
        draw_row(LOG_TOP + (line_count - 1) * CELL_H, lines[line_count - 1], FOREGROUND,
                 BACKGROUND);
}
