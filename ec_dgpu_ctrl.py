import base64
import ctypes
import os
import subprocess
import sys
import time

# Source: https://gist.github.com/w568w/b2fc5f9d1f4dff13efe751abec27b396

SCRIPT_PATH = os.path.abspath(__file__)

WMI_INSTANCE = 'ACPI\\PNP0C14\\1_1'
WMI_INSTANCE_PREFIX = 'ACPI\\PNP0C14\\1_'

EC_DGPU_ON = 3298534883328
EC_DGPU_OFF = 3298534883329
EC_STATUS = 3298534883330
EC_SUPPORT = 3298534883331

EC_READY = 85
EC_NOT_READY = 170

POLL_INTERVAL = 3.0
MAX_POLLS = 10

PS_EC_TEMPLATE = r"""$ErrorActionPreference = 'Stop'
try {
    $all = Get-CimInstance -Namespace root\WMI -ClassName AcpiTest_MULong
    $inst = $all | Where-Object { [string]$_.InstanceName -eq '__INSTANCE__' } | Select-Object -First 1
    if (-not $inst) {
        $inst = $all | Where-Object { [string]$_.InstanceName -like '__PREFIX__*' } | Select-Object -First 1
    }
    if (-not $inst) { throw 'AcpiTest_MULong instance not found' }
    $r = Invoke-CimMethod -InputObject $inst -MethodName GetSetULong -Arguments @{ Data = [uint64]__DATA__ }
    if (__READ__) { Write-Output ('RET:' + [string]$r.Return) } else { Write-Output 'OK' }
} catch {
    Write-Output ('ERR:' + $_.Exception.Message)
}
"""

PS_NVHAD = r"""$ErrorActionPreference = 'Stop'
try {
    $found = @(Get-CimInstance -ClassName Win32_SoundDevice -Filter "Name = 'NVIDIA High Definition Audio'")
    if ($found.Count -eq 0) { Write-Output 'ABSENT'; exit }
    foreach ($d in $found) {
        if ($d.StatusInfo -eq 3) { Write-Output 'READY'; exit }
    }
    Write-Output 'NOTREADY'
} catch {
    Write-Output ('ERR:' + $_.Exception.Message)
}
"""


def run_ps(script, timeout=120):
    encoded = base64.b64encode(script.encode('utf-16-le')).decode('ascii')
    try:
        proc = subprocess.run(
            ['powershell.exe', '-NoProfile', '-NonInteractive', '-EncodedCommand', encoded],
            capture_output=True,
            text=True,
            timeout=timeout,
            creationflags=0x08000000,
        )
    except subprocess.TimeoutExpired:
        raise RuntimeError('PowerShell 执行超时')
    except OSError as e:
        raise RuntimeError('无法启动 PowerShell: ' + str(e))
    lines = [ln for ln in (proc.stdout or '').splitlines() if ln.strip()]
    if lines:
        return lines[-1].strip()
    err = (proc.stderr or '').strip()
    if err:
        raise RuntimeError('PowerShell 无输出: ' + err)
    raise RuntimeError('PowerShell 无输出')


def _build_ec_script(data, read):
    script = PS_EC_TEMPLATE
    script = script.replace('__INSTANCE__', WMI_INSTANCE)
    script = script.replace('__PREFIX__', WMI_INSTANCE_PREFIX)
    script = script.replace('__DATA__', str(data))
    script = script.replace('__READ__', '$true' if read else '$false')
    return script


def check_nvhad():
    out = run_ps(PS_NVHAD)
    if out in ('READY', 'NOTREADY', 'ABSENT'):
        return out
    raise RuntimeError('检测失败: ' + out)


def ec_read(data):
    out = run_ps(_build_ec_script(data, True))
    if out.startswith('RET:'):
        val = out[4:].strip()
        if val:
            return int(val)
        raise RuntimeError('EC 读取返回空值')
    raise RuntimeError('EC 读取失败: ' + out)


def ec_write(data):
    out = run_ps(_build_ec_script(data, False))
    if out == 'OK':
        return
    raise RuntimeError('EC 写入失败: ' + out)


def show_status():
    print('--- 独显状态检测 ---')
    try:
        nvhad = check_nvhad()
        if nvhad == 'READY':
            print('NVIDIA 音频设备: 已启用（独显当前在运行）')
        elif nvhad == 'NOTREADY':
            print('NVIDIA 音频设备: 存在但未启用（独显驱动未就绪）')
        else:
            print('NVIDIA 音频设备: 不存在（独显已断电或无独显）')
    except Exception as e:
        print('NVIDIA 音频设备: 检测失败 - ' + str(e))
    try:
        st = ec_read(EC_STATUS)
        if st == EC_READY:
            desc = '就绪，可执行切换'
        elif st == EC_NOT_READY:
            desc = '不可用（可能处于独显直连模式或通道未就绪）'
        else:
            desc = '未知'
        print('EC 切换通道: {} (0x{:02X}) - {}'.format(st, st, desc))
    except Exception as e:
        print('EC 切换通道: 读取失败 - ' + str(e))
    try:
        sup = ec_read(EC_SUPPORT)
        print('EC IGPU only 支持位: {}'.format(sup))
    except Exception as e:
        print('EC IGPU only 支持位: 读取失败 - ' + str(e))


