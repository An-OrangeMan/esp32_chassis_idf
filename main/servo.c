/* STS3215 总线舵机驱动（原生 ESP-IDF / UART driver）
 * 协议：FF FF ID LEN INST ... CHK，ST 系列小端。
 * 速度/目标速度用符号-幅值：bit15 方向位，低 15 位幅值。
 */
#include <string.h>
#include "servo.h"
#include "sdkconfig.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SERVO_UART   UART_NUM_1
#define SERVO_TX     GPIO_NUM_17
#define SERVO_RX     GPIO_NUM_18
#define SERVO_RX_BUF 4096
#define SERVO_TX_BUF 256

#define INST_READ   0x02
#define INST_WRITE  0x03

/* All bus access is serialized in app_main. No other task may use this driver. */
#define RESPONSE_TIMEOUT_US 20000
#define MAX_READ_DATA 26
static servo_read_error_t read_error;

servo_read_error_t servo_last_read_error(void) { return read_error; }

void servo_init(void)
{
#ifdef CONFIG_CHASSIS_ALLOW_VOLTAGE_ALARM
    ESP_LOGW("servo", "BENCH: accepting voltage-only alarm 0x01; internal servo limits unchanged");
#endif
    uart_config_t cfg = {
        .baud_rate = 1000000,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(SERVO_UART, SERVO_RX_BUF, SERVO_TX_BUF, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(SERVO_UART, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(SERVO_UART, SERVO_TX, SERVO_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

/* 写 n 字节到地址 addr（发后不等应答；读操作前会 flush 清除历史应答） */
int servo_write(uint8_t id, uint8_t addr, const uint8_t *data, uint8_t n)
{
    uint8_t s_tx[16];
    if (!data || n == 0 || n > sizeof(s_tx) - 7 || id >= 254) return 0;
    uint8_t sum = (uint8_t)(id + (n + 3) + INST_WRITE + addr);
    s_tx[0] = 0xFF;
    s_tx[1] = 0xFF;
    s_tx[2] = id;
    s_tx[3] = (uint8_t)(n + 3);   /* LEN = 数据长 + 3 */
    s_tx[4] = INST_WRITE;
    s_tx[5] = addr;
    for (int i = 0; i < n; i++) {
        s_tx[6 + i] = data[i];
        sum += data[i];
    }
    s_tx[6 + n] = (uint8_t)(~sum);
    if (uart_write_bytes(SERVO_UART, s_tx, 7 + n) != 7 + n ||
        uart_wait_tx_done(SERVO_UART, pdMS_TO_TICKS(20)) != ESP_OK) return 0;
    /* Allow the servo's return delay + ACK to finish before the next bus TX.
     * A successful send is not an ACK; initialization verifies registers by readback. */
    esp_rom_delay_us(1000);
    return 1;
}

/* 读 n 字节，成功返回 n，失败返回 0 */
static int read_once(uint8_t id, uint8_t addr, uint8_t n, uint8_t *out)
{
    uint8_t frame[8];
    uint8_t buf[32];
    uint8_t sum;
    int got = 0;
    read_error = SERVO_READ_IO;
    if (!out || n == 0 || n > MAX_READ_DATA || id >= 254) return 0;

    frame[0] = 0xFF;
    frame[1] = 0xFF;
    frame[2] = id;
    frame[3] = 4;                  /* 读指令 LEN 固定 4 */
    frame[4] = INST_READ;
    frame[5] = addr;
    frame[6] = n;
    sum = (uint8_t)(id + 4 + INST_READ + addr + n);
    frame[7] = (uint8_t)(~sum);

    if (uart_wait_tx_done(SERVO_UART, pdMS_TO_TICKS(20)) != ESP_OK) return 0;
    if (uart_flush_input(SERVO_UART) != ESP_OK ||
        uart_write_bytes(SERVO_UART, frame, 8) != 8) return 0;

    /* 应答：FF FF ID LEN err [n 字节数据] CHK，LEN=n+2。
     * 写指令会回 ACK，可能残留在缓冲区里，所以扫描定位应答帧，而不是假定从第 0 字节开始。 */
    int64_t deadline = esp_timer_get_time() + RESPONSE_TIMEOUT_US;
    read_error = SERVO_READ_TIMEOUT;
    while (esp_timer_get_time() < deadline) {
        /* Read a byte at a time: return as soon as a complete frame arrives,
         * without waiting for an arbitrary 32-byte buffer to fill. */
        if (got == sizeof(buf)) {
            memmove(buf, buf + 1, sizeof(buf) - 1);
            --got;
        }
        int count = uart_read_bytes(SERVO_UART, buf + got, 1, 1);
        if (count < 0) { read_error = SERVO_READ_IO; return 0; }
        got += count;
        for (int i = 0; i + 6 + n <= got; i++) {
            if (buf[i] == 0xFF && buf[i + 1] == 0xFF &&
                buf[i + 2] == id && buf[i + 3] == (uint8_t)(n + 2)) {
                sum = 0;
                for (int k = 2; k < n + 6; k++) sum += buf[i + k];
                if (sum != 0xFF) { read_error = SERVO_READ_CHECKSUM; continue; }
                uint8_t fatal_status = buf[i + 4];
#ifdef CONFIG_CHASSIS_ALLOW_VOLTAGE_ALARM
                fatal_status &= (uint8_t)~0x01;
                if (buf[i + 4] == 0x01) {
                    static int64_t last_voltage_log;
                    int64_t now = esp_timer_get_time();
                    if (now - last_voltage_log >= 1000000) {
                        ESP_LOGW("servo", "BENCH: id=%u voltage alarm 0x01 accepted", id);
                        last_voltage_log = now;
                    }
                }
#endif
                if (fatal_status != 0) {
                    read_error = SERVO_READ_STATUS;
                    ESP_LOGW("servo", "id=%u status error=0x%02x", id, buf[i + 4]);
                    if (addr == SMS_ADDR_MAX_TEMP && n == 3) {
                        ESP_LOGW("servo", "id=%u configured temperature max=%u C, voltage min=%u max=%u (0.1V)",
                                 id, buf[i + 5], buf[i + 7], buf[i + 6]);
                    }
                    if (addr == SMS_ADDR_PRESENT_POS && n == 8) {
                        ESP_LOGW("servo", "id=%u fault-frame voltage=%u (0.1V), temperature=%u C",
                                 id, buf[i + 11], buf[i + 12]);
                    }
                    return 0;
                }
                memcpy(out, buf + i + 5, n);
                read_error = SERVO_READ_OK;
                return n;
            }
        }
    }
    return 0;
}

int servo_read(uint8_t id, uint8_t addr, uint8_t n, uint8_t *out)
{
    int result = read_once(id, addr, n, out);
    if (result || (read_error != SERVO_READ_TIMEOUT && read_error != SERVO_READ_CHECKSUM))
        return result;
    /* One bounded retry for a lost/damaged response. Never mask a servo alarm. */
    esp_rom_delay_us(1000);
    result = read_once(id, addr, n, out);
    static int64_t last_log;
    int64_t now = esp_timer_get_time();
    if (!last_log || now - last_log >= 1000000) {
        ESP_LOGW("servo", "id=%u addr=%u read retry: %s (reason=%u; 1=timeout 2=checksum 3=status 4=UART)",
                 id, addr, result ? "recovered" : "failed", (unsigned)read_error);
        last_log = now;
    }
    return result;
}

int servo_set_speed(uint8_t id, int16_t speed)
{
    uint16_t raw = (uint16_t)speed;
    uint8_t d[2] = { (uint8_t)raw, (uint8_t)(raw >> 8) };
    return servo_write(id, SMS_ADDR_GOAL_SPEED, d, 2);
}

int16_t servo_encode_speed(int32_t v)
{
    int16_t mag;
    if (v > 32767) v = 32767;
    if (v < -32767) v = -32767;
    mag = (int16_t)(v < 0 ? -v : v);
    if (v < 0) mag |= (int16_t)0x8000;
    return mag;
}

int32_t servo_decode_speed(uint16_t raw)
{
    int32_t mag = raw & 0x7FFF;
    return (raw & 0x8000) ? -mag : mag;
}
