/* Driver AS608 (sidik jari) untuk pico-fido di ESP32-S3 via UART (ESP-IDF).
 * Kontribusi orisinal - user verification biometrik.
 * Wiring: AS608 TXD->GPIO18, RXD->GPIO17, VCC 3.3V, GND. Baud 57600.
 * CATATAN: template sidik jari disimpan & dicocokkan di dalam modul AS608
 * (punya flash & prosesor sendiri). ESP32 hanya kirim perintah & terima hasil. */
#include "as608.h"
#include <string.h>
#include "driver/uart.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define AS608_UART      UART_NUM_1
#define AS608_TX        17      /* ESP32 TX -> AS608 RXD */
#define AS608_RX        18      /* ESP32 RX <- AS608 TXD */
#define AS608_BAUD      57600
#define AS608_ADDR      0xFFFFFFFF
#define PID_CMD         0x01
#define PID_ACK         0x07
#define RX_TIMEOUT_MS   2000

#define INS_GENIMG      0x01
#define INS_IMG2TZ      0x02
#define INS_SEARCH      0x04
#define INS_REGMODEL    0x05
#define INS_STORE       0x06
#define INS_EMPTY       0x0D
#define INS_TEMPLATECNT 0x1D

#define CONF_OK         0x00
#define CONF_NOFINGER   0x02

/* Feedback panduan ke OLED (didefinisikan di oled.c) */
extern void oled_pesan(const char *l1, const char *l2);
extern void oled_enroll_step(const char *baris_besar, const char *instruksi);

static bool g_ready = false;

static void send_cmd(const uint8_t *data, uint16_t len) {
    uint8_t hdr[9];
    uint16_t pkt_len = len + 2;
    hdr[0] = 0xEF; hdr[1] = 0x01;
    hdr[2] = (AS608_ADDR >> 24) & 0xFF; hdr[3] = (AS608_ADDR >> 16) & 0xFF;
    hdr[4] = (AS608_ADDR >> 8) & 0xFF;  hdr[5] = AS608_ADDR & 0xFF;
    hdr[6] = PID_CMD;
    hdr[7] = (pkt_len >> 8) & 0xFF; hdr[8] = pkt_len & 0xFF;
    uint32_t sum = PID_CMD + ((pkt_len >> 8) & 0xFF) + (pkt_len & 0xFF);
    for (uint16_t i = 0; i < len; i++) sum += data[i];
    uint8_t chk[2] = { (sum >> 8) & 0xFF, sum & 0xFF };
    uart_flush_input(AS608_UART);
    uart_write_bytes(AS608_UART, (const char *)hdr, 9);
    uart_write_bytes(AS608_UART, (const char *)data, len);
    uart_write_bytes(AS608_UART, (const char *)chk, 2);
}

static int read_ack(uint8_t *out_extra, uint16_t extra_len) {
    uint8_t hdr[9];
    int n = uart_read_bytes(AS608_UART, hdr, 9, pdMS_TO_TICKS(RX_TIMEOUT_MS));
    if (n != 9 || hdr[0] != 0xEF || hdr[1] != 0x01) return -100;
    uint16_t plen = (hdr[7] << 8) | hdr[8];
    if (plen < 1 || plen > 64) return -101;
    uint8_t body[64];
    n = uart_read_bytes(AS608_UART, body, plen, pdMS_TO_TICKS(RX_TIMEOUT_MS));
    if (n != plen) return -102;
    if (out_extra && extra_len > 0) {
        uint16_t avail = plen - 1 - 2;
        if (avail > extra_len) avail = extra_len;
        memcpy(out_extra, &body[1], avail);
    }
    return body[0];
}