def set_dgpu(enable, skip_timer):
    if enable:
        target = EC_DGPU_ON
        print('目标: 开启独显（混合模式，EC=0x30000000000）')
    else:
        target = EC_DGPU_OFF
        print('目标: 关闭独显（集显 only，EC=0x30000000001）')

    if skip_timer:
        print('已跳过定时器检查，直接写入 EC ...')
        ec_write(target)
        print('写入完成。')
        return

    if not enable:
        try:
            nvhad = check_nvhad()
        except Exception as e:
            print('NVHAD 检测失败: ' + str(e) + '，跳过写入（与原版行为一致）。')
            return
        if nvhad == 'NOTREADY':
            print('NVIDIA 音频设备未就绪，跳过写入（与原版行为一致）。')
            return

    print('定时器模式: 每 {:.0f} 秒轮询 EC 状态，最多 {} 次 ...'.format(POLL_INTERVAL, MAX_POLLS))
    for i in range(1, MAX_POLLS + 1):
        st = ec_read(EC_STATUS)
        if st == EC_READY:
            ec_write(target)
            print('第 {} 次轮询: EC 就绪，已写入。'.format(i))
            return
        print('第 {} 次轮询: EC 未就绪 (返回 0x{:02X})'.format(i, st), flush=True)
        if i < MAX_POLLS:
            time.sleep(POLL_INTERVAL)
    raise RuntimeError('EC 通道持续未就绪，已放弃写入（可用 --skip-timer 直接写入）。')


def print_help():
    print('AiStone dGPU 直接 EC 控制（IGPU only 模式，不依赖 GCUService）')
    print('用法: python ec_dgpu_ctrl.py <status|on|off> [--skip-timer]')
    print('  status  查看独显与 EC 通道状态')
    print('  on      开启独显（混合模式，写 EC 0x30000000000）')
    print('  off     关闭独显（集显 only，写 EC 0x30000000001）')
    print('  --skip-timer  跳过定时器轮询与前置检查，直接写 EC')
    print('无参数运行时进入交互菜单。')


def _safe_call(func, *args):
    try:
        func(*args)
    except KeyboardInterrupt:
        print('已取消。')
    except Exception as e:
        print('错误: ' + str(e))


def menu():
    while True:
        print()
        print('====== AiStone dGPU 控制（IGPU only） ======')
        print('[1] 查看独显状态')
        print('[2] 开启独显（混合模式）')
        print('[3] 关闭独显（集显 only）')
        print('[0] 退出')
        try:
            choice = input('请选择: ').strip()
        except (EOFError, KeyboardInterrupt):
            break
        if choice == '1':
            _safe_call(show_status)
        elif choice == '2':
            _safe_call(set_dgpu, True, False)
        elif choice == '3':
            _safe_call(set_dgpu, False, False)
        elif choice == '0':
            break
        else:
            print('无效选择。')
    print('已退出。')


def is_admin():
    try:
        return ctypes.windll.shell32.IsUserAnAdmin() != 0
    except Exception:
        return False


def relaunch_as_admin():
    exe = sys.executable
    if exe.lower().endswith('pythonw.exe'):
        exe = exe[:-len('pythonw.exe')] + 'python.exe'
    params = '"' + SCRIPT_PATH + '"'
    if len(sys.argv) > 1:
        params += ' ' + ' '.join('"' + a + '"' for a in sys.argv[1:])
    try:
        ret = ctypes.windll.shell32.ShellExecuteW(None, 'runas', exe, params, None, 1)
    except Exception:
        return False
    return int(ret) > 32


def _pause_if_interactive():
    try:
        if sys.stdin is not None and sys.stdin.isatty():
            input('按回车键退出...')
    except Exception:
        pass


def main():
    if os.name != 'nt':
        print('仅支持 Windows。')
        return 1
    if not is_admin():
        print('当前不是管理员权限，正在请求提权 ...')
        if not relaunch_as_admin():
            print('未获得管理员权限（UAC 被拒绝或启动失败），无法继续。')
            _pause_if_interactive()
            return 1
        return 0

    args = sys.argv[1:]
    skip_timer = '--skip-timer' in args
    cmds = [a for a in args if a != '--skip-timer']

    if not cmds:
        menu()
        return 0

    cmd = cmds[0].lower()
    try:
        if cmd == 'status':
            show_status()
        elif cmd == 'on':
            set_dgpu(True, skip_timer)
        elif cmd == 'off':
            set_dgpu(False, skip_timer)
        elif cmd in ('-h', '--help', 'help'):
            print_help()
        else:
            print('未知命令: ' + cmd)
            print_help()
            return 1
    except KeyboardInterrupt:
        print('\n已取消。')
        _pause_if_interactive()
        return 1
    except Exception as e:
        print('错误: ' + str(e))
        _pause_if_interactive()
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
