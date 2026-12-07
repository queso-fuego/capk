#ifndef _CAPK_STDIO_H
#define _CAPK_STDIO_H
#include <stddef.h>
#include <sys/types.h>
typedef struct __sFILE FILE;
extern FILE *stdin, *stdout, *stderr;
#define EOF (-1)
#define BUFSIZ 1024
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define __capk_printf(f, a) __attribute__((format(printf, f, a)))
int printf(const char *fmt, ...) __capk_printf(1, 2);
int fprintf(FILE *f, const char *fmt, ...) __capk_printf(2, 3);
int sprintf(char *s, const char *fmt, ...) __capk_printf(2, 3);
int snprintf(char *s, size_t n, const char *fmt, ...) __capk_printf(3, 4);
int vprintf(const char *fmt, __builtin_va_list ap);
int vfprintf(FILE *f, const char *fmt, __builtin_va_list ap);
int vsnprintf(char *s, size_t n, const char *fmt, __builtin_va_list ap);
int sscanf(const char *s, const char *fmt, ...);
FILE *fopen(const char *path, const char *mode);
int fclose(FILE *f);
size_t fread(void *p, size_t size, size_t n, FILE *f);
size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
char *fgets(char *s, int n, FILE *f);
int fgetc(FILE *f);
int fputc(int c, FILE *f);
int fputs(const char *s, FILE *f);
int puts(const char *s);
int putchar(int c);
int fflush(FILE *f);
int fseek(FILE *f, long off, int whence);
long ftell(FILE *f);
void rewind(FILE *f);
int feof(FILE *f);
int ferror(FILE *f);
int remove(const char *path);
int rename(const char *from, const char *to);
void perror(const char *s);
#endif
