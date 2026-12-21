/* JSON (RFC 8259), read in place: a value is a piece of the text, and nothing is allocated. What is not
 * there, or not JSON, is a value with p NULL, of which every part is one too: so only the end is checked. */
#ifndef JSON_H
#define JSON_H
#include <stddef.h>

typedef struct { const char *p, *end; } json;

json   json_open(const char *text, size_t size);
json   json_key(json object, const char *name);         /* the member of that name */
json   json_first(json array);                          /* its first one; then the next: */
json   json_next(json one);
double json_num(json v);                                /* NAN if it is no number; true is 1, false 0 */
int    json_str(json v, char *s, size_t n);             /* as UTF-8, cut off at n; 0 if it is no string */
#endif
