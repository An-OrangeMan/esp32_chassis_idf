/* 差速底盘运动学 + 速度斜坡 + 通信超时保护 */
#include "drive.h"
#include "servo.h"
#include "esp_timer.h"
#include "esp_log.h"

#define RAMP_STEP_PER_S     7000   /* 每秒允许的速度变化，约 0.5s 到最高速 */
#define WRITE_INTERVAL_US   10000  /* 10ms 下发一次速度（100Hz） */
#define DEFAULT_TIMEOUT_MS  600    /* 超时自动停车 */
#define TEMP_MAX_C          65

static int16_t  target_l, target_r;   /* 目标轮速（步/秒） */
static int16_t  cur_l, cur_r;         /* 当前轮速（斜坡后） */
static int64_t  last_cmd_us;
static int64_t  last_write_us;
static uint32_t timeout_ms = DEFAULT_TIMEOUT_MS;
static uint8_t  fault;
static int64_t ramp_remainder;
static drive_status_t status[2];
static const uint8_t servo_ids[2] = { SERVO_LEFT, SERVO_RIGHT };
static int64_t healthy_since_us;
static unsigned healthy_samples;
#define COMM_FAULTS 0x03
#define RECOVERY_STABLE_US 500000

static void latch_fault(uint8_t bits)
{
    if ((fault & bits) != bits) ESP_LOGE("drive", "fault=0x%02x; communication faults retry after stable feedback", fault | bits);
    fault |= bits;
    healthy_samples = 0;
    healthy_since_us = 0;
}

static void read_fault(unsigned wheel)
{
    uint8_t bits = 1u << wheel;
    if (servo_last_read_error() == SERVO_READ_STATUS) bits |= 0x80;
    if (servo_last_read_error() == SERVO_READ_IO) bits |= 0x40;
    latch_fault(bits);
}

static bool check_modes(void)
{
    bool ok = true;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t mode;
        if (servo_read(servo_ids[i], SMS_ADDR_MODE, 1, &mode) != 1) {
            ESP_LOGE("drive", "id=%u mode read failed", servo_ids[i]);
            read_fault(i);
            ok = false;
        } else if (mode != 1) {
            ESP_LOGE("drive", "id=%u mode=%u (expected 1)", servo_ids[i], mode);
            latch_fault(1u << (i + 4));
            ok = false;
        }
    }
    return ok;
}

static bool prepare_servos(void)
{
    /* Re-run after delayed power/reconnection: verify zero target before torque. */
    uint8_t one = 1, acc = 50;
    drive_stop();
    if (fault & ~COMM_FAULTS) return false;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t goal[2];
        if (servo_read(servo_ids[i], SMS_ADDR_GOAL_SPEED, 2, goal) != 2) {
            read_fault(i);
            return false;
        }
        if (goal[0] || goal[1]) { latch_fault(0x40); return false; }
    }
    /* IDs/modes are configured externally. Never rewrite their EEPROM. */
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t torque = 0;
        if (!servo_write(servo_ids[i], SMS_ADDR_ACC, &acc, 1) ||
            !servo_write(servo_ids[i], SMS_ADDR_TORQUE_ENABLE, &one, 1)) {
            latch_fault(0x40);
            return false;
        }
        if (servo_read(servo_ids[i], SMS_ADDR_TORQUE_ENABLE, 1, &torque) != 1) {
            read_fault(i);
            return false;
        }
        if (torque != 1) { latch_fault(0x40); return false; }
    }
    drive_stop();
    return !(fault & ~COMM_FAULTS);
}

const drive_status_t *drive_status(unsigned wheel)
{
    return wheel < 2 ? &status[wheel] : 0;
}

static int16_t clamp_speed(int32_t v)
{
    if (v > MAX_SPEED_STEPS) v = MAX_SPEED_STEPS;
    if (v < -MAX_SPEED_STEPS) v = -MAX_SPEED_STEPS;
    return (int16_t)v;
}

static void ramp(int16_t *cur, int16_t tgt, int32_t step)
{
    int32_t next = *cur;
    if (*cur < tgt) {
        next += step;
        if (next > tgt) next = tgt;
    } else if (*cur > tgt) {
        next -= step;
        if (next < tgt) next = tgt;
    }
    *cur = (int16_t)next;
}

void drive_init(void)
{
    target_l = target_r = cur_l = cur_r = 0;
    fault = 0;
    healthy_samples = 0;
    healthy_since_us = 0;
    for (unsigned i = 0; i < 2; ++i) status[i] = (drive_status_t){0};
    timeout_ms = DEFAULT_TIMEOUT_MS;
    ramp_remainder = 0;
    last_cmd_us = esp_timer_get_time();
    last_write_us = last_cmd_us;

    drive_stop(); /* Clear retained speed before enabling torque. */
    check_modes();
    drive_health_check();
    if (fault) return;
    prepare_servos();
    ESP_LOGI("drive", "startup check complete, fault=0x%02x", fault);
}

