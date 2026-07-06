#ifndef AS608_H
#define AS608_H
#include <stdbool.h>
#include <stdint.h>
bool as608_init(void);
int  as608_template_count(void);
int  as608_verify(void);            /* >=0 id cocok, -1 tak ada jari, -2 tak cocok */
bool as608_enroll_ui(uint16_t id);  /* enroll dengan panduan OLED */
bool as608_empty(void);             /* hapus SEMUA sidik jari */
#endif