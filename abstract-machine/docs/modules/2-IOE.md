# IOE（I/O Extension）：输入输出扩展

> rev 1 · 2026-12-06 · 返回 [模块总览](README.md)

![IOE 访问路径](../images/am-ioe-flow.svg)

## 1. IOE 解决什么问题

TRM 只能计算和输出字符。要运行游戏、基准测试这类程序，还需要读时钟、读键盘、画屏幕、放声音、读写磁盘。
不同平台的设备千差万别，IOE 把它们统一抽象成**一组编号的「抽象寄存器」**，程序只需要按编号读写结构体。

## 2. API 与抽象寄存器

```c
// am/include/am.h
bool ioe_init (void);
void ioe_read (int reg, void *buf);
void ioe_write(int reg, void *buf);
```

`reg` 的编号和对应的结构体都在 `am/include/amdev.h` 里，用宏一次性生成：

```c
#define AM_DEVREG(id, reg, perm, ...) \
  enum { AM_##reg = (id) }; \
  typedef struct { __VA_ARGS__; } AM_##reg##_T;

AM_DEVREG( 6, TIMER_UPTIME, RD, uint64_t us);
// 展开为：
//   enum { AM_TIMER_UPTIME = 6 };
//   typedef struct { uint64_t us; } AM_TIMER_UPTIME_T;
```

| 编号 | 抽象寄存器 | 方向 | 内容 |
|---|---|---|---|
| 1–3 | `UART_CONFIG` `UART_TX` `UART_RX` | 读 / 写 / 读 | 串口 |
| 4–6 | `TIMER_CONFIG` `TIMER_RTC` `TIMER_UPTIME` | 读 | 是否存在；年月日时分秒；开机以来的微秒数 |
| 7–8 | `INPUT_CONFIG` `INPUT_KEYBRD` | 读 | 是否存在；`keydown` + `keycode` |
| 9–13 | `GPU_CONFIG` `GPU_STATUS` `GPU_FBDRAW` … | 读 / 写 | 屏幕宽高；把一块像素画到 (x, y)，`sync` 表示立即刷新 |
| 14–17 | `AUDIO_CONFIG` `AUDIO_CTRL` `AUDIO_STATUS` `AUDIO_PLAY` | 读 / 写 | 声卡 |
| 18–20 | `DISK_CONFIG` `DISK_STATUS` `DISK_BLKIO` | 读 / 写 | 磁盘 |
| 21–24 | `NET_*` | — | 网卡（PA 不涉及） |

程序通常不直接调 `ioe_read`，而是用 `klib-macros.h` 里的两个宏：

```c
#define io_read(reg) \
  ({ reg##_T __io_param; ioe_read(reg, &__io_param); __io_param; })
#define io_write(reg, ...) \
  ({ reg##_T __io_param = (reg##_T) { __VA_ARGS__ }; ioe_write(reg, &__io_param); })

uint64_t us = io_read(AM_TIMER_UPTIME).us;
io_write(AM_GPU_FBDRAW, x, y, pixels, w, h, true);
```

**注意**：这里的「寄存器」是 AM 定义的抽象概念，和真实设备的寄存器不是一回事。
AM 的工作，正是把对抽象寄存器的读写**翻译**成对真实设备寄存器的访问。

## 3. 代码结构（riscv32-nemu）

```
am/src/platform/nemu/
├── include/nemu.h      # 设备地址：SERIAL_PORT RTC_ADDR KBD_ADDR VGACTL_ADDR FB_ADDR AUDIO_ADDR DISK_ADDR
└── ioe/
    ├── ioe.c           # lut[] 分发表、ioe_init / ioe_read / ioe_write
    ├── timer.c         # __am_timer_init / __am_timer_uptime / __am_timer_rtc
    ├── input.c         # __am_input_keybrd
    ├── gpu.c           # __am_gpu_init / config / status / fbdraw
    ├── audio.c         # __am_audio_*
    └── disk.c          # __am_disk_*
```

### 3.1 分发：一张函数指针表

```c
// ioe.c
static void *lut[128] = {
  [AM_TIMER_CONFIG] = __am_timer_config,
  [AM_TIMER_UPTIME] = __am_timer_uptime,
  [AM_INPUT_KEYBRD] = __am_input_keybrd,
  [AM_GPU_FBDRAW  ] = __am_gpu_fbdraw,
  ...
};
bool ioe_init() {
  for (int i = 0; i < LENGTH(lut); i++) if (!lut[i]) lut[i] = fail;   // 空位填 fail → panic
  __am_gpu_init(); __am_timer_init(); __am_audio_init();
  return true;
}
void ioe_read (int reg, void *buf) { ((handler_t)lut[reg])(buf); }
void ioe_write(int reg, void *buf) { ((handler_t)lut[reg])(buf); }
```

