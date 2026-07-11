/*
 * This file is part of the Pico Keys SDK distribution (https://github.com/polhenarejos/pico-keys-sdk).
 * Copyright (c) 2022 Pol Henarejos.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "picokeys.h"
#include "button.h"
#if !defined(ENABLE_EMULATION)
#include "tusb.h"
#endif
#if defined(ENABLE_EMULATION)
#include "emulation.h"
#elif defined(ESP_PLATFORM)
#include "driver/gpio.h"
#include "rom/gpio.h"
#include "tinyusb.h"
#elif defined(PICO_PLATFORM)
#include "bsp/board.h"
#include "hardware/structs/ioqspi.h"
#include "pico/stdio.h"
#endif

#include "random.h"
#include "hwrng.h"
#include "apdu.h"
#include "usb.h"
#include "flash.h"
#include "otp.h"
#include "led/led.h"
#include "pico_time.h"
#include "serial.h"
#include "mbedtls/sha256.h"
#if defined(PICOKEYS_HAS_TRUSTED_REGION)
#include "trusted.h"
#endif

/* ====== Deklarasi fungsi kontribusi (OLED + Fingerprint) ====== */
extern void   oled_init(void);
extern void   oled_layar_idle(void);
extern void   oled_pesan(const char *l1, const char *l2);
extern bool   as608_init(void);
extern int    as608_template_count(void);
extern bool   as608_enroll_ui(uint16_t id);
extern bool   as608_empty(void);
extern int    as608_verify(void);

app_t apps[16];
uint8_t num_apps = 0;

app_t *current_app = NULL;

const uint8_t *ccid_atr = NULL;

bool app_exists(const uint8_t *aid, size_t aid_len) {
    for (int a = 0; a < num_apps; a++) {
        if (aid_len >= apps[a].aid[0] && !memcmp(apps[a].aid + 1, aid, apps[a].aid[0])) {
            return true;
        }
    }
    return false;
}

int register_app(int (*select_aid)(app_t *, uint8_t), const uint8_t *aid) {
    if (app_exists(aid + 1, aid[0])) {
        return 1;
    }
    if (num_apps < sizeof(apps) / sizeof(app_t)) {
        apps[num_apps].select_aid = select_aid;
        apps[num_apps].aid = aid;
        num_apps++;
        return 1;
    }
    return 0;
}

int select_app(const uint8_t *aid, size_t aid_len) {
    if (current_app && current_app->aid && (current_app->aid + 1 == aid || (aid_len >= current_app->aid[0] && !memcmp(current_app->aid + 1, aid, current_app->aid[0])))) {
        current_app->select_aid(current_app, 0);
        return PICOKEYS_OK;
    }
    for (int a = 0; a < num_apps; a++) {
        if (aid_len >= apps[a].aid[0] && !memcmp(apps[a].aid + 1, aid, apps[a].aid[0])) {
            if (current_app) {
                if (current_app->aid && aid_len >= current_app->aid[0] && !memcmp(current_app->aid + 1, aid, current_app->aid[0])) {
                    current_app->select_aid(current_app, 1);
                    return PICOKEYS_OK;
                }
                if (current_app->unload) {
                    current_app->unload();
                }
            }
            current_app = &apps[a];
            if (current_app->select_aid(current_app, 1) == PICOKEYS_OK) {
                return PICOKEYS_OK;
            }
        }
    }
    return PICOKEYS_ERR_FILE_NOT_FOUND;
}


WEAK int picokey_init(void) {
    return 0;
}

void execute_tasks(void);
void execute_tasks(void) {
#if !defined(ENABLE_EMULATION) && !defined(ESP_PLATFORM)
    tud_task(); // tinyusb device task
#endif
#ifdef USB_ITF_LWIP
#if !defined(ENABLE_EMULATION)
    service_traffic();
#endif
    rest_task();
#endif
    usb_task();
    led_blinking_task();
#ifdef ENABLE_LVGL_UI
    platform_ui_task();
#endif
}

