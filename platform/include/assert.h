/* no include guard: assert.h may be re-included with a different NDEBUG */
#undef assert
#ifdef NDEBUG
#define assert(e) ((void)0)
#else
void __assert2(const char *file, int line, const char *func, const char *expr) __attribute__((noreturn));
#define assert(e) ((e) ? (void)0 : __assert2(__FILE__, __LINE__, __func__, #e))
#endif
