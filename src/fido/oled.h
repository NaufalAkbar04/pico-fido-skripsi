#ifndef OLED_H
#define OLED_H
#include <stdint.h>
void oled_init(void);
void oled_clear(void);
void oled_text(uint8_t page, uint8_t col, const char *s);
void oled_status(const char *l1, const char *l2, const char *l3);
#endif