bool as608_init(void) {
    uart_config_t cfg = {
        .baud_rate = AS608_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(AS608_UART, 256, 0, 0, NULL, 0) != ESP_OK) return false;
    uart_param_config(AS608_UART, &cfg);
    uart_set_pin(AS608_UART, AS608_TX, AS608_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    vTaskDelay(pdMS_TO_TICKS(200));
    if (as608_template_count() >= 0) {
        g_ready = true;
        return true;
    }
    return false;
}

int as608_template_count(void) {
    uint8_t cmd[1] = { INS_TEMPLATECNT };
    send_cmd(cmd, 1);
    uint8_t cnt[2] = {0};
    int conf = read_ack(cnt, 2);
    if (conf != CONF_OK) return -1;
    return (cnt[0] << 8) | cnt[1];
}

int as608_verify(void) {
    uint8_t c1[1] = { INS_GENIMG };
    send_cmd(c1, 1);
    int conf = read_ack(NULL, 0);
    if (conf == CONF_NOFINGER) return -1;
    if (conf != CONF_OK) return -2;
    uint8_t c2[2] = { INS_IMG2TZ, 0x01 };
    send_cmd(c2, 2);
    if (read_ack(NULL, 0) != CONF_OK) return -2;
    uint8_t c3[6] = { INS_SEARCH, 0x01, 0x00, 0x00, 0xFF, 0xFF };
    send_cmd(c3, 6);
    uint8_t res[4] = {0};
    conf = read_ack(res, 4);
    if (conf != CONF_OK) return -2;
    int id = (res[0] << 8) | res[1];
    return id;
}

bool as608_empty(void) {
    uint8_t c[1] = { INS_EMPTY };
    send_cmd(c, 1);
    return read_ack(NULL, 0) == CONF_OK;
}

/* Tunggu satu citra jari (menempel). Return true jika dapat, false jika timeout/error.
 * Menampilkan hitung mundur di OLED biar user tahu masih menunggu. */
static bool tunggu_tempel(const char *judul, uint8_t buffer_id) {
    uint8_t c[2];
    int conf = -1;
    for (int det = 15; det >= 1; det--) {     /* 15 detik window */
        char sisa[24];
        snprintf(sisa, sizeof(sisa), "sisa %d dtk", det);
        oled_enroll_step(judul, sisa);
        for (int i = 0; i < 10; i++) {        /* poll ~1 detik */
            c[0] = INS_GENIMG; send_cmd(c, 1);
            conf = read_ack(NULL, 0);
            if (conf == CONF_OK) break;
            if (conf != CONF_NOFINGER) { /* error sensor */ }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (conf == CONF_OK) break;
    }
    if (conf != CONF_OK) return false;
    /* konversi citra ke buffer */
    c[0] = INS_IMG2TZ; c[1] = buffer_id; send_cmd(c, 2);
    return (read_ack(NULL, 0) == CONF_OK);
}

/* Tunggu jari diangkat, dengan indikator OLED */
static void tunggu_angkat(void) {
    uint8_t c[1];
    for (int w = 0; w < 60; w++) {
        oled_enroll_step("ANGKAT", "lepas jari");
        c[0] = INS_GENIMG; send_cmd(c, 1);
        if (read_ack(NULL, 0) == CONF_NOFINGER) break;
        vTaskDelay(pdMS_TO_TICKS(150));
    }
}

/* Enroll dengan panduan OLED yang JELAS. Tempel jari 2x. Simpan ke ID. */
bool as608_enroll_ui(uint16_t id) {
    /* Langkah 1 */
    oled_enroll_step("LANGKAH 1", "siap-siap...");
    vTaskDelay(pdMS_TO_TICKS(1200));
    if (!tunggu_tempel("TEMPEL 1", 0x01)) {
        oled_enroll_step("GAGAL", "coba ulang");
        vTaskDelay(pdMS_TO_TICKS(2000));
        return false;
    }
    oled_enroll_step("OK!", "jari terbaca");
    vTaskDelay(pdMS_TO_TICKS(1000));

    /* Angkat jari */
    tunggu_angkat();
    vTaskDelay(pdMS_TO_TICKS(500));

    /* Langkah 2 */
    oled_enroll_step("LANGKAH 2", "jari yg sama");
    vTaskDelay(pdMS_TO_TICKS(1200));
    if (!tunggu_tempel("TEMPEL 2", 0x02)) {
        oled_enroll_step("GAGAL", "coba ulang");
        vTaskDelay(pdMS_TO_TICKS(2000));
        return false;
    }
    oled_enroll_step("OK!", "memproses...");
    vTaskDelay(pdMS_TO_TICKS(800));

    /* Buat model & simpan */
    uint8_t c[4];
    c[0] = INS_REGMODEL; send_cmd(c, 1);
    if (read_ack(NULL, 0) != CONF_OK) {
        oled_enroll_step("GAGAL", "2 jari beda");
        vTaskDelay(pdMS_TO_TICKS(2000));
        return false;
    }
    c[0] = INS_STORE; c[1] = 0x01; c[2] = (id >> 8) & 0xFF; c[3] = id & 0xFF;
    send_cmd(c, 4);
    if (read_ack(NULL, 0) != CONF_OK) {
        oled_enroll_step("GAGAL", "simpan error");
        vTaskDelay(pdMS_TO_TICKS(2000));
        return false;
    }

    oled_enroll_step("BERHASIL", "jari tersimpan");
    vTaskDelay(pdMS_TO_TICKS(2000));
    return true;
}