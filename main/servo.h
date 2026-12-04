/* STS3215 总线舵机驱动（原生 ESP-IDF / UART driver） */
#pragma once
#include <stdint.h>

#define SERVO_LEFT   1
#define SERVO_RIGHT  2

/* 内存表地址（十进制） */
#define SMS_ADDR_MAX_TEMP       13   /* 后续 14/15 为电压上/下限，单位 0.1V */
#define SMS_ADDR_MODE           33   /* 工作模式：0 位置 / 1 恒速(轮式) */
#define SMS_ADDR_TORQUE_ENABLE  40   /* 扭矩开关 */
#define SMS_ADDR_ACC            41   /* 加速度 */
#define SMS_ADDR_GOAL_SPEED     46   /* 目标速度（符号-幅值） */
#define SMS_ADDR_PRESENT_POS    56   /* 当前位置 */
#define SMS_ADDR_PRESENT_SPEED  58   /* 当前速度（符号-幅值） */
#define SMS_ADDR_PRESENT_VOLT   62   /* 当前电压 0.1V */
#define SMS_ADDR_PRESENT_TEMP   63   /* 当前温度 ℃ */

#define SERVO_MAX_SPEED         3400 /* 实测最高速（步/秒） */

void    servo_init(void);
int     servo_write(uint8_t id, uint8_t addr, const uint8_t *data, uint8_t n);
int     servo_read(uint8_t id, uint8_t addr, uint8_t n, uint8_t *out);
typedef enum {
    SERVO_READ_OK, SERVO_READ_TIMEOUT, SERVO_READ_CHECKSUM,
    SERVO_READ_STATUS, SERVO_READ_IO
} servo_read_error_t;
/* Last read only; all callers run on the single bus/control task. */
servo_read_error_t servo_last_read_error(void);
int     servo_set_speed(uint8_t id, int16_t speed);
int16_t servo_encode_speed(int32_t v);
int32_t servo_decode_speed(uint16_t raw);
