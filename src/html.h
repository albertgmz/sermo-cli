#ifndef HTML_H
#define HTML_H

/* Returns malloc'd UTF-8 text without control characters other than \n and \t. */
char *html_to_text(const char *html);

#endif
