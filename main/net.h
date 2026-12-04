/* WiFi SoftAP + TCP 服务器 + 命令解析 */
#pragma once
#include <stdint.h>

void net_init(void);            /* 初始化 WiFi 热点 + TCP 监听 */
int  net_accept_pending(void);  /* 非阻塞 accept，返回新客户端 fd 或 -1 */
int  net_process(int fd);       /* 非阻塞读取解析，返回 0 正常，-1 表示断开 */
