#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "sdkconfig.h"
#include "remote.h"
#include "drive.h"
#include "web.h"

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static remote_t remote;
static bool tcp_connected;
static drive_status_t snapshot[2];
static uint8_t snapshot_fault;
extern const unsigned char page_start[] asm("_binary_index_html_start");
extern const unsigned char page_end[] asm("_binary_index_html_end");

static esp_err_t open_socket(httpd_handle_t server, int fd)
{
    /* HTTP response headers/body are separate small writes. Nagle plus a
     * client's delayed ACK otherwise adds hundreds of ms to control replies. */
    int enabled = 1;
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) == 0 ? ESP_OK : ESP_FAIL;
}

bool web_claim_tcp(void)
{
    portENTER_CRITICAL(&mux);
    remote_expire(&remote, esp_timer_get_time());
    bool allowed = !tcp_connected && !remote.token && !remote.locked && !remote.stop_pending;
    if (allowed) tcp_connected = true;
    portEXIT_CRITICAL(&mux);
    return allowed;
}

void web_release_tcp(void)
{
    portENTER_CRITICAL(&mux);
    tcp_connected = false;
    portEXIT_CRITICAL(&mux);
}

bool web_tcp_motion_allowed(void)
{
    portENTER_CRITICAL(&mux);
    bool allowed = !remote.token && !remote.locked && !remote.stop_pending;
    portEXIT_CRITICAL(&mux);
    return allowed;
}

void web_update(void)
{
    command_t cmd;
    portENTER_CRITICAL(&mux);
    /* A recovered link must never resume a pre-fault browser session. */
    if (drive_fault()) remote_stop(&remote, remote.locked);
    bool have = remote_take(&remote, esp_timer_get_time(), &cmd);
    snapshot[0] = *drive_status(0);
    snapshot[1] = *drive_status(1);
    snapshot_fault = drive_fault();
    portEXIT_CRITICAL(&mux);
    if (have) {
        if (cmd.kind == 'S') drive_stop();
        else drive_set_joystick(cmd.first, cmd.second);
    }
}

static esp_err_t json(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static bool same_origin(httpd_req_t *req)
{
    if (!httpd_req_get_hdr_value_len(req, "Origin")) return true;
    char origin[96], host[64], expected[80];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    snprintf(expected, sizeof(expected), "http://%s", host);
    return strcmp(origin, expected) == 0;
}

static esp_err_t page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_send(req, (const char *)page_start, page_end - page_start - 1);
}

static esp_err_t status(httpd_req_t *req)
{
    drive_status_t l, r;
    bool owned, locked, tcp;
    uint8_t fault;
    portENTER_CRITICAL(&mux);
    remote_expire(&remote, esp_timer_get_time());
    l = snapshot[0]; r = snapshot[1]; fault = snapshot_fault;
    owned = remote.token != 0; locked = remote.locked; tcp = tcp_connected;
    portEXIT_CRITICAL(&mux);
#ifdef CONFIG_CHASSIS_ALLOW_VOLTAGE_ALARM
    const int bench = 1;
#else
    const int bench = 0;
#endif
    char body[512];
    snprintf(body, sizeof(body),
             "{\"fault\":%u,\"owner\":%s,\"locked\":%s,\"tcp\":%s,\"bench\":%s,"
             "\"left\":{\"valid\":%s,\"position\":%d,\"speed\":%d,\"voltage\":%d,\"temperature\":%d},"
             "\"right\":{\"valid\":%s,\"position\":%d,\"speed\":%d,\"voltage\":%d,\"temperature\":%d}}",
             fault, owned ? "true" : "false", locked ? "true" : "false", tcp ? "true" : "false", bench ? "true" : "false",
             l.valid ? "true" : "false", l.position, l.speed, l.voltage, l.temperature,
             r.valid ? "true" : "false", r.position, r.speed, r.voltage, r.temperature);
    return json(req, "200 OK", body);
}

