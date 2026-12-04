"""Compile the real servo/drive C code with fake UART/time, then run regressions.

Windows: python tests/run_host_tests.py [--zig PATH]
No ESP32 or changes to the installed toolchain are required.
"""
import argparse
import ctypes
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_ZIG = ROOT/'tools/.host-toolchain/ziglang/zig.exe'
STUBS = {
    'sdkconfig.h': '',
    'string.h': '#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t);\nvoid *memmove(void *, const void *, size_t);\n',
    'esp_timer.h': '#include <stdint.h>\nint64_t esp_timer_get_time(void);\n',
    'esp_rom_sys.h': '#include <stdint.h>\nvoid esp_rom_delay_us(uint32_t);\n',
    'driver/gpio.h': '',
    'esp_err.h': '#define ESP_OK 0\n#define ESP_ERROR_CHECK(x) ((void)(x))\n',
    'esp_log.h': '#define ESP_LOGI(...) ((void)0)\n#define ESP_LOGW(...) ((void)0)\n#define ESP_LOGE(...) ((void)0)\n',
    'freertos/FreeRTOS.h': '#include <stdint.h>\ntypedef unsigned TickType_t;\n#define pdMS_TO_TICKS(x) ((x)/10)\n#define pdTRUE 1\n',
    'freertos/task.h': '#include "FreeRTOS.h"\nvoid vTaskDelay(TickType_t);\n',
    'driver/uart.h': '''#include <stddef.h>
#include <stdint.h>
#define UART_NUM_1 1
#define GPIO_NUM_17 17
#define GPIO_NUM_18 18
#define UART_DATA_8_BITS 8
#define UART_PARITY_DISABLE 0
#define UART_STOP_BITS_1 1
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_DEFAULT 0
#define UART_PIN_NO_CHANGE -1
typedef struct { int baud_rate,data_bits,parity,stop_bits,flow_ctrl,source_clk; } uart_config_t;
int uart_driver_install(int,int,int,int,void*,int);
int uart_param_config(int,const uart_config_t*);
int uart_set_pin(int,int,int,int,int);
int uart_write_bytes(int,const void*,size_t);
int uart_read_bytes(int,void*,unsigned,unsigned);
int uart_flush_input(int);
int uart_wait_tx_done(int,unsigned);
''',
}

def main():
    p = argparse.ArgumentParser()
    p.add_argument('--zig', default=str(DEFAULT_ZIG))
    p.add_argument('--allow-voltage-alarm', action='store_true')
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='chassis-tests-') as tmp:
        tmp = pathlib.Path(tmp)
        for name, source in STUBS.items():
            path = tmp / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(source)
        if args.allow_voltage_alarm:
            (tmp/'sdkconfig.h').write_text('#define CONFIG_CHASSIS_ALLOW_VOLTAGE_ALARM 1\n')
        sources = [ROOT/'main/servo.c', ROOT/'main/drive.c', ROOT/'tests/host_harness.c']
        if (ROOT/'main/command.c').exists():
            sources.append(ROOT/'main/command.c')
        sources.extend([ROOT/'main/remote.c', ROOT/'tests/remote_harness.c'])
        dll = tmp/'regressions.dll'
        subprocess.run([args.zig, 'cc', '-shared', '-std=c11', '-fno-builtin', '-O0',
                        '-I'+str(tmp), '-I'+str(ROOT/'main'),
                        *map(str, sources), '-o', str(dll)], check=True)
        lib = ctypes.CDLL(str(dll))
        tests = ['valid_frame', 'error_frame', 'fragmented_frame', 'truncated_frame',
                 'bad_checksum', 'immediate_stop', 'timeout_stop', 'communication_fault',
                 'long_dt', 'tiny_dt', 'invalid_lengths', 'wrong_mode',
                 'overtemperature', 'fault_latched', 'speed_encoding',
                 'voltage_alarm', 'mixed_voltage_alarm', 'corrupt_voltage_alarm']
        tests.extend(['read_retry', 'communication_recovery', 'delayed_power',
                      'unstable_recovery', 'recovery_rechecks_mode', 'recovery_zero_readback',
                      'servo_error_latched', 'temperature_latched'])
        if (ROOT/'main/command.c').exists():
            tests.append('commands')
        tests.extend('remote_'+name for name in ['expiry','stop_order','latest','owner','estop','release','invalid','heartbeat'])
        failed = []
        for name in tests:
            code = getattr(lib, 'test_'+name)()
            print(('PASS' if code == 0 else 'FAIL') + ' ' + name + (f' ({code})' if code else ''))
            if code:
                failed.append(name)
        # Release the DLL so TemporaryDirectory can delete it on Windows.
        ctypes.windll.kernel32.FreeLibrary(ctypes.c_void_p(lib._handle))
        if failed:
            raise SystemExit(f'{len(failed)} regression(s) failed')

if __name__ == '__main__':
    main()
