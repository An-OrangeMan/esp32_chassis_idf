/* ESP32-S3 二轮差速底盘 —— 原生 ESP-IDF
 * 舵机：2× STS3215，UART1 (GPIO17 TX / GPIO18 RX) @ 1Mbps，经 Bus Servo Adapter (A)
 * 遥控：WiFi SoftAP + TCP (192.168.4.1:8888)
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "servo.h"
#include "drive.h"
#include "net.h"
#include "web.h"

static const char *TAG = "chassis";

void app_main(void)
{
    ESP_LOGI(TAG, "servo init");
    servo_init();
    drive_init();

    ESP_LOGI(TAG, "wifi + tcp init");
    net_init();
    web_init();

    int client_fd = -1;
    int64_t last = esp_timer_get_time();
    int64_t last_health = last;

    while (1) {
        int64_t now = esp_timer_get_time();
        int64_t dt_us = now - last;
        last = now;
        web_update();

        /* 接受 / 处理客户端 */
        if (client_fd >= 0 && drive_fault()) {
            close(client_fd);
            client_fd = -1;
            drive_stop();
            web_release_tcp();
            ESP_LOGW(TAG, "fault: TCP control released; reconnect after recovery");
        }
        if (client_fd < 0) {
            client_fd = net_accept_pending();
        }
        if (client_fd >= 0) {
            if (net_process(client_fd) < 0) {
                close(client_fd);
                client_fd = -1;
                drive_stop();
                web_release_tcp();
                ESP_LOGI(TAG, "client disconnected, stop");
            }
        }

        /* 控制：斜坡 + 周期下发速度（内部按 10ms 节拍） */
        drive_update(dt_us);

        /* 10Hz status poll; telemetry uses the cached result. */
        if (now - last_health >= 100000) {
            last_health = now;
            drive_health_check();
        }

        static int64_t last_log;
        if (now - last_log >= 1000000) {
            last_log = now;
            if (drive_fault()) {
                uint8_t limits[3];
                /* Read-only diagnostics: keep protection thresholds unchanged. */
                servo_read(SERVO_LEFT, SMS_ADDR_MAX_TEMP, sizeof(limits), limits);
                servo_read(SERVO_RIGHT, SMS_ADDR_MAX_TEMP, sizeof(limits), limits);
            }
            const drive_status_t *l = drive_status(0), *r = drive_status(1);
            ESP_LOGI(TAG, "L ok=%d pos=%d speed=%d V=%d T=%d | R ok=%d pos=%d speed=%d V=%d T=%d | fault=0x%02x",
                     l->valid, l->position, l->speed, l->voltage, l->temperature,
                     r->valid, r->position, r->speed, r->voltage, r->temperature, drive_fault());
        }
        vTaskDelay(1); /* pdMS_TO_TICKS(1) is zero with the default 100Hz tick. */
    }
}
