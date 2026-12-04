/* WiFi SoftAP + TCP 服务器 + 命令解析
 *
 * 协议（ASCII，以 \n 结尾，与 STM32/Arduino 版一致）：
 *   J <x> <y>  摇杆 x∈[-100,100] 前进正，y∈[-100,100] 右转正
 *   W <l> <r>  直接左右轮速（步/秒）
 *   T <ms>     超时时间
 *   S          停车
 *   ?          遥测
 */
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "net.h"
#include "drive.h"
#include "servo.h"
#include "command.h"
#include "web.h"

#define AP_SSID   "chassis"
#define AP_PASS   "12345678"
#define TCP_PORT  8888

static const char *TAG = "net";

static int  listen_sock = -1;
static char line[32];
static int  line_len = 0;
static bool discard_line;
static bool reply_failed;

static void reply(int fd, const char *data, size_t length)
{
    /* A stalled reader must not block the control loop. Close on a partial reply. */
    if (send(fd, data, length, MSG_DONTWAIT) != (int)length) reply_failed = true;
}

static void send_ok(int fd)
{
    reply(fd, "ok\r\n", 4);
}

static void send_telemetry(int fd)
{
    const drive_status_t *l = drive_status(0), *r = drive_status(1);
    char buf[160];
    int len = snprintf(buf, sizeof(buf), "P %d %d SP %d %d V %d T %d V2 %d T2 %d F %u OK %u\r\n",
                       l->valid ? l->position : -1, r->valid ? r->position : -1,
                       l->valid ? l->speed : 0, r->valid ? r->speed : 0,
                       l->valid ? l->voltage : -1, l->valid ? l->temperature : -1,
                       r->valid ? r->voltage : -1, r->valid ? r->temperature : -1,
                       drive_fault(), (unsigned)l->valid | ((unsigned)r->valid << 1));
    if (len > 0 && len < sizeof(buf)) reply(fd, buf, (size_t)len);
    else reply_failed = true;
}

static void parse_line(int fd, const char *s)
{
    command_t cmd;
    if (!command_parse(s, &cmd)) {
        reply(fd, "err command\r\n", 13);
        return;
    }
    if ((cmd.kind == 'J' || cmd.kind == 'W') && drive_fault()) {
        reply(fd, "err fault\r\n", 11);
        return;
    }
    if ((cmd.kind == 'J' || cmd.kind == 'W' || cmd.kind == 'T') && !web_tcp_motion_allowed()) {
        reply(fd, "err busy\r\n", 10);
        return;
    }
    switch (cmd.kind) {
    case 'J': drive_set_joystick(cmd.first, cmd.second); break;
    case 'W': drive_set_wheel(cmd.first, cmd.second); break;
    case 'T': drive_set_timeout((uint32_t)cmd.first); break;
    case 'S': drive_stop(); break;
    case '?': send_telemetry(fd); return;
    }
    send_ok(fd);
}

void net_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* WiFi SoftAP */
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));

    wifi_config_t wc = { 0 };
    wc.ap.ssid_len = strlen(AP_SSID);
    memcpy(wc.ap.ssid, AP_SSID, wc.ap.ssid_len);
    memcpy(wc.ap.password, AP_PASS, strlen(AP_PASS));
    wc.ap.max_connection = 4;
    wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "SoftAP started: %s, ip 192.168.4.1", AP_SSID);

    /* TCP 监听 socket（非阻塞） */
    listen_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_sock < 0) {
        ESP_LOGE(TAG, "socket failed");
        return;
    }
    int opt = 1;
    if (setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0 ||
        fcntl(listen_sock, F_SETFL, O_NONBLOCK) < 0) goto fail;

    struct sockaddr_in addr = { 0 };
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(TCP_PORT);
    if (bind(listen_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind failed");
        goto fail;
    }
    if (listen(listen_sock, 1) < 0) goto fail;
    ESP_LOGI(TAG, "TCP listening on port %d", TCP_PORT);
    return;
fail:
    ESP_LOGE(TAG, "TCP setup failed: errno=%d", errno);
    close(listen_sock);
    listen_sock = -1;
}

int net_accept_pending(void)
{
    if (listen_sock < 0) return -1;
    int fd = accept(listen_sock, NULL, NULL);
    if (fd < 0) return -1;
    if (drive_fault() || !web_claim_tcp()) { close(fd); return -1; }
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) { close(fd); web_release_tcp(); return -1; }
    line_len = 0;
    discard_line = reply_failed = false;
    drive_stop();               /* 新连接先停车 */
    ESP_LOGI(TAG, "client connected");
    return fd;
}

int net_process(int fd)
{
    char buf[64];
    int n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
    if (n == 0) return -1;                      /* 对端关闭 */
    if (n < 0) {
        if (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR) return 0;
        return -1;                              /* 其他错误 */
    }

    for (int i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n') {
            if (discard_line) reply(fd, "err command\r\n", 13);
            else if (line_len > 0) {
                line[line_len] = '\0';
                parse_line(fd, line);
            }
            line_len = 0;
            discard_line = false;
        } else if (c != '\r' && !discard_line) {
            if (line_len == sizeof(line) - 1 || (c != '\t' && (c < ' ' || c > '~')))
                discard_line = true;
            else line[line_len++] = c;
        }
        if (reply_failed) return -1;
    }
    return 0;
}
