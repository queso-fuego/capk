/* The lines of a PDF's page put together to paragraphs, for reading them out. A PDF has no paragraphs, only
 * lines and where they are: how far apart, how long and how far in they are has to tell. */
#ifndef READ_PARAGRAPHS_H
#define READ_PARAGRAPHS_H
#include "capk.h"

typedef struct { char *text; capk_pdf_box box; } paragraph;

/* how many; they are in *out, one block for free, or NULL */
int paragraphs(const capk_pdf_line *line, int n, paragraph **out);
#endif
