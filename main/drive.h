/* 差速底盘运动学 + 速度斜坡 + 通信超时保护 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* 底盘参数（暂定，待实车标定） */
#define WHEEL_DIAMETER_MM  65.0f   /* 轮径 */
#define STEPS_PER_REV      4096    /* 一圈步数 */
#define MAX_SPEED_STEPS    3400    /* 舵机最高速 */
#define MAX_LINEAR_MM_S    170.0f  /* 最大线速度 */
#define MAX_TURN_MM_S      170.0f  /* 单侧轮速差，满舵=原地转 */

/* 左右轮安装镜像：实车直行若原地转圈，把其中一个取反 */
#define WHEEL_DIR_LEFT     1
#define WHEEL_DIR_RIGHT    (-1)

void    drive_init(void);
void    drive_set_joystick(int x, int y);  /* x 前进正，y 右转正，±100 */
void    drive_set_wheel(int l, int r);     /* 舵机原始方向，步/秒；不应用镜像变换 */
void    drive_stop(void);
void    drive_set_timeout(uint32_t ms);
void    drive_update(int64_t dt_us);       /* 每控制周期调用，dt 为微秒 */
void    drive_health_check(void);
uint8_t drive_fault(void);

typedef struct {
    int position;
    int speed;
    int voltage;  /* 0.1 V */
    int temperature;
    bool valid;
} drive_status_t;
const drive_status_t *drive_status(unsigned wheel); /* 0=left, 1=right */
/* bit0/1 transport: auto-recover after stable feedback and startup checks.
 * Other faults require reset after repair: bit2/3 temperature, bit4/5 mode,
 * bit6 UART/zero-speed/torque verification, bit7 fatal servo status. */