`ioe_read` 和 `ioe_write` 的实现一模一样，读还是写由各个 `__am_xxx` 函数自己决定。
**没有调用 `ioe_init()` 就使用 IOE**，表里的空位还是 `NULL`，会跳到地址 0，表现为莫名其妙的崩溃。

### 3.2 设备函数：读写设备寄存器

每个 `__am_xxx()` 用 `riscv.h` 中的 `inb/inw/inl`、`outb/outw/outl` 访问设备地址：

```c
static inline uint32_t inl(uintptr_t addr) { return *(volatile uint32_t *)addr; }
```

`volatile` 告诉编译器「每次都必须真的去读这个地址」，不能缓存，也不能优化掉。
在 RISC-V 上，**设备访问就是普通的 `lw` / `sw`**，硬件根据地址区分访问的是内存还是设备，这叫 MMIO（内存映射 I/O）。
x86 则有专门的 `in` / `out` 端口指令，所以 `nemu.h` 中 x86 的 `DEVICE_BASE` 是 0。

### 3.3 当前实现情况

| 设备 | AM 函数 | 状态 |
|---|---|---|
| 时钟 | `__am_timer_uptime` | ❌ 直接返回 `us = 0` |
| 时钟 | `__am_timer_rtc` | ❌ 返回固定值 1900-0-0（PA 中可以不实现） |
| 键盘 | `__am_input_keybrd` | ❌ 永远返回 `AM_KEY_NONE` |
| VGA | `__am_gpu_config` | ❌ 宽高都是 0 |
| VGA | `__am_gpu_fbdraw` | ❌ 只处理了 `sync`，没有写显存 |
| 声卡 / 磁盘 | `__am_audio_*` `__am_disk_*` | `present = false`（选做） |

## 4. NEMU 侧：设备是怎么模拟的

### 4.1 打开设备

`nemu/.config` 目前是 `# CONFIG_DEVICE is not set`。要先 `make menuconfig`，打开 `Devices`，并勾选需要的设备（串口、时钟、键盘、VGA…）。
不打开时，任何设备地址都会走到 `out_of_bound()`。

### 4.2 一次设备访问经过的路径（以读时钟为例）

| 步骤 | 位置 | 做了什么 |
|---|---|---|
| 1 | `isa/riscv32/inst.c` | `lw` → `Mr(src1 + imm, 4)`，即 `vaddr_read` |
| 2 | `memory/vaddr.c` | 目前直接调用 `paddr_read` |
| 3 | `memory/paddr.c` | `in_pmem(addr)` 不成立 → `mmio_read(addr, len)` |
| 4 | `device/io/mmio.c` | `fetch_mmio_map()` 在 `maps[]` 中按地址找到 `"rtc"` |
| 5 | `device/io/map.c` | `map_read()`：**先调用回调**，再 `host_read(map->space + offset)` |
| 6 | `device/timer.c` | `rtc_io_handler()`：仅当读 `offset == 4` 时调用 `get_time()`，把 64 位微秒数写进 `space[0..1]` |

写操作的顺序正好相反：`map_write()` **先把数据写进 `space`，再调用回调**，回调里就能看到刚写进去的值（串口就是这样拿到字符的）。

### 4.3 设备的注册

每个设备在 `init_xxx()` 里申请一块空间，并把它挂到一个物理地址上：

```c
// device/timer.c
rtc_port_base = (uint32_t *)new_space(8);
add_mmio_map("rtc", CONFIG_RTC_MMIO, rtc_port_base, 8, rtc_io_handler);
```

`CONFIG_RTC_MMIO` 的默认值 `0xa0000048` 必须和 AM `nemu.h` 中的 `RTC_ADDR` 相等。**两边地址一致是 AM 和 NEMU 唯一的「接口」**。