void drive_set_joystick(int x, int y)
{
    if (fault) return;
    float v, turn, steps_per_mm;
    int32_t sl, sr;

    if (x > 100) x = 100; else if (x < -100) x = -100;
    if (y > 100) y = 100; else if (y < -100) y = -100;

    v = (float)x / 100.0f * MAX_LINEAR_MM_S;
    turn = (float)y / 100.0f * MAX_TURN_MM_S;
    steps_per_mm = (float)STEPS_PER_REV / (3.14159265f * WHEEL_DIAMETER_MM);

    sl = (int32_t)((v + turn) * steps_per_mm) * WHEEL_DIR_LEFT;
    sr = (int32_t)((v - turn) * steps_per_mm) * WHEEL_DIR_RIGHT;

    target_l = clamp_speed(sl);
    target_r = clamp_speed(sr);
    last_cmd_us = esp_timer_get_time();
}

void drive_set_wheel(int l, int r)
{
    if (fault) return;
    target_l = clamp_speed(l);
    target_r = clamp_speed(r);
    last_cmd_us = esp_timer_get_time();
}

void drive_stop(void)
{
    target_l = target_r = cur_l = cur_r = 0;
    ramp_remainder = 0;
    int ok = servo_set_speed(SERVO_LEFT, 0);
    ok &= servo_set_speed(SERVO_RIGHT, 0);
    if (!ok) latch_fault(0x40);
    last_write_us = esp_timer_get_time();
}

void drive_set_timeout(uint32_t ms)
{
    if (ms >= 50 && ms <= 5000) timeout_ms = ms;
}

uint8_t drive_fault(void)
{
    return fault;
}

void drive_update(int64_t dt_us)
{
    int64_t now = esp_timer_get_time();

    /* 超时保护 + 故障保护 */
    if (fault || now - last_cmd_us >= (int64_t)timeout_ms * 1000) {
        if (cur_l || cur_r || target_l || target_r || now - last_write_us >= WRITE_INTERVAL_US)
            drive_stop();
        return;
    }

    if (dt_us < 0) dt_us = 0;
    if (dt_us > 1000000) dt_us = 1000000;
    int64_t scaled = (int64_t)RAMP_STEP_PER_S * dt_us + ramp_remainder;
    int32_t step = (int32_t)(scaled / 1000000);
    ramp_remainder = scaled % 1000000;
    ramp(&cur_l, target_l, step);
    ramp(&cur_r, target_r, step);

    if (esp_timer_get_time() - last_write_us >= WRITE_INTERVAL_US) {
        last_write_us = esp_timer_get_time();
        int ok = servo_set_speed(SERVO_LEFT, servo_encode_speed(cur_l));
        ok &= servo_set_speed(SERVO_RIGHT, servo_encode_speed(cur_r));
        if (!ok) { latch_fault(0x40); drive_stop(); }
    }
}

void drive_health_check(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t d[8]; /* position 56..57, speed 58..59, load 60..61, V 62, T 63 */
        status[i].valid = servo_read(servo_ids[i], SMS_ADDR_PRESENT_POS, sizeof(d), d) == sizeof(d);
        if (!status[i].valid) {
            read_fault(i);
            drive_stop();
            continue;
        }
        status[i].position = d[0] | ((uint16_t)d[1] << 8);
        status[i].speed = servo_decode_speed(d[2] | ((uint16_t)d[3] << 8));
        status[i].voltage = d[6];
        status[i].temperature = d[7];
        if (d[7] >= TEMP_MAX_C) {
            latch_fault(1u << (i + 2));
            drive_stop();
        }
    }
    /* Recover only transport faults after consecutive healthy polls. Commands
     * were zeroed on failure; web/TCP owners are revoked by the control loop. */
    if (fault && !(fault & ~COMM_FAULTS) && status[0].valid && status[1].valid) {
        int64_t now = esp_timer_get_time();
        if (!healthy_samples) healthy_since_us = now;
        ++healthy_samples;
        if (healthy_samples >= 5 && now - healthy_since_us >= RECOVERY_STABLE_US &&
            check_modes() && prepare_servos()) {
            fault = 0;
            healthy_samples = 0;
            last_cmd_us = esp_timer_get_time();
            ESP_LOGI("drive", "communication recovered; modes/zero targets/torque verified; enable remote again");
        }
    } else {
        healthy_samples = 0;
        healthy_since_us = 0;
    }
}
