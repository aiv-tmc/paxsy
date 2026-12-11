#ifndef PAXSY_COLOR_H
#define PAXSY_COLOR_H

/*
 * color.h - ANSI colour helpers shared by the driver.
 * The globals are empty strings when colour is disabled (NO_COLOR is
 * set or stderr is not a terminal), so call sites can concatenate
 * them unconditionally. color_setup() must run once before printing.
 */

void color_setup(void);

extern const char *c_red;
extern const char *c_green;
extern const char *c_yellow;
extern const char *c_cyan;
extern const char *c_dim;
extern const char *c_bold;
extern const char *c_reset;

#endif /* PAXSY_COLOR_H */
