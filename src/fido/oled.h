#ifndef OLED_H
#define OLED_H
#include <stdint.h>
void oled_init(void);
void oled_clear(void);
void oled_text(uint8_t page, uint8_t col, const char *s);
void oled_status(const char *l1, const char *l2, const char *l3);
void oled_text_2x(uint8_t page, uint8_t col, const char *s);
void oled_text_center(uint8_t page, const char *s);
void oled_text_2x_center(uint8_t page, const char *s);
void oled_hline(uint8_t page);
void oled_icon_lock(uint8_t page, uint8_t col);
void oled_icon_lock_big(uint8_t start_page);
void oled_pesan(const char *l1, const char *l2);
void oled_layar_idle(void);
void oled_layar_login(void);
void oled_layar_konfirmasi(const char *domain);
void oled_enroll_step(const char *baris_besar, const char *instruksi);
#endif