| 设备 | AM（nemu.h） | NEMU Kconfig 默认值 | NEMU 文件 | 说明 |
|---|---|---|---|---|
| 串口 | `SERIAL_PORT` | `0xa00003f8` | `serial.c` | 写 offset 0 → 输出字符 |
| 时钟 | `RTC_ADDR` | `0xa0000048` | `timer.c` | 8 字节：低 32 位、高 32 位微秒数 |
| 键盘 | `KBD_ADDR` | `0xa0000060` | `keyboard.c` | 读一次出队一个键；值 = 键码 \| `KEYDOWN_MASK (0x8000)` |
| VGA 控制 | `VGACTL_ADDR` | `0xa0000100` | `vga.c` | +0：宽 << 16 \| 高；+4：同步寄存器 |
| 显存 | `FB_ADDR` | `0xa1000000` | `vga.c` | 每像素 4 字节 `0x00RRGGBB` |
| 声卡 | `AUDIO_ADDR` | `0xa0000200` | `audio.c` | 选做 |
| 磁盘 | `DISK_ADDR` | `0xa0000300` | `disk.c` | 选做 |

### 4.4 设备为什么会「动」：device_update

NEMU 是单线程的，设备不会自己运行。`cpu_exec()` 每执行完一条指令就调用一次 `device_update()`（`cpu-exec.c:97`），
它按 `TIMER_HZ` 限频，每次：

- 调用 `vga_update_screen()`：**NEMU 侧待实现**，要检查同步寄存器，非 0 就刷新 SDL 窗口并清零；
- 处理 SDL 事件：窗口关闭 → `NEMU_QUIT`；按键 → `send_key()` → 放进键盘队列。

程序读键盘地址时，`i8042_data_io_handler` 从队列里取出一个键。

### 4.5 NEMU 侧待办

- 打开 `CONFIG_DEVICE` 和需要的设备；
- `device/vga.c` 的 `vga_update_screen()`；
- （选做）`audio.c`、`disk.c`。

## 5. NPC 侧：要做什么才能接上 IOE

AM 侧：`ARCH=minirv-npc` 用的是 `riscv/npc/ioe.c`，只登记了 `TIMER_CONFIG`、`TIMER_RTC`、`TIMER_UPTIME`、`INPUT_CONFIG`、`INPUT_KEYBRD`、`UART_CONFIG`，`timer.c` / `input.c` 都是返回 0 的桩函数。

硬件侧：程序发出的仍然是普通的 `lw` / `sw`，所以 NPC 要做的是：

1. **地址译码**：LSU 按地址把访存分给 RAM 或设备。目前 `lsu/ysyx_data_mem.sv` 遇到 RAM 范围外的地址直接 `$fatal`；
2. **设备实现**：一种做法是在 C++ 侧用 DPI-C 模拟设备（读主机时间、`putchar`），这和 NEMU 的回调非常像；另一种是用 RTL 写真正的设备模块；
3. **地址约定**：NPC 的设备地址由你决定，然后把 `riscv/npc/` 下的 AM 代码改成用同样的地址；
4. **DiffTest**：NPC 访问设备时，NEMU 作为参考模型无法得到相同的值（例如时间），需要让 DiffTest 跳过这类指令。

D5 的讲义会给出具体要求，这里只说明 AM 一侧和硬件一侧各自的责任。

## 6. 实现时的易错点

- **时钟要先读高 32 位**：NEMU 的 `rtc_io_handler` 只在读 `offset == 4` 时更新时间。如果先读 `RTC_ADDR`（低位）再读 `RTC_ADDR + 4`，低位是上一次更新时的旧值。
- **键盘的按下 / 松开都会产生事件**：用 `KEYDOWN_MASK` 区分；队列为空时读到 `AM_KEY_NONE`。
- **VGA 宽高打包在一个 32 位寄存器里**：高 16 位是宽，低 16 位是高。
- **`fbdraw` 按行写显存**：每一行的起点是 `FB_ADDR + (y + j) * W * 4 + x * 4`，`W` 是屏幕宽度而不是矩形宽度。
- **IOE 需要 printf**：am-tests 的 rtc 测试用到了 `%02d`，klib 的 `printf` 要支持宽度和补零。

## 7. 验证

```bash
cd am-kernels/tests/am-tests
make ARCH=riscv32-nemu run mainargs=t    # 时钟：每秒打印一行
make ARCH=riscv32-nemu run mainargs=k    # 键盘：在 NEMU 窗口里按键
make ARCH=riscv32-nemu run mainargs=v    # 显示：动画
make ARCH=riscv32-nemu run mainargs=d    # 扫描所有设备

cd am-kernels/benchmarks/microbench
make ARCH=riscv32-nemu run mainargs=test # 需要时钟才能计分
```

可以先用 `ARCH=native` 跑同样的程序，确认程序和 klib 本身没问题，再到 NEMU 上排查设备。
