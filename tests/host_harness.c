#include <stdint.h>
#include <stddef.h>
#include "servo.h"
#include "drive.h"
#include "driver/uart.h"
#include "command.h"
#include "sdkconfig.h"

#define TEST __declspec(dllexport) int
static int64_t clock_us;
static uint8_t rx[64];
static unsigned rx_len, rx_at;
static int fragment, error_status, no_reply, truncate_reply, corrupt;
static int wrong_mode, hot_servo;
static int speeds[3];
static int total_write_bytes;
static int dropped_reads, read_requests, torque_writes, bad_goal_readback;

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d=dst; const uint8_t *s=src;
    while (n--) *d++=*s++;
    return dst;
}
void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d=dst; const uint8_t *s=src;
    if (d < s) return memcpy(dst,src,n);
    while (n) { --n; d[n]=s[n]; }
    return dst;
}
int64_t esp_timer_get_time(void) { return clock_us; }
void vTaskDelay(unsigned ticks) { clock_us += ticks*10000; }
void esp_rom_delay_us(uint32_t us) { /* Bus settling does not advance control-test time. */ }
int uart_driver_install(int a,int b,int c,int d,void *e,int f) { return 0; }
int uart_param_config(int a,const uart_config_t *b) { return 0; }
int uart_set_pin(int a,int b,int c,int d,int e) { return 0; }
int uart_wait_tx_done(int a,unsigned b) { return 0; }
int uart_flush_input(int a) { rx_len=rx_at=0; return 0; }
int uart_write_bytes(int port,const void *data,size_t n) {
    const uint8_t *p=data;
    total_write_bytes += (int)n;
    if (p[4]==3 && p[5]==SMS_ADDR_GOAL_SPEED && p[2]<=2)
        speeds[p[2]]=servo_decode_speed(p[6]|((uint16_t)p[7]<<8));
    if (p[4]==3 && p[5]==SMS_ADDR_TORQUE_ENABLE) ++torque_writes;
    if (p[4]!=2) return (int)n;
    ++read_requests;
    if (no_reply) return (int)n;
    if (dropped_reads) { --dropped_reads; return (int)n; }
    rx[0]=rx[1]=255; rx[2]=p[2]; rx[3]=p[6]+2; rx[4]=(uint8_t)error_status;
    uint8_t sum=rx[2]+rx[3]+rx[4];
    for (int i=0;i<p[6];++i) {
        int addr=p[5]+i;
        rx[5+i]=addr==SMS_ADDR_MODE ? (wrong_mode ? 0 : 1) : addr==SMS_ADDR_PRESENT_TEMP ? (hot_servo==p[2] ? 70 : 25) :
            addr==SMS_ADDR_PRESENT_VOLT ? 120 : addr==SMS_ADDR_TORQUE_ENABLE ? 1 :
            addr==SMS_ADDR_GOAL_SPEED ? bad_goal_readback : 0;
        sum+=rx[5+i];
    }
    rx[5+p[6]]=(uint8_t)(~sum) ^ (corrupt ? 1 : 0);
    rx_at=0; rx_len=p[6]+6-(truncate_reply ? 1 : 0);
    return (int)n;
}
int uart_read_bytes(int port,void *dst,unsigned n,unsigned ticks) {
    clock_us+=100;
    unsigned left=rx_len-rx_at;
    if (n>left) n=left;
    if (fragment && n>2) n=2;
    memcpy(dst,rx+rx_at,n); rx_at+=n;
    if (!n) clock_us+=ticks*10000;
    return (int)n;
}
static void reset(void) {
    clock_us=1000000; rx_len=rx_at=0;
    fragment=error_status=no_reply=truncate_reply=corrupt=0;
    wrong_mode=hot_servo=0;
    speeds[1]=speeds[2]=0; total_write_bytes=0;
    dropped_reads=read_requests=torque_writes=bad_goal_readback=0;
}
TEST test_valid_frame(void) { reset(); uint8_t d=0; return !(servo_read(1,63,1,&d)==1 && d==25); }
TEST test_error_frame(void) { reset(); error_status=4; uint8_t d=99; return servo_read(1,63,1,&d)!=0 || d!=99; }
TEST test_voltage_alarm(void) {
    reset(); error_status=1; uint8_t d=99;
#ifdef CONFIG_CHASSIS_ALLOW_VOLTAGE_ALARM
    return servo_read(1,63,1,&d)!=1 || d!=25;
#else
    return servo_read(1,63,1,&d)!=0 || d!=99;
#endif
}
TEST test_mixed_voltage_alarm(void) { reset(); error_status=5; uint8_t d=99; return servo_read(1,63,1,&d)!=0 || d!=99; }
TEST test_corrupt_voltage_alarm(void) { reset(); error_status=1; corrupt=1; uint8_t d=99; return servo_read(1,63,1,&d)!=0 || d!=99; }
TEST test_fragmented_frame(void) { reset(); fragment=1; uint8_t d=0; return !(servo_read(1,63,1,&d)==1 && d==25); }
TEST test_truncated_frame(void) { reset(); truncate_reply=1; uint8_t d=99; return servo_read(1,63,1,&d)!=0 || d!=99; }
TEST test_bad_checksum(void) { reset(); corrupt=1; uint8_t d=99; return servo_read(1,63,1,&d)!=0 || d!=99; }
static void moving(void) {
    reset(); drive_init(); drive_set_wheel(1000,-1000);
    clock_us+=200000; drive_update(200000);
}
TEST test_immediate_stop(void) { moving(); if (!speeds[1]) return 2; drive_stop(); return speeds[1]!=0 || speeds[2]!=0; }
TEST test_timeout_stop(void) { moving(); clock_us+=601000; drive_update(1000); return speeds[1]!=0 || speeds[2]!=0; }
TEST test_communication_fault(void) { moving(); no_reply=1; drive_health_check(); return !drive_fault() || speeds[1]!=0 || speeds[2]!=0; }
TEST test_long_dt(void) { moving(); drive_set_timeout(5000); drive_set_wheel(3400,-3400); clock_us+=4900000; drive_update(4900000); return speeds[1]!=3400 || speeds[2]!=-3400; }
TEST test_tiny_dt(void) { reset(); drive_init(); drive_set_wheel(1000,-1000); for(int i=0;i<1000;i++) { clock_us+=10; drive_update(10); } return speeds[1]>71 || speeds[1]<69; }
TEST test_invalid_lengths(void) { reset(); uint8_t d[32]; return servo_read(1,56,27,d)!=0 || servo_read(1,56,0,d)!=0 || servo_write(1,40,d,10)!=0 || total_write_bytes!=0; }
TEST test_wrong_mode(void) { reset(); wrong_mode=1; drive_init(); drive_set_wheel(1000,1000); clock_us+=200000; drive_update(200000); return !drive_fault() || speeds[1]!=0 || speeds[2]!=0; }
TEST test_overtemperature(void) { moving(); hot_servo=2; drive_health_check(); return !(drive_fault() & 8) || speeds[1]!=0 || speeds[2]!=0; }
TEST test_fault_latched(void) { moving(); no_reply=1; drive_health_check(); no_reply=0; drive_health_check(); drive_set_wheel(1000,1000); clock_us+=200000; drive_update(200000); return !drive_fault() || speeds[1]!=0 || speeds[2]!=0; }
static void healthy_polls(int count) {
    for (int i=0; i<count; ++i) { clock_us+=100000; drive_health_check(); }
}
TEST test_read_retry(void) {
    reset(); dropped_reads=1; uint8_t d=99;
    return servo_read(1,63,1,&d)!=1 || d!=25 || read_requests!=2;
}
TEST test_communication_recovery(void) {
    moving(); no_reply=1; drive_health_check();
    if (!drive_fault() || speeds[1] || speeds[2]) return 1;
    no_reply=0; healthy_polls(3);
    if (!drive_fault()) return 2;
    healthy_polls(5);
    if (drive_fault()) return 3;
    clock_us+=20000; drive_update(20000);
    if (speeds[1] || speeds[2]) return 4; /* Old motion must not restart. */
    drive_set_wheel(150,-150); clock_us+=50000; drive_update(50000);
    return speeds[1]!=150 || speeds[2]!=-150;
}
TEST test_delayed_power(void) {
    reset(); no_reply=1; drive_init();
    if (!drive_fault() || torque_writes) return 1;
    no_reply=0; healthy_polls(8);
    return drive_fault()!=0 || torque_writes!=2 || speeds[1] || speeds[2];
}
TEST test_unstable_recovery(void) {
    moving(); no_reply=1; drive_health_check(); no_reply=0;
    healthy_polls(4); no_reply=1; drive_health_check(); no_reply=0;
    healthy_polls(3);
    if (!drive_fault()) return 1;
    healthy_polls(5); return drive_fault()!=0;
}
TEST test_recovery_rechecks_mode(void) {
    moving(); no_reply=1; drive_health_check(); no_reply=0; wrong_mode=1;
    healthy_polls(8);
    if (!(drive_fault() & 0x30)) return 1;
    wrong_mode=0; healthy_polls(8); return !drive_fault();
}
TEST test_recovery_zero_readback(void) {
    moving(); no_reply=1; drive_health_check(); no_reply=0; bad_goal_readback=1;
    healthy_polls(8); return !(drive_fault() & 0x40) || speeds[1] || speeds[2];
}
TEST test_servo_error_latched(void) {
    moving(); error_status=4; drive_health_check(); error_status=0;
    healthy_polls(10); return !drive_fault() || speeds[1] || speeds[2];
}
TEST test_temperature_latched(void) {
    moving(); hot_servo=2; drive_health_check(); hot_servo=0;
    healthy_polls(10); return !(drive_fault() & 8) || speeds[1] || speeds[2];
}
TEST test_speed_encoding(void) { return (uint16_t)servo_encode_speed(-150)!=0x8096 || servo_decode_speed(0x8096)!=-150 || servo_decode_speed((uint16_t)servo_encode_speed(50000))!=32767; }
TEST test_commands(void) {
    command_t cmd;
    const char *bad[]={"J", "J 1", "J x 2", "W 1 2junk", "W 1 2 3", "W1 2", "W 1-2", "S 1", "T -1", "T 5001", "T 49", "W 2147483648 0", "W -2147483649 0", "W 99999999999999999999999 0", "?oops", ""};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++) if(command_parse(bad[i],&cmd)) return (int)i+1;
    if (!command_parse("j +10 -20",&cmd) || cmd.kind!='J' || cmd.first!=10 || cmd.second!=-20) return 100;
    if (!command_parse("W -2147483648 2147483647",&cmd) || cmd.first!=(-2147483647-1)) return 101;
    if (!command_parse("S\t ",&cmd) || !command_parse("?",&cmd) || !command_parse("T 600",&cmd)) return 102;
    return 0;
}