static esp_err_t claim(httpd_req_t *req)
{
    if (!same_origin(req)) return json(req, "403 Forbidden", "{\"error\":\"origin\"}");
    if (req->content_len) return json(req, "400 Bad Request", "{\"error\":\"body\"}");
    uint64_t token = ((uint64_t)esp_random() << 32) | esp_random();
    if (!token) token = 1;
    portENTER_CRITICAL(&mux);
    bool fault = snapshot_fault != 0;
    bool ok = !fault && !tcp_connected && remote_claim(&remote, token, esp_timer_get_time());
    portEXIT_CRITICAL(&mux);
    if (!ok) return json(req, "409 Conflict", fault ? "{\"error\":\"fault\"}" : "{\"error\":\"busy\"}");
    char body[72];
    snprintf(body, sizeof(body), "{\"token\":\"%016" PRIx64 "\",\"lease_ms\":600}", token);
    return json(req, "200 OK", body);
}

static esp_err_t stop(httpd_req_t *req)
{
    if (!same_origin(req)) return json(req, "403 Forbidden", "{\"error\":\"origin\"}");
    portENTER_CRITICAL(&mux);
    remote_stop(&remote, true);
    portEXIT_CRITICAL(&mux);
    return json(req, "200 OK", "{\"ok\":true}");
}

static bool parse_request(const char *body, uint64_t *token, uint32_t *sequence, command_t *cmd)
{
    *token = 0;
    for (int i = 0; i < 16; ++i) {
        char c = *body++;
        unsigned value;
        if (c >= '0' && c <= '9') value = c - '0';
        else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
        else return false;
        *token = (*token << 4) | value;
    }
    if (*body++ != ' ' || *body < '0' || *body > '9') return false;
    uint64_t seq = 0;
    while (*body >= '0' && *body <= '9') {
        seq = seq * 10 + (*body++ - '0');
        if (seq > UINT32_MAX) return false;
    }
    if (*body++ != ' ') return false;
    *sequence = (uint32_t)seq;
    if ((body[0] == 'H' || body[0] == 'R') && body[1] == '\0') {
        *cmd = (command_t){ .kind = body[0] };
        return true;
    }
    return command_parse(body, cmd) && (cmd->kind == 'J' || cmd->kind == 'S');
}

static esp_err_t command(httpd_req_t *req)
{
    if (!same_origin(req)) return json(req, "403 Forbidden", "{\"error\":\"origin\"}");
    char body[97];
    if (!req->content_len || req->content_len >= sizeof(body)) {
        /* Let HTTPD purge the remaining body after the handler. Closing before
         * it is consumed can reset the socket before the error response arrives. */
        return json(req, "400 Bad Request", "{\"error\":\"length\"}");
    }
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) return ESP_FAIL;
        got += n;
    }
    if (memchr(body, 0, got)) return json(req, "400 Bad Request", "{\"error\":\"command\"}");
    body[got] = 0;
    uint64_t token;
    uint32_t sequence;
    command_t cmd;
    if (!parse_request(body, &token, &sequence, &cmd))
        return json(req, "400 Bad Request", "{\"error\":\"command\"}");
    portENTER_CRITICAL(&mux);
    if (snapshot_fault) remote_stop(&remote, remote.locked);
    remote_result_t result = remote_submit(&remote, token, sequence, cmd, esp_timer_get_time());
    portEXIT_CRITICAL(&mux);
    switch (result) {
    case REMOTE_OK: return json(req, "200 OK", "{\"ok\":true}");
    case REMOTE_STALE: return json(req, "409 Conflict", "{\"error\":\"stale\"}");
    case REMOTE_INVALID: return json(req, "400 Bad Request", "{\"error\":\"command\"}");
    default: return json(req, "403 Forbidden", "{\"error\":\"session\"}");
    }
}

void web_init(void)
{
    web_update();
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 1;
    config.send_wait_timeout = 1;
    config.open_fn = open_socket;
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = page },
        { .uri = "/api/status", .method = HTTP_GET, .handler = status },
        { .uri = "/api/session", .method = HTTP_POST, .handler = claim },
        { .uri = "/api/command", .method = HTTP_POST, .handler = command },
        { .uri = "/api/stop", .method = HTTP_POST, .handler = stop },
    };
    for (unsigned i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i)
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    ESP_LOGI("web", "Phone remote: http://192.168.4.1");
}
