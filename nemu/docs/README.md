# NEMU 架构与函数调用关系

> 适用范围：`ysyx-workbench/nemu`（主仓库提交 `c25f873` 时的代码），按当前 `nemu/.config` 编出的 `riscv32-nemu-interpreter`。
> 文档版本：rev 1，2026-12-09。
>
> 图片都在 [`images/`](images/) 下，格式为 SVG，VS Code 的 Markdown 预览可以直接看，浏览器里可以放大。
> 除 `nemu-overview.svg` 是手绘的以外，其余图片都由 [`images/src/*.dot`](images/src/) 用 Graphviz 生成。改了 `.dot` 之后运行 `bash nemu/docs/images/build.sh` 重新生成。
>
> AM 一侧（程序如何编译成 `.bin`、`halt()` 如何走到 `ebreak`）见 [`abstract-machine/docs/`](../../abstract-machine/docs/README.md)。

## 目录

1. [NEMU 是什么](#1-nemu-是什么)
2. [模块总览](#2-模块总览)
3. [目录结构](#3-目录结构)
4. [构建流程与配置](#4-构建流程与配置)
5. [启动流程](#5-启动流程)
6. [简易调试器 sdb](#6-简易调试器-sdb)
7. [指令执行](#7-指令执行)
8. [访存路径与地址空间](#8-访存路径与地址空间)
9. [设备](#9-设备)
10. [DiffTest](#10-difftest)
11. [nemu_state 状态机](#11-nemu_state-状态机)
12. [完整函数调用图](#12-完整函数调用图)
13. [函数索引（全部函数）](#13-函数索引全部函数)
14. [常用宏速查](#14-常用宏速查)
15. [当前代码状态与注意事项](#15-当前代码状态与注意事项)

**读图约定**（所有图通用）：

| 线型 / 样式 | 含义 |
| --- | --- |
| 实线箭头 | 直接函数调用 |
| 虚线箭头 | 只在对应的 `CONFIG_*` 打开时才调用（用 `IFDEF` / `#ifdef` 包着） |
| 点线箭头 | 通过函数指针调用：`cmd_table[i].handler`、设备 IO 回调、信号处理函数、`dlsym` 得到的 REF 接口 |
| 红色 | 会改变 `nemu_state`（结束、出错）的路径 |
| 白底灰色虚框 | 当前配置下没有调用者（后续 PA、其他 ISA 或其他编译目标才会用到） |

---

## 1. NEMU 是什么

NEMU（NJU EMUlator）是一个用 C 写的**全系统模拟器**。它在你的 Linux 主机上模拟一台“计算机”：

- 一个 CPU：寄存器 `cpu.gpr[32]`、`cpu.pc`，以及“取指 → 译码 → 执行”的循环。
- 一块物理内存：一个 128 MiB 的全局数组 `pmem[]`，映射在客户机地址 `0x80000000` 起。
- 若干设备：串口、时钟、键盘、VGA 等，用 MMIO 方式挂在 `0xa0000000` 附近。
- 一个**监视器（monitor）**：负责加载程序、提供 `si`、`info r`、`x`、`p`、`w` 等调试命令。

客户程序（例如 AM 编出来的 `dummy-riscv32-nemu.bin`）会被原样读入 `pmem`，然后 NEMU 从 `0x80000000` 开始逐条解释执行，直到程序执行 `ebreak`（AM 的 `halt()`），NEMU 再根据 `a0` 判断是 `HIT GOOD TRAP` 还是 `HIT BAD TRAP`。

从软件结构上看，NEMU 是一个**单线程**程序。CPU 每执行一条指令，就顺带检查一次 trace、DiffTest、监视点和设备。所有“并行”都是用这种轮询模拟出来的。

## 2. 模块总览

![NEMU 模块总览](images/nemu-overview.svg)

| 子系统 | 目录 | 作用 | 用到的 PA 阶段 |
| --- | --- | --- | --- |
| 入口 | `src/nemu-main.c` | `main()`：初始化 monitor → 启动 engine → 返回退出码 | 全程 |
| Monitor | `src/monitor/` | 解析命令行、加载镜像、初始化各子系统；`sdb/` 是简易调试器 | PA1 |
| Engine | `src/engine/interpreter/` | 选择“执行引擎”。NEMU 只有解释器一种：`engine_start` 进入 sdb；`hostcall.c` 提供 `ebreak`、非法指令的处理 | 全程 |
| CPU | `src/cpu/`、`include/cpu/` | 与 ISA 无关的执行循环 `cpu_exec`；指令模式匹配 `INSTPAT`；DiffTest 框架 | PA1–PA2 |
| ISA | `src/isa/riscv32/` | 与 ISA 相关的部分：寄存器、指令译码执行、内置镜像、异常（PA3）、MMU（PA4） | PA2–PA4 |
| Memory | `src/memory/`、`include/memory/` | 虚拟地址 → 物理地址 → `pmem[]` 或设备 | 全程 |
| Device | `src/device/` | 设备模拟，`CONFIG_DEVICE=y` 才编译 | PA2 后半起 |
| Utils | `src/utils/` | 日志、计时、运行状态、LLVM 反汇编 | 全程 |

**设计上最重要的一点：ISA 无关部分和 ISA 相关部分分离。** `cpu-exec.c` 只调用 `isa_exec_once()`、`isa_reg_display()` 这类在 `include/isa.h` 中声明的接口，具体实现在 `src/isa/$(GUEST_ISA)/` 下。Makefile 只编译 `GUEST_ISA` 对应的那个目录（见第 4 节），所以同一份框架可以模拟 riscv32、riscv64、mips32、loongarch32r，也能模拟 x86（本仓库没有 x86 目录）。

## 3. 目录结构

```text
nemu/
├── Kconfig                 # 顶层配置菜单（ISA、引擎、编译选项、Testing and Debugging…）
├── Makefile                # 读 auto.conf → include 所有 filelist.mk → scripts/native.mk
├── .config                 # make menuconfig 的结果
├── scripts/
│   ├── config.mk           # menuconfig / syncconfig 规则，生成 autoconf.h 与 auto.conf
│   ├── build.mk            # 编译、链接规则，产物放在 build/
│   └── native.mk           # make run / make gdb，默认参数 --log=build/nemu-log.txt
├── include/                # 全局头文件
│   ├── common.h            # word_t / vaddr_t / paddr_t，并 include autoconf.h、macro.h、debug.h
│   ├── macro.h             # IFDEF、MUXDEF、BITS、SEXT、concat…
│   ├── debug.h             # Log、Assert、panic、TODO
│   ├── utils.h             # nemu_state、get_time、log_write、ANSI 颜色
│   ├── isa.h               # ISA 必须实现的接口（isa_exec_once、isa_reg_display…）
│   ├── cpu/                # cpu.h  decode.h（INSTPAT）  ifetch.h  difftest.h
│   ├── memory/             # paddr.h  vaddr.h  host.h
│   ├── device/             # map.h  mmio.h  alarm.h
│   ├── generated/autoconf.h   # 自动生成：#define CONFIG_xxx
│   └── config/auto.conf       # 自动生成：CONFIG_xxx=y（给 Makefile）
├── src/
│   ├── nemu-main.c
│   ├── monitor/            # monitor.c；sdb/{sdb.c, expr.c, watchpoint.c, test-expr.c}
│   ├── engine/interpreter/ # init.c（engine_start）、hostcall.c
│   ├── cpu/                # cpu-exec.c；difftest/{dut.c, ref.c}
│   ├── isa/riscv32/        # init.c inst.c reg.c logo.c；difftest/dut.c；system/{intr.c, mmu.c}
│   │                       # include/isa-def.h（CPU_state 结构）  local-include/reg.h（gpr()）
│   ├── memory/             # paddr.c vaddr.c
│   ├── device/             # device.c alarm.c intr.c serial.c timer.c keyboard.c vga.c audio.c disk.c sdcard.c
│   │   └── io/             # map.c mmio.c port-io.c
│   └── utils/              # log.c state.c timer.c disasm.cc
├── tools/                  # kconfig、fixdep、gen-expr、spike-diff / qemu-diff / kvm-diff（DiffTest 的 REF）
├── resource/               # 其他 ISA / 平台用到的资源
├── build/                  # 产物：obj-riscv32-nemu-interpreter/、riscv32-nemu-interpreter、nemu-log.txt
└── docs/                   # 本文档
```

## 4. 构建流程与配置

![NEMU 构建流程](images/nemu-build.svg)

### 4.1 一份配置，两种用法

`make menuconfig` 生成 `nemu/.config`。之后每次 `make`，`scripts/config.mk` 都会用 `syncconfig` 把它转成两份文件：

| 文件 | 内容示例 | 给谁用 | 用法 |
| --- | --- | --- | --- |
| `include/generated/autoconf.h` | `#define CONFIG_ITRACE 1` | C 代码 | `#ifdef CONFIG_ITRACE`、`IFDEF(CONFIG_ITRACE, ...)`、`MUXDEF(...)` |
| `include/config/auto.conf` | `CONFIG_ITRACE=y` | Makefile | `SRCS-$(CONFIG_HAS_SERIAL) += src/device/serial.c` |

所以一个选项既能决定**某段代码是否存在**（C 宏），也能决定**某个文件是否参与编译**（Makefile）。

### 4.2 源文件是怎么挑出来的

`nemu/Makefile` 用 `find ./src -name filelist.mk` 把所有 `filelist.mk` include 进来，它们往 `SRCS-y` / `DIRS-y` 里追加文件：

| filelist.mk | 作用 |
| --- | --- |
| `src/filelist.mk` | 加入 `nemu-main.c` 和 `cpu/ monitor/ utils/ memory/` 整个目录；链接 `-lreadline -ldl -pie` |
| `src/isa/filelist.mk` | 只加入 `src/isa/$(GUEST_ISA)/`，并把它的 `include/` 加进头文件搜索路径（所以 `#include <isa-def.h>` 能找到 riscv32 的版本） |
| `src/engine/filelist.mk` | 只加入 `src/engine/$(ENGINE)/` |
| `src/device/filelist.mk` | `CONFIG_DEVICE` 才加入 `device.c`；每个设备文件由各自的 `CONFIG_HAS_xxx` 控制；链接 `-lSDL2` |
| `src/utils/filelist.mk` | 开了 ITRACE 才编译 `disasm.cc`，并链接 LLVM |

`scripts/build.mk` 用 `gcc -O2 -MMD -Wall -Werror` 编译出 `build/obj-riscv32-nemu-interpreter/**/*.o`，再链接成 `build/riscv32-nemu-interpreter`。因为有 C++ 文件 `disasm.cc`，链接器用的是 `g++`。

### 4.3 运行

```bash
make run                         # 运行内置镜像，进入 (nemu) 提示符
make run IMG=path/to/xxx.bin     # 运行指定镜像
make ARCH=riscv32-nemu ALL=dummy run   # 在 am-kernels/tests/cpu-tests 里：先编 .bin，再调用 nemu 的 make run
```

`scripts/native.mk` 拼出的实际命令是：

```text
build/riscv32-nemu-interpreter  --log=build/nemu-log.txt  [--diff=REF.so]  [IMG]
```

AM 的 `make run`（`abstract-machine/scripts/platform/nemu.mk`）会传入自己的 `ARGS`，替换掉默认的 `--log`：日志写到程序 `.elf` 所在目录的 `nemu-log.txt`，并加上 `-b`（batch 模式），所以跑 cpu-tests 时不会停在 `(nemu)` 提示符。

### 4.4 当前配置（`nemu/.config`）

| 选项 | 值 | 影响 |
| --- | --- | --- |
| `CONFIG_ISA` | `riscv32` | 编译 `src/isa/riscv32/` |
| `CONFIG_ENGINE` | `interpreter` | 编译 `src/engine/interpreter/` |
| `CONFIG_TARGET_NATIVE_ELF` | y | 编成普通 Linux 可执行文件（另两种：`TARGET_SHARE` 编成 DiffTest 用的 `.so`；`TARGET_AM` 让 NEMU 自己跑在 AM 上） |
| `CONFIG_MBASE` / `CONFIG_MSIZE` | `0x80000000` / `0x8000000` | `pmem` 覆盖 `[0x80000000, 0x88000000)`，128 MiB |
| `CONFIG_PC_RESET_OFFSET` | 0 | `RESET_VECTOR = 0x80000000` |
| `CONFIG_PMEM_GARRAY` | y | `pmem` 是全局数组（而不是 `malloc`） |
| `CONFIG_MEM_RANDOM` | y | `init_mem` 用随机值填充 `pmem`，帮助暴露“读未初始化内存”的 bug |
| `CONFIG_TRACE` / `CONFIG_ITRACE` | y / y | 指令 trace，写入 log 的范围是第 `0`～`10000` 条 |
| `CONFIG_WATCHPOINT` | y | 你自己加的选项：每条指令后检查监视点 |
| `CONFIG_DEVICE` | **未开启** | 设备相关代码全部不编译 |
| `CONFIG_DIFFTEST` | **未开启** | `difftest_*` 都是空函数 |
| `CONFIG_CC_DEBUG` / `CONFIG_RT_CHECK` | y / y | `-Og -ggdb3`；`check_reg_idx`、`host_read` 等做运行时断言 |

## 5. 启动流程

![启动流程](images/nemu-startup.svg)

文字版调用树（缩进 = 调用深度，`[CONFIG]` = 只在该选项打开时调用）：

```text
main                                        src/nemu-main.c
├── init_monitor(argc, argv)                src/monitor/monitor.c
│   ├── ① parse_args        getopt_long："-bhl:d:p:"；-b → sdb_set_batch_mode()；第一个非选项参数 → img_file
│   ├── ② init_rand         srand(get_time_internal())
│   ├── ③ init_log          log_fp = stdout 或 fopen(--log 指定的文件)
│   ├── ④ init_mem          [MEM_RANDOM] memset(pmem, rand(), MSIZE)
│   ├── ⑤ init_device       [DEVICE] init_map → init_serial/timer/vga/i8042/audio/disk/sdcard → init_alarm
│   ├── ⑥ init_isa          memcpy 内置镜像到 0x80000000 → restart()：cpu.pc = RESET_VECTOR，gpr[0] = 0
│   ├── ⑦ load_img          把 IMG fread 到 guest_to_host(RESET_VECTOR)，覆盖内置镜像；返回镜像大小
│   ├── ⑧ init_difftest     [DIFFTEST] dlopen REF.so，拷贝镜像和寄存器给 REF
│   ├── ⑨ init_sdb          init_regex（编译表达式的正则）+ init_wp_pool（32 个空闲监视点）
│   ├── ⑩ init_disasm       [ITRACE] 初始化 LLVM 反汇编器，triple = "riscv32-pc-linux-gnu"
│   └── ⑪ welcome           打印 Trace ON/OFF、编译时间、"Welcome to riscv32-NEMU!"
├── engine_start()                          src/engine/interpreter/init.c
│   └── sdb_mainloop()                      batch 模式：cmd_c(NULL) 后返回；否则进入命令循环
└── return is_exit_status_bad()             src/utils/state.c：(END && halt_ret == 0) || QUIT 时返回 0
```

几个值得注意的顺序关系：

- **`init_mem` 必须在 `init_isa` 和 `load_img` 之前**：后两者都要往 `pmem` 里写东西。
- **`init_isa` 先放内置镜像，`load_img` 再覆盖它**：所以不带 IMG 运行时会执行内置的 5 个字（`auipc`、`sb`、`lbu`、`ebreak`，外加一个数据字 `0xdeadbeef`），用来快速验证框架能跑通。
- **`init_difftest` 需要 `load_img` 的返回值 `img_size`**：它要把同样大小的镜像拷给 REF。
- **`init_device` 在 `init_isa` 之前**：设备映射和内存无关，先后顺序不影响结果；但 `init_device` 里的 `init_map` 必须是第一个，因为每个设备的 `init_xxx` 都要调用 `new_space()`。

`CONFIG_TARGET_AM` 时（NEMU 自己运行在 AM 上），`main` 改调 `am_init_monitor`：没有命令行参数、日志和 sdb，镜像通过 `src/am-bin.S` 用 `.incbin` 直接链接进 NEMU 本身；`engine_start` 则直接 `cpu_exec(-1)`。

## 6. 简易调试器 sdb

![sdb](images/nemu-sdb.svg)

### 6.1 命令循环

```text
sdb_mainloop
├── is_batch_mode ? → cmd_c(NULL) → return
└── for (str = rl_gets(); str != NULL; )      rl_gets = readline("(nemu) ") + add_history
    ├── cmd  = strtok(str, " ")                第一个词是命令
    ├── args = cmd 之后的剩余部分（没有则为 NULL）
    ├── [DEVICE] sdl_clear_event_queue()       丢掉等待输入期间积压的窗口事件
    └── 在 cmd_table[] 中按名字查找 → handler(args)；返回值 < 0 就 return（目前只有 cmd_q 返回 -1）
```

`cmd_table[]` 是“命令名 → 描述 → 处理函数指针”的表，新增命令只需要写一个 `cmd_xxx` 并在表里加一行。

| 命令 | 处理函数 | 调用 | 说明 |
| --- | --- | --- | --- |
| `help [cmd]` | `cmd_help` | — | 打印全部或单个命令的说明 |
| `c` | `cmd_c` | `cpu_exec(-1)` | `-1` 转成 `uint64_t` 是最大值，即一直运行到停止 |
| `q` | `cmd_q` | — | `nemu_state.state = NEMU_QUIT`，返回 -1 退出循环 |
| `si [N]` | `cmd_si` | `cpu_exec(N)` | 默认 1；用 `strtol` 检查参数是不是一个正整数 |
| `info r` / `info w` | `cmd_info` | `isa_reg_display` / `get_head` | 打印寄存器 / 遍历监视点链表 |
| `p EXPR` | `cmd_expr` | `expr` | 出现过十六进制数或寄存器时，结果用十六进制打印（`is_hex`） |
| `w EXPR` | `cmd_watch` | `new_wp` | 新建监视点并记录当前值 |
| `d N` | `cmd_delete` | `free_wp` | 删除编号为 N 的监视点 |
| `x N EXPR` | `cmd_x` | `expr` + `vaddr_read` | 从 EXPR 的值开始，按 4 字节打印 N 个字 |

### 6.2 表达式求值（`expr.c`）

`expr(e, &success)` 分两步：

1. **`make_token(e)`：词法分析。** 对字符串当前位置依次尝试 `rules[]` 中的每条正则（已在 `init_regex` 中用 `regcomp` 编译好），匹配上的记为一个 token 存入 `tokens[]`。空格直接丢弃。`-` 和 `*` 要看前一个 token：如果在开头，或者前一个是运算符、`(`，就当作单目的取负 `TK_NEG` 和解引用 `TK_DEREF`。
2. **`eval(p, q)`：递归求值。**
   - `p == q`：单个 token，十进制、十六进制直接转换，寄存器调用 `isa_reg_str2val`。
   - `check_parentheses(p, q)` 为真（首尾是一对匹配的括号）：去掉括号，求 `eval(p+1, q-1)`。
   - 否则 `find_main_operator` 找**括号外、优先级最低**的运算符作为主运算符（同优先级取最右边的，保证左结合），把表达式拆成左右两半分别求值。
   - `TK_NEG` 只求右边再取负；`TK_DEREF` 求右边得到地址，再 `vaddr_read(addr, 4)`。

优先级（`get_operator_priority`，数字越小越先被选为主运算符，即越后计算）：`&&`(-1) < `==` `!=`(0) < `+` `-`(1) < `*` `/`(2) < 单目 `-` `*`(3)。

### 6.3 监视点（`watchpoint.c`）

`wp_pool[32]` 是一个静态数组，用两条单链表管理：`free_` 链表放空闲的，`head` 链表放正在使用的。

- `new_wp(expr)`：从 `free_` 头部取一个，插到 `head` 头部，`strdup` 表达式，并求值作为 `last_value`。
- `free_wp(NO)`：在 `head` 中找到编号为 NO 的，摘下来，`free` 掉表达式字符串，放回 `free_`。
- **检查监视点不在 `watchpoint.c` 中**，而在 `cpu-exec.c` 的 `trace_and_difftest` 里：每执行一条指令，就对所有监视点重新求值。值发生变化时打印新旧值，并把 `nemu_state.state` 设为 `NEMU_STOP`，`execute` 的循环随之退出。

## 7. 指令执行

![指令执行](images/nemu-exec.svg)

### 7.1 调用树

```text
cpu_exec(n)                                src/cpu/cpu-exec.c
├── g_print_step = (n < MAX_INST_TO_PRINT=100)      si 少量指令时把每条指令打印到屏幕
├── state 是 END / ABORT → 打印“程序已结束”并返回
├── state = NEMU_RUNNING
├── timer_start = get_time()
├── execute(n)
│   └── for (; n > 0; n--)
│       ├── exec_once(&s, cpu.pc)
│       │   ├── s.pc = s.snpc = pc
│       │   ├── isa_exec_once(&s)                         src/isa/riscv32/inst.c
│       │   │   ├── s.isa.inst.val = inst_fetch(&s.snpc, 4)   → vaddr_ifetch → paddr_read；snpc += 4
│       │   │   └── decode_exec(&s)
│       │   │       ├── s.dnpc = s.snpc                   默认下一条
│       │   │       ├── INSTPAT(...) × N                  逐条模式匹配，命中则：
│       │   │       │   ├── decode_operand                取 rd / src1 / src2 / imm
│       │   │       │   └── 执行语义                       R(rd) = …、Mr/Mw 访存、改 s.dnpc 跳转
│       │   │       │       ├── ebreak → NEMUTRAP → set_nemu_state(NEMU_END, pc, a0)
│       │   │       │       └── 都没匹配上 → inv → INV → invalid_inst(pc)
│       │   │       └── R(0) = 0                          保证 $zero 恒为 0
│       │   ├── cpu.pc = s.dnpc                            更新 PC
│       │   └── [ITRACE] 拼 s.logbuf："0x80000000: 00 00 02 97 auipc t0, 0"（disassemble）
│       ├── g_nr_guest_inst++
│       ├── trace_and_difftest(&s, cpu.pc)
│       │   ├── [ITRACE_COND] log_write(logbuf)          写入 nemu-log.txt
│       │   ├── g_print_step ? puts(logbuf)
│       │   ├── [DIFFTEST] difftest_step(pc, npc)
│       │   └── [WATCHPOINT] 遍历 get_head()，expr() 重新求值，变化则 state = STOP
│       ├── state != RUNNING → break
│       └── [DEVICE] device_update()
├── g_timer += get_time() - timer_start
└── 根据 state 收尾：
    ├── RUNNING → STOP（n 条执行完了）
    └── END / ABORT → Log("nemu: HIT GOOD TRAP / HIT BAD TRAP / ABORT at pc = …")，然后 statistic()
        QUIT        → statistic()
```

### 7.2 三个 PC：`pc`、`snpc`、`dnpc`

`Decode` 结构（`include/cpu/decode.h`）里有三个 PC：

| 字段 | 含义 | 谁来设置 |
| --- | --- | --- |
| `s->pc` | 当前这条指令的地址 | `exec_once` |
| `s->snpc` | static next PC：顺序执行的下一条，`pc + 指令长度` | `inst_fetch` 取完指令后自增 |
| `s->dnpc` | dynamic next PC：真正的下一条 | `decode_exec` 先设为 `snpc`，跳转、分支指令再改写 |

`exec_once` 最后执行 `cpu.pc = s->dnpc`。所以实现 `jal`、`beq` 这类指令时，**只改 `s->dnpc`，不要直接改 `cpu.pc`**。

### 7.3 `INSTPAT`：用字符串描述指令格式

```c
INSTPAT("??????? ????? ????? 000 ????? 00100 11", addi, I, R(rd) = src1 + imm);
//       └────────────── 模式串 ───────────────┘  名字  类型  执行语义
```

展开后大致是：

```c
pattern_decode("??????? ????? ????? 000 ????? 00100 11", 38, &key, &mask, &shift);
if (((inst >> shift) & mask) == key) {        // '?' 处 mask 为 0，'0'/'1' 处必须与 key 相同
  decode_operand(s, &rd, &src1, &src2, &imm, TYPE_I);
  R(rd) = src1 + imm;
  goto __instpat_end;                          // 命中第一条就结束，所以兜底的 inv 必须放在最后
}
```

`pattern_decode` 被声明为 `always_inline`，模式串又是常量，在 `-O2` 下 `key`、`mask`、`shift` 会在编译期算好，运行时只剩下一次与运算和一次比较。

`decode_operand` 按指令类型取操作数：

| 类型 | 读寄存器 | 立即数 |
| --- | --- | --- |
| `TYPE_R` | rs1、rs2 | — |
| `TYPE_I` | rs1 | `immI`：`inst[31:20]` 符号扩展 |
| `TYPE_S` | rs1、rs2 | `immS`：`inst[31:25]`、`inst[11:7]` 拼接 |
| `TYPE_B` | rs1、rs2 | `immB`：13 位，最低位为 0 |
| `TYPE_U` | — | `immU`：`inst[31:12] << 12` |
| `TYPE_J` | — | `immJ`：21 位，最低位为 0 |
| `TYPE_N` | — | — |

当前 `inst.c` 已实现：RV32I 中除 `lb`、`slti`、`ori`、`fence`、`ecall` 以外的指令，RV32M 中除 `mulhsu`、`mulhu` 以外的指令，以及 `ebreak`。没匹配上的指令都会走到 `inv`。

## 8. 访存路径与地址空间

![访存路径](images/nemu-memory.svg)

### 8.1 调用链

```text
inst_fetch / Mr(=vaddr_read) / Mw(=vaddr_write) / cmd_x / eval(TK_DEREF)
└── vaddr_ifetch / vaddr_read / vaddr_write        src/memory/vaddr.c，目前原样转发（PA4 加 MMU）
    └── paddr_read / paddr_write                   src/memory/paddr.c
        ├── in_pmem(addr) 为真 → pmem_read / pmem_write
        │       └── host_read / host_write(guest_to_host(addr), len)
        │               guest_to_host(addr) = pmem + addr - 0x80000000
        ├── [DEVICE] 否则 → mmio_read / mmio_write                      src/device/io/mmio.c
        │       ├── fetch_mmio_map(addr) → find_mapid_by_addr          命中时 difftest_skip_ref()
        │       └── map_read / map_write(addr, len, map)               src/device/io/map.c
        │               ├── check_bound      map == NULL（不属于任何设备）→ 报错并打印 pc
        │               ├── 读：invoke_callback(读) → host_read(space + offset)
        │               └── 写：host_write(space + offset) → invoke_callback(写)
        └── 没开 DEVICE → out_of_bound(addr) → panic
```

### 8.2 客户机物理地址空间（riscv32，Kconfig 默认值）

| 地址范围 | 大小 | 内容 | 注册者 | 回调 |
| --- | --- | --- | --- | --- |
| `0x80000000`–`0x87ffffff` | 128 MiB | 物理内存 `pmem` | `init_mem` | — |
| `0xa00003f8`–`0xa00003ff` | 8 B | 串口 | `init_serial` | `serial_io_handler` |
| `0xa0000048`–`0xa000004f` | 8 B | 时钟（RTC，64 位微秒数） | `init_timer` | `rtc_io_handler` |
| `0xa0000060`–`0xa0000063` | 4 B | 键盘数据 | `init_i8042` | `i8042_data_io_handler` |
| `0xa0000100`–`0xa0000107` | 8 B | VGA 控制：宽高 + 同步寄存器 | `init_vga` | `NULL` |
| `0xa0000200`–`0xa0000217` | 24 B | 声卡控制（6 个寄存器） | `init_audio` | `audio_io_handler` |
| `0xa0000300` | — | 磁盘控制（Kconfig 有地址，但 `init_disk` 是空函数，没有注册） | — | — |
| `0xa1000000` 起 | 400×300×4 = 480000 B | 显存 `vmem` | `init_vga` | `NULL` |
| `0xa1200000` 起 | 64 KiB | 声卡流缓冲 `sbuf` | `init_audio` | `NULL` |
| `0xa3000000` 起 | 0x80 B | SD 卡控制器 | `init_sdcard` | `sdcard_io_handler` |

`add_mmio_map` 注册时会检查新区间**既不与 `pmem` 重叠，也不与已注册设备重叠**。否则 `paddr_read` 会优先命中 `pmem`，设备永远访问不到，所以直接 `panic`。

### 8.3 两层“地址 → host 指针”

| 访问对象 | 客户机地址 | host 上的实际位置 |
| --- | --- | --- |
| 内存 | `paddr` | `pmem + (paddr - CONFIG_MBASE)`（`guest_to_host`） |
| 设备 | `paddr` | `map->space + (paddr - map->low)`；`space` 由 `new_space()` 从 2 MiB 的 `io_space` 池按页分配 |

两者最后都通过 `host_read` / `host_write` 按 `len` 读写 1、2 或 4 字节。host（x86-64）是小端，所以客户机看到的也是小端布局。

## 9. 设备

![设备](images/nemu-device.svg)

### 9.1 每个设备都是“一块 `space` + 一个回调”

每个设备的 `init_xxx` 都遵循同一个模式：

```c
xxx_base = new_space(N);                                    // ① 申请 N 字节当作设备寄存器
add_mmio_map("xxx", CONFIG_XXX_MMIO, xxx_base, N, xxx_io_handler);   // ② 把地址区间映射到这块空间
// 只有 x86（CONFIG_HAS_PORT_IO）才改用 add_pio_map
```

- **`space`** 存放寄存器的当前值，是普通的 host 内存。
- **`callback`** 描述访问寄存器时的副作用。`map_read` 在读之前调用它（先准备数据），`map_write` 在写之后调用它（再处理数据）。`callback` 可以是 `NULL`。

| 设备 | 文件 | 回调做什么 |
| --- | --- | --- |
| 串口 | `serial.c` | 写 offset 0 时，`serial_putc(space[0])` 把字符输出到 **stderr**；读或其他 offset 直接 `panic` |
| 时钟 | `timer.c` | 读 offset 4（高 32 位）时调用 `get_time()`，把 64 位微秒数写入 `space[0]`、`space[1]`。**所以 AM 必须先读高 32 位，再读低 32 位** |
| 键盘 | `keyboard.c` | 读时调用 `key_dequeue()`，把一个按键码（按下时带 `0x8000`）写入 `space[0]`；队列空时为 0 |
| VGA | `vga.c` | 控制寄存器和显存都没有回调；屏幕刷新由 `device_update` → `vga_update_screen` 完成（**当前是 TODO**） |
| 声卡 | `audio.c` | `audio_io_handler` 为空，PA2 声卡部分待实现 |
| 磁盘 | `disk.c` | `init_disk` 为空，PA 最后才用 |
| SD 卡 | `sdcard.c` | 模拟 SDHCI 命令，PA 中不涉及 |

### 9.2 两种工作方式

| 方式 | 何时发生 | 例子 |
| --- | --- | --- |
| **被动** | 客户程序 load / store 设备地址时，经 `map_read` / `map_write` 立即调用回调 | 串口输出、读时钟、取按键 |
| **主动** | `execute` 每执行一条指令就调用 `device_update`；它每 1/60 秒才真正干一次活 | 刷新屏幕、从 SDL 收按键并放入 `key_queue`、处理关闭窗口 |

键盘两种方式都用到：`device_update` → `send_key` → `key_enqueue` 把按键**放入**队列，客户程序读键盘寄存器时 `i8042_data_io_handler` → `key_dequeue` **取出**按键。

在 `(nemu)` 提示符下等待输入时没有指令在执行，`device_update` 不会被调用，所以 SDL 窗口不刷新，也不响应关闭。每读到一条命令，`sdb_mainloop` 会调用 `sdl_clear_event_queue` 丢掉这段时间积压的事件。

### 9.3 定时器信号（PA4 才用）

`init_alarm` 用 `setitimer(ITIMER_VIRTUAL)` 让内核每 1/60 秒向 NEMU 发送一次 `SIGVTALRM`。信号处理函数 `alarm_sig_handler` 依次调用通过 `add_alarm_handle` 注册的函数（目前只有 `timer.c` 的 `timer_intr`），`timer_intr` 再调用 `dev_raise_intr`。`dev_raise_intr` 目前是空函数，PA4 实现时钟中断时才会填写。

### 9.4 MMIO 与 PMIO

`io/mmio.c` 和 `io/port-io.c` 共用同一套后端（`IOMap`、`map_read`、`map_write`），只是入口和地址空间不同：

| | MMIO（`mmio.c`） | PMIO（`port-io.c`） |
| --- | --- | --- |
| CPU 怎么访问 | 普通 load / store | 专用指令 `in` / `out`（只有 x86 有） |
| 入口 | `paddr_read` 发现不在 `pmem` 时转交 | ISA 层直接调用 `pio_read` / `pio_write` |
| 地址 | `paddr_t`，32 位，与内存共用 | `ioaddr_t`（`uint16_t`），独立的 64 Ki 端口空间 |
| 注册时检查 | 不与 `pmem`、其他设备重叠 | 只检查不超过 65535 |
| 找不到设备 | `check_bound` 报错，打印地址和 pc | `assert(mapid != -1)` |

本仓库没有 x86，`CONFIG_HAS_PORT_IO` 不会打开，**PMIO 这一路是死代码**。

## 10. DiffTest

![DiffTest](images/nemu-difftest.svg)

DiffTest 让 NEMU（DUT，被测对象）每执行一条指令，就让一个公认正确的模拟器（REF，参考实现，riscv 默认是 Spike）也执行一条，然后比较两边的寄存器。第一条不一致的指令通常就是 bug 所在。

```text
init_difftest(ref_so_file, img_size, port)      init_monitor 第 ⑧ 步
├── dlopen(ref_so_file)，dlsym 出 5 个函数指针：
│     ref_difftest_memcpy / regcpy / exec / raise_intr / init
├── ref_difftest_init(port)
├── ref_difftest_memcpy(RESET_VECTOR, 镜像, img_size, DIFFTEST_TO_REF)
└── ref_difftest_regcpy(&cpu, DIFFTEST_TO_REF)

difftest_step(pc, npc)                          每条指令后，由 trace_and_difftest 调用
├── skip_dut_nr_inst > 0 ：DUT 正在追赶 REF（QEMU 可能一次执行多条），追上了就比较
├── is_skip_ref          ：这条不比较，直接 ref_difftest_regcpy(&cpu, TO_REF) 把 DUT 状态同步给 REF
└── 正常情况             ：ref_difftest_exec(1) → ref_difftest_regcpy(&ref_r, TO_DUT) → checkregs
                            └── isa_difftest_checkregs(&ref_r, pc) 返回 false
                                → nemu_state = ABORT，isa_reg_display()
```

**为什么要跳过（`difftest_skip_ref`）？** 有些指令的结果 REF 无法复现：

- 访问设备：NEMU 的时钟值、按键和 REF 不同，`find_mapid_by_addr` 命中设备时就调用 `difftest_skip_ref()`。
- `ebreak`、非法指令：`set_nemu_state` 也会调用它，因为这是 NEMU 自定义的结束方式。

`src/cpu/difftest/ref.c` 是反过来的用法：用 `CONFIG_TARGET_SHARE` 把 NEMU 编成 `.so`，作为别的 DUT（例如你的 NPC）的 REF。它导出 `difftest_memcpy` 等 5 个函数，目前除 `difftest_init` 外都是 `assert(0)`，后面接 NPC 的 DiffTest 时再实现。

## 11. nemu_state 状态机

![nemu_state](images/nemu-state.svg)

`nemu_state`（`src/utils/state.c`）是整个 NEMU 的“运行状态”，`execute` 循环、`cpu_exec` 的收尾和 `main` 的返回值都依赖它：

| 状态 | 含义 | 谁设置 |
| --- | --- | --- |
| `NEMU_STOP` | 暂停，等待 sdb 命令（初始值） | 静态初始化；`cpu_exec` 跑完 n 条；监视点触发 |
| `NEMU_RUNNING` | 正在执行 | `cpu_exec` 开头 |
| `NEMU_END` | 客户程序执行了 `ebreak` | `set_nemu_state(NEMU_END, pc, a0)` |
| `NEMU_ABORT` | 出错 | `invalid_inst`、DiffTest 的 `checkregs` |
| `NEMU_QUIT` | 用户退出 | `cmd_q`；`device_update` 收到 `SDL_QUIT` |

`main` 最后 `return is_exit_status_bad()`：只有 `END` 且 `halt_ret == 0`（即 `a0 == 0`，HIT GOOD TRAP），或者 `QUIT`，才返回 0。AM 的 `make run` 以及各种测试脚本就是根据这个进程退出码判断测试是否通过的。

## 12. 完整函数调用图

[![完整函数调用图](images/nemu-callgraph-full.svg)](images/nemu-callgraph-full.svg)

这张图包含 `src/` 下（riscv32 + interpreter 会编译的部分）**每一个函数**，以及 `include/` 里被调用到的 `static inline` 辅助函数，共 140 个节点。图很宽，建议点开 SVG 放大看。

- 从左到右是调用深度：最左边是 `main` 和没有调用者的函数，越往右越底层。
- 节点填充色表示子系统：蓝 = Monitor / sdb，灰 = Engine / Utils，橙 = CPU，绿 = ISA，紫 = Memory，青 = Device。节点里的小字是所在源文件。
- 调用边已经和 `gcc -fcallgraph-info` 的输出逐条核对过（`device.c`、`vga.c`、`keyboard.c`、`audio.c` 需要 SDL2 头文件才能编译，这 4 个文件是手工核对的）。
- 为了可读性没有画：libc、readline、SDL2、LLVM 等外部函数；`Log()` 宏内部对 `log_enable` 的调用；`Assert` / `panic` 失败时对 `assert_fail_msg` 的调用（几乎每个函数里都有）。

## 13. 函数索引（全部函数）

“调用者”一栏只列 NEMU 内部的调用者；“—” 表示当前配置下没有调用者。`static` 表示只在本文件可见。

### `src/nemu-main.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `main` | 进程入口 | `init_monitor`（或 `am_init_monitor`）→ `engine_start` → `return is_exit_status_bad()`。`test_expr(...)` 的调用被注释掉了 |

### `src/monitor/monitor.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `init_monitor` | `main` | 按 ①～⑪ 的顺序初始化所有子系统（见第 5 节） |
| `parse_args` (static) | `init_monitor` | `getopt_long` 解析 `-b -l -d -p` 和镜像路径 |
| `load_img` (static) | `init_monitor`、`am_init_monitor` | 把镜像文件读到 `RESET_VECTOR`，返回大小；没有镜像返回 4096。AM 版本从 `bin_start` 拷贝 |
| `welcome` (static) | `init_monitor`、`am_init_monitor` | 打印 trace 开关、编译时间、欢迎语 |
| `am_init_monitor` | `main`（`TARGET_AM`） | NEMU 运行在 AM 上时的精简初始化 |

### `src/monitor/sdb/sdb.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `init_sdb` | `init_monitor` | `init_regex` + `init_wp_pool` |
| `sdb_set_batch_mode` | `parse_args`（`-b`） | 置 `is_batch_mode = true` |
| `sdb_mainloop` | `engine_start` | 命令循环；batch 模式直接 `cmd_c(NULL)` |
| `rl_gets` (static) | `sdb_mainloop` | `readline("(nemu) ")`，非空行加入历史；释放上一行 |
| `cmd_help` (static) | `cmd_table` | 打印命令说明 |
| `cmd_c` (static) | `cmd_table`、`sdb_mainloop`（batch） | `cpu_exec(-1)` |
| `cmd_q` (static) | `cmd_table` | 置 `NEMU_QUIT`，返回 -1 |
| `cmd_si` (static) | `cmd_table` | 校验参数后 `cpu_exec(n)` |
| `cmd_info` (static) | `cmd_table` | `r`：`isa_reg_display`；`w`：遍历监视点 |
| `cmd_expr` (static) | `cmd_table`（`p`） | `expr` 求值并打印 |
| `cmd_watch` (static) | `cmd_table`（`w`） | `new_wp` |
| `cmd_delete` (static) | `cmd_table`（`d`） | `free_wp(atoi(args))` |
| `cmd_x` (static) | `cmd_table` | 求起始地址，`vaddr_read` 打印 N 个字 |

### `src/monitor/sdb/expr.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `init_regex` | `init_sdb` | `regcomp` 编译 `rules[]` 到 `re[]` |
| `expr` | `cmd_expr`、`cmd_x`、`new_wp`、`trace_and_difftest`、`test_expr` | 对外接口：`make_token` + `eval` |
| `make_token` (static) | `expr` | 正则逐条匹配，生成 `tokens[]`，区分单目 `-`、`*` |
| `eval` (static) | `expr`、自身递归 | 分治求值 |
| `check_parentheses` (static) | `eval` | 判断 `[p, q]` 是否被一对匹配的括号包住 |
| `find_main_operator` (static) | `eval` | 找主运算符，同时检查运算符两边是否有操作数 |
| `get_operator_priority` (static) | `find_main_operator` | 运算符优先级 |
| `get_token_type_name` (static) | `find_main_operator` | token 类型转字符串，用于调试打印 |

### `src/monitor/sdb/watchpoint.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `init_wp_pool` | `init_sdb` | 32 个监视点串成 `free_` 链表，`head = NULL` |
| `new_wp` | `cmd_watch` | 分配监视点，记录表达式和初值 |
| `free_wp` | `cmd_delete` | 按编号删除并归还 |
| `get_head` | `cmd_info`、`trace_and_difftest` | 返回 `head`（`head` 是 static，外部只能这样拿到） |

### `src/monitor/sdb/test-expr.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `test_expr` | —（`main` 中被注释） | 读取 `tools/gen-expr` 生成的 “结果 表达式” 文件，逐行比对 `expr` 的结果 |

### `src/engine/interpreter/`

| 函数 | 文件 | 调用者 | 作用 |
| --- | --- | --- | --- |
| `engine_start` | `init.c` | `main` | native：`sdb_mainloop()`；AM：`cpu_exec(-1)` |
| `set_nemu_state` | `hostcall.c` | `decode_exec`（`NEMUTRAP`）、`invalid_inst` | 设置 state / halt_pc / halt_ret，并 `difftest_skip_ref` |
| `invalid_inst` | `hostcall.c` | `decode_exec`（`INV`） | 打印出错 PC 附近 8 字节和排查提示，置 `NEMU_ABORT` |

### `src/cpu/cpu-exec.c`

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `cpu_exec` | `cmd_c`、`cmd_si`、`engine_start`（AM） | 执行 n 条指令的总入口，负责状态切换、计时、打印结果 |
| `execute` (static) | `cpu_exec` | 主循环：`exec_once` → 计数 → `trace_and_difftest` → `device_update` |
| `exec_once` (static) | `execute` | 设置 `Decode`、调用 `isa_exec_once`、更新 `cpu.pc`、生成 itrace 字符串 |
| `trace_and_difftest` (static) | `execute` | itrace 写日志 / 打印、DiffTest、监视点检查 |
| `statistic` (static) | `cpu_exec`、`assert_fail_msg` | 打印 host 用时、指令数、模拟频率 |
| `assert_fail_msg` | `Assert` / `panic` 宏 | 断言失败时打印所有寄存器和统计信息 |

### `src/cpu/difftest/dut.c`（`CONFIG_DIFFTEST`）

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `init_difftest` | `init_monitor` | `dlopen` REF，同步镜像和寄存器；未开 DiffTest 时是空函数 |
| `difftest_step` | `trace_and_difftest` | 每条指令后比较（见第 10 节） |
| `checkregs` (static) | `difftest_step` | 调 `isa_difftest_checkregs`，不一致则 ABORT 并打印寄存器 |
| `difftest_skip_ref` | `set_nemu_state`、`find_mapid_by_addr` | 标记下一次比较跳过 |
| `difftest_skip_dut` | — | 让 REF 先走 `nr_ref` 条，DUT 在 `nr_dut` 条内追上（为 QEMU 准备） |

`include/cpu/difftest.h` 中还声明了 `difftest_attach`、`difftest_detach`、`difftest_set_patch`：未开 DiffTest 时它们是空的 inline 函数，`dut.c` 中没有实现，也没有调用者。

### `src/cpu/difftest/ref.c`（`CONFIG_TARGET_SHARE`，NEMU 当 REF）

| 函数 | 调用者 | 作用 |
| --- | --- | --- |
| `difftest_init` | 外部 DUT（经 `dlsym`） | `init_mem` + `init_isa` |
| `difftest_memcpy` / `difftest_regcpy` / `difftest_exec` / `difftest_raise_intr` | 外部 DUT | 目前都是 `assert(0)`，待实现 |

### `include/cpu/*.h`（`static inline`）

| 函数 | 文件 | 调用者 | 作用 |
| --- | --- | --- | --- |
| `inst_fetch` | `ifetch.h` | `isa_exec_once`、`invalid_inst` | `vaddr_ifetch(*pc, len)` 并让 `*pc += len` |
| `pattern_decode` | `decode.h` | `INSTPAT` 宏（`decode_exec`） | 把 `"01?"` 模式串转成 key / mask / shift |
| `pattern_decode_hex` | `decode.h` | — | 十六进制模式串版本，x86 用 |
| `difftest_check_reg` | `difftest.h` | — | 比较单个寄存器并打印差异，供 `isa_difftest_checkregs` 使用 |

### `src/isa/riscv32/`

| 函数 | 文件 | 调用者 | 作用 |
| --- | --- | --- | --- |
| `init_isa` | `init.c` | `init_monitor`、`am_init_monitor`、`difftest_init` | 拷贝内置镜像，`restart` |
| `restart` (static) | `init.c` | `init_isa` | `cpu.pc = RESET_VECTOR`，`gpr[0] = 0` |
| `isa_exec_once` | `inst.c` | `exec_once` | 取指 + `decode_exec` |
| `decode_exec` (static) | `inst.c` | `isa_exec_once` | 指令模式表，执行指令语义 |
| `decode_operand` (static) | `inst.c` | `decode_exec`（`INSTPAT_MATCH`） | 取寄存器操作数、拼立即数 |
| `isa_reg_display` | `reg.c` | `cmd_info`、`checkregs`、`assert_fail_msg` | 打印 32 个通用寄存器和 pc |
| `isa_reg_str2val` | `reg.c` | `eval` | 寄存器名（可带 `$`）或 `pc` → 值 |
| `check_reg_idx` | `local-include/reg.h` | `gpr()` 宏、`reg_name` | `RT_CHECK` 时检查下标范围 |
| `reg_name` | `local-include/reg.h` | — | 下标 → 寄存器名 |
| `isa_difftest_checkregs` | `difftest/dut.c` | `checkregs` | **待实现**：比较 `ref_r` 和 `cpu`，当前直接 `return false` |
| `isa_difftest_attach` | `difftest/dut.c` | — | 空函数 |
| `isa_raise_intr` | `system/intr.c` | — | PA3：触发异常，返回异常入口地址 |
| `isa_query_intr` | `system/intr.c` | — | PA4：查询待处理中断，当前返回 `INTR_EMPTY` |
| `isa_mmu_translate` | `system/mmu.c` | — | PA4：页表翻译；`isa_mmu_check` 在 `isa-def.h` 中定义为恒返回 `MMU_DIRECT` |

### `src/memory/` 与 `include/memory/`

| 函数 | 文件 | 调用者 | 作用 |
| --- | --- | --- | --- |
| `vaddr_ifetch` | `vaddr.c` | `inst_fetch` | → `paddr_read` |
| `vaddr_read` | `vaddr.c` | `decode_exec`（`Mr`）、`cmd_x`、`eval` | → `paddr_read` |
| `vaddr_write` | `vaddr.c` | `decode_exec`（`Mw`） | → `paddr_write` |
| `init_mem` | `paddr.c` | `init_monitor`、`am_init_monitor`、`difftest_init` | 可选的随机填充，打印内存范围 |
| `paddr_read` / `paddr_write` | `paddr.c` | `vaddr_*` | 分发到 pmem、MMIO 或 `out_of_bound` |
| `pmem_read` / `pmem_write` (static) | `paddr.c` | `paddr_read` / `paddr_write` | `host_read` / `host_write(guest_to_host(addr))` |
| `guest_to_host` | `paddr.c` | `pmem_*`、`load_img`、`init_isa`、`init_difftest` | 客户物理地址 → host 指针 |
| `host_to_guest` | `paddr.c` | — | 反向转换 |
| `out_of_bound` (static) | `paddr.c` | `paddr_*` | `panic` 并打印 pc |
| `in_pmem` | `paddr.h` | `paddr_*`、`add_mmio_map` | 地址是否落在 `pmem` 内 |
| `host_read` / `host_write` | `host.h` | `pmem_*`、`map_read` / `map_write` | 按 1 / 2 / 4（/ 8）字节读写 host 内存 |

### `src/device/`（`CONFIG_DEVICE`）

| 函数 | 文件 | 调用者 | 作用 |
| --- | --- | --- | --- |
| `init_device` | `device.c` | `init_monitor`、`am_init_monitor` | 初始化映射池、各设备、定时器 |
| `device_update` | `device.c` | `execute` | 限流到 60 Hz；刷屏；处理 SDL 事件 |
| `sdl_clear_event_queue` | `device.c` | `sdb_mainloop` | 清空 SDL 事件队列 |
| `init_map` | `io/map.c` | `init_device` | `malloc` 2 MiB 的 `io_space` |
| `new_space` | `io/map.c` | 各 `init_xxx` | 从池中按页分配设备空间 |
| `map_read` / `map_write` | `io/map.c` | `mmio_*`、`pio_*` | 设备访问的公共后端 |
| `check_bound` (static) | `io/map.c` | `map_read` / `map_write` | 地址不属于任何设备或越界时报错 |
| `invoke_callback` (static) | `io/map.c` | `map_read` / `map_write` | 回调非 NULL 才调用 |
| `find_mapid_by_addr` | `device/map.h` | `fetch_mmio_map`、`pio_*` | 线性查找命中的映射，命中时 `difftest_skip_ref` |
| `map_inside` | `device/map.h` | `find_mapid_by_addr` | `low <= addr <= high` |
| `add_mmio_map` | `io/mmio.c` | 各 `init_xxx` | 检查重叠后登记到 `maps[16]` |
| `mmio_read` / `mmio_write` | `io/mmio.c` | `paddr_read` / `paddr_write` | MMIO 入口 |
| `fetch_mmio_map` (static) | `io/mmio.c` | `mmio_*` | 地址 → `IOMap*`，找不到为 NULL |
| `report_mmio_overlap` (static) | `io/mmio.c` | `add_mmio_map` | 区间重叠时 `panic` |
| `add_pio_map` / `pio_read` / `pio_write` | `io/port-io.c` | —（x86 才用） | 端口 I/O |
| `init_serial` | `serial.c` | `init_device` | 8 字节串口寄存器 |
| `serial_io_handler` (static) | `serial.c` | `invoke_callback` | 写 offset 0 → `serial_putc` |
| `serial_putc` (static) | `serial.c` | `serial_io_handler` | `putc(ch, stderr)`（AM 下 `putch`） |
| `init_timer` | `timer.c` | `init_device` | 8 字节 RTC；注册 `timer_intr` 到 alarm |
| `rtc_io_handler` (static) | `timer.c` | `invoke_callback` | 读高 32 位时更新时间 |
| `timer_intr` (static) | `timer.c` | `alarm_sig_handler`（函数指针） | RUNNING 时调用 `dev_raise_intr` |
| `init_i8042` | `keyboard.c` | `init_device` | 4 字节键盘数据寄存器，初始化键码表 |
| `init_keymap` (static) | `keyboard.c` | `init_i8042` | SDL scancode → NEMU 键码 |
| `send_key` | `keyboard.c` | `device_update` | RUNNING 时把按键放入队列 |
| `key_enqueue` / `key_dequeue` (static) | `keyboard.c` | `send_key` / `i8042_data_io_handler` | 1024 项环形队列 |
| `i8042_data_io_handler` (static) | `keyboard.c` | `invoke_callback` | 读时取出一个按键 |
| `init_vga` | `vga.c` | `init_device` | 注册 vgactl、vmem，初始化 SDL 窗口 |
| `init_screen` (static) | `vga.c` | `init_vga` | `SDL_Init`、创建窗口和纹理 |
| `update_screen` (static inline) | `vga.c` | `vga_update_screen`（待实现） | 把 vmem 画到窗口 |
| `vga_update_screen` | `vga.c` | `device_update` | **TODO**：同步寄存器非 0 时刷新并清零 |
| `screen_width` / `screen_height` / `screen_size` (static) | `vga.c` | `init_vga` | 400×300（或 800×600）及显存字节数 |
| `init_audio` | `audio.c` | `init_device` | 注册声卡控制寄存器和流缓冲 |
| `audio_io_handler` (static) | `audio.c` | `invoke_callback` | 空，待实现 |
| `init_disk` | `disk.c` | `init_device` | 空 |
| `init_sdcard` | `sdcard.c` | `init_device` | 注册 SDHCI 寄存器，打开 SD 卡镜像 |
| `sdcard_io_handler` / `sdcard_handle_cmd` / `prepare_rw` (static) | `sdcard.c` | `invoke_callback` 起 | 模拟 SD 卡命令和数据读写 |
| `dev_raise_intr` | `intr.c` | `timer_intr` | 空，PA4 实现 |
| `init_alarm` | `alarm.c` | `init_device`（非 AM） | `sigaction(SIGVTALRM)` + `setitimer` 60 Hz |
| `add_alarm_handle` | `alarm.c` | `init_timer` | 注册定时回调，最多 8 个 |
| `alarm_sig_handler` (static) | `alarm.c` | 内核信号 | 依次调用已注册的回调 |

### `src/utils/`

| 函数 | 文件 | 调用者 | 作用 |
| --- | --- | --- | --- |
| `init_log` | `log.c` | `init_monitor` | 打开日志文件，默认 stdout |
| `log_enable` | `log.c` | `log_write` 宏（`Log`、itrace） | 指令数在 `[TRACE_START, TRACE_END]` 内才写日志 |
| `is_exit_status_bad` | `state.c` | `main` | 计算进程退出码 |
| `get_time` | `timer.c` | `cpu_exec`、`device_update`、`rtc_io_handler` | 自启动以来的微秒数 |
| `get_time_internal` (static) | `timer.c` | `get_time`、`init_rand` | `gettimeofday` / `clock_gettime` / AM 时钟 |
| `init_rand` | `timer.c` | `init_monitor`、`am_init_monitor` | 用当前时间设随机种子 |
| `init_disasm` | `disasm.cc` | `init_monitor`（ITRACE） | 初始化 LLVM MC 反汇编器 |
| `disassemble` | `disasm.cc` | `exec_once`（ITRACE） | 把指令字节反汇编成字符串 |

## 14. 常用宏速查

| 宏 | 定义位置 | 作用 |
| --- | --- | --- |
| `Log(fmt, ...)` | `debug.h` | 打印蓝色的 `[文件:行 函数] ...` 到 stdout，并通过 `log_write` 写入日志 |
| `Assert(cond, fmt, ...)` | `debug.h` | 条件不成立时：打印红色信息 → `assert_fail_msg()`（打印寄存器和统计）→ `assert` |
| `panic(fmt, ...)` / `TODO()` | `debug.h` | `Assert(0, ...)` / `panic("please implement me")` |
| `IFDEF(CONFIG_X, code)` / `IFNDEF` | `macro.h` | 选项定义了才保留 / 没定义才保留 `code` |
| `MUXDEF(CONFIG_X, a, b)` | `macro.h` | 选项定义了取 `a`，否则取 `b`，编译期选择 |
| `BITS(x, hi, lo)` | `macro.h` | 取 `x[hi:lo]`，类似 Verilog |
| `SEXT(x, len)` | `macro.h` | 把低 `len` 位符号扩展成 64 位 |
| `ARRLEN(arr)` / `STRLEN(s)` | `macro.h` | 数组元素个数 / 字符串常量长度 |
| `concat(a, b)` / `str(x)` | `macro.h` | 记号拼接 / 字符串化（先展开宏） |
| `INSTPAT(pat, name, type, ...)` | `cpu/decode.h` | 一条指令的模式、类型和语义 |
| `INSTPAT_START()` / `INSTPAT_END()` | `cpu/decode.h` | 模式表的开始和结束标签，命中后 `goto` 到结束 |
| `R(i)` / `Mr` / `Mw` | `isa/riscv32/inst.c` | `gpr(i)` / `vaddr_read` / `vaddr_write` |
| `NEMUTRAP(pc, code)` / `INV(pc)` | `cpu/cpu.h` | `set_nemu_state(NEMU_END, pc, code)` / `invalid_inst(pc)` |
| `gpr(idx)` | `isa/riscv32/local-include/reg.h` | `cpu.gpr[check_reg_idx(idx)]` |
| `io_read` / `io_write` | `macro.h` | 只在 `TARGET_AM` 下使用，调用 AM 的 IOE |

## 15. 当前代码状态与注意事项

以下是写这份文档时读代码发现的情况，按“马上会碰到”的顺序排列：

1. **SDL2 开发库没有安装。** 本机没有 `/usr/include/SDL2`，`pkg-config sdl2` 也找不到。所以在 menuconfig 里打开 `Devices` 后，`device.c`、`vga.c`、`keyboard.c`、`audio.c` 会编译失败，需要先安装 `libsdl2-dev`。
2. **`CONFIG_DEVICE` 未开启。** 在此之前，访问 `0xa0000000` 一带的地址会走到 `out_of_bound` 并报错。
3. **`vga_update_screen` 是 TODO，`audio_io_handler` 是空函数。** 这些是 PA2 设备部分需要实现的。
4. **`isa_difftest_checkregs` 直接 `return false`。** 如果现在打开 DiffTest，第一条指令就会被判为不一致并 ABORT。需要先实现它（可以用 `difftest_check_reg` 逐个比较 32 个寄存器和 pc）。
5. **sdb 命令没有检查空参数。** `p`、`w`、`d` 不带参数时，`args` 为 `NULL`，会分别在 `make_token`、`strdup`、`atoi` 中解引用空指针导致段错误。
6. **`find_main_operator` 每次都打印全部 token。** 这行调试输出在开着 `CONFIG_WATCHPOINT` 且设置了监视点时，**每执行一条指令都会触发**，输出量很大，也会显著拖慢运行速度。
7. **`expr.c` 的 `tokens[30000000]`。** `sizeof(Token)` 是 36 字节，这个数组约占 1 GiB 的 `.bss`。Linux 按需分配物理页，平时只是虚拟地址空间变大，但 `nemu` 的内存占用统计会显得很大。
8. **PA3、PA4 的接口还是空的：** `isa_raise_intr`、`isa_query_intr`、`isa_mmu_translate`、`dev_raise_intr`。