static void core0_loop(void *arg) {
    (void)arg;
#if defined(ESP_PLATFORM) && defined(USB_ITF_LWIP)
    if (ITF_LWIP_TOTAL > 0) {
        lwip_itf_init();
    }
#endif
    oled_layar_idle();   /* tampilan idle: gembok besar + KEY ACTIVE */
    while (1) {
        execute_tasks();
        hwrng_task();
        flash_task();
        button_task();
#ifdef PICO_PLATFORM
        tight_loop_contents();
#endif
#ifdef ESP_PLATFORM
        vTaskDelay(pdMS_TO_TICKS(10));
#endif
    }
}

#ifdef ESP_PLATFORM
extern tinyusb_config_t tusb_cfg;
extern const uint8_t desc_config[];
extern char *string_desc_arr[];
extern char *string_desc_itf[];
TaskHandle_t hcore0 = NULL, hcore1 = NULL;
int app_main(void) {
#else
int main(void) {
#endif
#if defined(PICOKEYS_HAS_TRUSTED_REGION)
    trusted_region_init();
#endif
    serial_init();

#ifndef ENABLE_EMULATION
#ifdef PICO_PLATFORM
    board_init();
    stdio_init_all();
#endif
#else
    emul_init("127.0.0.1", 35963);
#endif

    random_init();

    otp_init();

    low_flash_init();

    file_scan_flash();

#ifndef ENABLE_EMULATION
    phy_init();
#endif

    led_init();
    oled_init();

    /* --- AS608 fingerprint: inisialisasi sensor --- */
    as608_init();

    /* --- MODE DAFTAR JARI (versi mudah) ---
     * Saat boot, OLED tampilkan "DAFTAR JARI? TEKAN TOMBOL" + hitung mundur 4 dtk.
     * Cukup TAP tombol GPIO4 kapan saja dalam jendela itu untuk mulai daftar.
     * Kalau sensor masih kosong (0 jari), otomatis masuk mode daftar. */
    gpio_pad_select_gpio(UP_BUTTON_PIN);
    gpio_set_direction(UP_BUTTON_PIN, GPIO_MODE_INPUT);
    gpio_pullup_en(UP_BUTTON_PIN);
    gpio_pulldown_dis(UP_BUTTON_PIN);
    vTaskDelay(pdMS_TO_TICKS(200));

    bool mau_daftar = false;
    for (int det = 4; det >= 1 && !mau_daftar; det--) {
        char baris2[24];
        snprintf(baris2, sizeof(baris2), "TEKAN TOMBOL: %d", det);
        oled_pesan("DAFTAR JARI?", baris2);
        for (int i = 0; i < 20; i++) {                 /* poll 1 detik */
            if (gpio_get_level(UP_BUTTON_PIN) == 0) { mau_daftar = true; break; }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

    int jml_template = as608_template_count();
    if (!mau_daftar && jml_template == 0) {
        mau_daftar = true;                             /* sensor kosong -> auto daftar */
    }

    if (mau_daftar) {
        /* ====== BIOMETRIC GATE untuk enrollment ======
         * Prinsip: otorisasi mengubah daftar biometrik harus >= otorisasi
         * penggunaannya. Pendaftaran sidik jari baru hanya diizinkan bila:
         *  (a) perangkat masih kosong (commissioning oleh pemilik pertama), ATAU
         *  (b) pemilik terverifikasi dengan sidik jari yang SUDAH terdaftar.
         * Ini menutup celah pendaftaran oleh pihak tak berwenang pada
         * perangkat yang hilang/dicuri, selaras semangat CTAP2.1 bahwa
         * manajemen biometrik harus terotorisasi. */
        bool boleh_daftar = false;

        if (jml_template == 0) {
            /* (a) Commissioning: perangkat kosong, belum ada yang dilindungi */
            oled_pesan("DAFTAR PERTAMA", "jari pemilik");
            vTaskDelay(pdMS_TO_TICKS(1200));
            boleh_daftar = true;
        } else {
            /* (b) Sudah ada pemilik: WAJIB verifikasi sidik jari lama dulu */
            oled_pesan("VERIFIKASI", "tempel jari lama");
            vTaskDelay(pdMS_TO_TICKS(800));

            /* beri beberapa kali kesempatan dalam ~10 detik */
            for (int det = 10; det >= 1 && !boleh_daftar; det--) {
                char sisa[24];
                snprintf(sisa, sizeof(sisa), "sisa %d dtk", det);
                oled_pesan("TEMPEL JARI LAMA", sisa);
                for (int i = 0; i < 20; i++) {         /* poll ~1 detik */
                    int r = as608_verify();
                    if (r >= 0) { boleh_daftar = true; break; }  /* cocok */
                    if (r == -2) { break; }            /* terbaca tapi tak cocok -> ulang detik */
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
            }

            if (boleh_daftar) {
                oled_pesan("TERVERIFIKASI", "pemilik sah");
                vTaskDelay(pdMS_TO_TICKS(1200));
            } else {
                /* Gerbang gagal: TIDAK menghapus, TIDAK mendaftar apa pun */
                oled_pesan("DITOLAK", "bukan pemilik");
                vTaskDelay(pdMS_TO_TICKS(2000));
            }
        }

        if (boleh_daftar) {
            oled_pesan("DAFTAR JARI", "siapkan jari...");
            vTaskDelay(pdMS_TO_TICKS(800));
            as608_empty();                 /* hapus template lama (sudah terotorisasi) */
            as608_enroll_ui(1);            /* daftar jari baru ke ID 1 (panduan OLED) */
            vTaskDelay(pdMS_TO_TICKS(2500));
        }
    }

    /* --- Splash boot bersih, lalu masuk idle --- */
    oled_pesan("CRYPTOKEY", "MEMULAI...");
    vTaskDelay(pdMS_TO_TICKS(1200));

    usb_init();

#ifndef ENABLE_EMULATION
#ifdef ESP_PLATFORM
    /* BOOT_PIN (GPIO0) - dipakai untuk flashing */
    gpio_pad_select_gpio(BOOT_PIN);
    gpio_set_direction(BOOT_PIN, GPIO_MODE_INPUT);
    gpio_pulldown_dis(BOOT_PIN);

    /* UP_BUTTON_PIN (GPIO4) - tombol User Presence */
    gpio_pad_select_gpio(UP_BUTTON_PIN);
    gpio_set_direction(UP_BUTTON_PIN, GPIO_MODE_INPUT);
    gpio_pullup_en(UP_BUTTON_PIN);
    gpio_pulldown_dis(UP_BUTTON_PIN);

    /* --- Identitas USB: nama perangkat sendiri "CryptoKey" --- */
    tusb_cfg.string_descriptor[3] = pico_serial_str;
    if (phy_data.usb_product_present) {
        tusb_cfg.string_descriptor[2] = phy_data.usb_product;
    } else {
        tusb_cfg.string_descriptor[2] = "CryptoKey";
    }

    static char tmps[5][32];
    const int max_desc_slots = 8 - 6;
    const int itf_desc_count = ITF_TOTAL < max_desc_slots ? ITF_TOTAL : max_desc_slots;
    for (int i = 0; i < itf_desc_count; i++) {
        strlcpy(tmps[i], tusb_cfg.string_descriptor[2], sizeof(tmps[0]));
        strlcat(tmps[i], " ", sizeof(tmps[0]));
        strlcat(tmps[i], string_desc_itf[i], sizeof(tmps[0]));
        tusb_cfg.string_descriptor[i+6] = tmps[i];
    }
    tusb_cfg.string_descriptor_count = 6 + itf_desc_count;
    tusb_cfg.configuration_descriptor = desc_config;

    tinyusb_driver_install(&tusb_cfg);
#else
    tusb_init();
#endif
#endif

#ifndef ENABLE_EMULATION
    picokey_init();
#endif

#ifdef ESP_PLATFORM
    xTaskCreatePinnedToCore(core0_loop, "core0", 4096*ITF_TOTAL*2, NULL, CONFIG_TINYUSB_TASK_PRIORITY - 1, &hcore0, ESP32_CORE0);
#else
    core0_loop(NULL);
#endif

    return 0;
}