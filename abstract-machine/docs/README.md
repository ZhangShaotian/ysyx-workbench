# AbstractMachine（AM）运行时环境说明

> 适用范围：`ysyx-workbench/abstract-machine`（主仓库提交 `48e19bd` 时的代码），重点是 D4 用到的 `riscv32-nemu` 和 `minirv-npc`。
> 文档版本：rev 1，2026-12-06。图片在 [`images/`](images/) 下，均为 SVG，VS Code 的 Markdown 预览可以直接看。
>
> 按模块（TRM / IOE / CTE / VME / MPE）拆开讲 klib、AM、NEMU、NPC 如何配合的文档在 [`modules/`](modules/README.md)。

## 1. AM 是什么，解决什么问题

裸机程序（没有操作系统）想要运行，至少要回答几个问题：

- 程序从哪个地址开始执行？栈放在哪里？
- `main()` 返回之后怎么办？怎么告诉外界"我跑完了，结果是对还是错"？
- 想打印一个字符、读一下时钟，要去访问哪个设备地址？

这些问题的答案**每个平台都不一样**：NEMU 用 C 语言模拟设备，NPC 是你自己写的 RTL，Linux 上则是普通进程。如果每个测试程序都自己处理这些差异，程序就没法复用。

AM 的做法是在"程序"和"硬件"之间加一层很薄的抽象：

- **对上**，用 `am/include/am.h` 给出一组固定的函数，例如 `halt()`、`putch()`、`ioe_read()`。程序和 klib 只调用这些函数。
- **对下**，每个平台（`ARCH`）各自实现这组函数，例如 `riscv32-nemu`、`minirv-npc`。

结果就是：**同一份 `dummy.c`，`ARCH=riscv32-nemu` 编译就能在 NEMU 上跑，`ARCH=minirv-npc` 编译就能在 NPC 上跑，源码一行都不用改。** 这也是讲义说"之前在 riscv32-nemu 上能运行的程序，都能重新编译到 minirv-npc 运行在 NPC 上"的原因。

## 2. 分层架构

![AM 分层架构](images/am-layers.svg)

自上而下共五层：

| 层 | 位置 | 作用 |
| --- | --- | --- |
| ① 程序 | `am-kernels/` | cpu-tests、riscv-tests 等，入口是 `int main(const char *args)` |
| ② 运行库 | `abstract-machine/klib/` | 用 AM API 实现的迷你 libc（`memset`、`printf`……），与架构无关 |
| ③ 抽象接口 | `am/include/am.h`、`amdev.h` | 所有 ARCH 必须提供的函数，分成 TRM / IOE / CTE / VME / MPE 五组 |
| ④ 架构实现 | `am/src/`、`scripts/$(ARCH).mk` | 针对某个 ISA + 平台的具体实现和编译参数 |
| ⑤ 执行平台 | NEMU、NPC、Linux | 真正执行指令的"硬件" |

第 ③ 层的五组 API：

| 模块 | 含义 | 主要接口 | 什么时候需要 |
| --- | --- | --- | --- |
| **TRM**（Turing Machine） | 最小可运行环境：有内存、能计算、能结束 | `heap`、`putch()`、`halt()`，以及调用 `main()` | D4（现在） |
| **IOE**（I/O Extension） | 设备访问，按"抽象寄存器"编号读写 | `ioe_init()`、`ioe_read()`、`ioe_write()`，寄存器定义在 `amdev.h` | D5 |
| **CTE**（Context Extension） | 异常、中断、上下文切换 | `cte_init()`、`yield()`、`kcontext()` | 后续阶段 |
| **VME**（Virtual Memory Extension） | 虚拟内存 | `vme_init()`、`map()`、`ucontext()` | 后续阶段 |
| **MPE**（Multi-Processor Extension） | 多处理器 | `mpe_init()`、`cpu_count()` | 后续阶段 |

D4 阶段只用到 TRM：程序能从固定地址启动、有栈、`main` 返回后能通过 `halt()` 结束并报告结果。

## 3. 目录结构

```text
abstract-machine/
├── Makefile                 # 核心构建规则：所有程序、am、klib 最终都 include 它
├── am/
│   ├── Makefile             # 把 AM_SRCS 打包成 am-$(ARCH).a
│   ├── include/
│   │   ├── am.h             # ③ 抽象接口（TRM/IOE/CTE/VME/MPE）
│   │   ├── amdev.h          # IOE 的抽象设备寄存器（AM_TIMER_UPTIME 等）
│   │   └── arch/riscv.h     # Context 结构等与 ISA 相关的定义
│   └── src/
│       ├── riscv/
│       │   ├── riscv.h      # inb/outb 等 MMIO 访问函数
│       │   ├── nemu/        # riscv32-nemu 的 start.S、cte.c、trap.S、vme.c
│       │   └── npc/         # *-npc 的 start.S、trm.c、ioe.c、timer.c、input.c、cte.c…
│       │       └── libgcc/  # 软件乘除法（rv32e 没有 M 扩展时需要）
│       ├── platform/nemu/   # NEMU 平台通用部分：trm.c、ioe/*、include/nemu.h
│       └── native/ x86/ mips/ loongarch/   # 其他 ARCH，D 阶段用不到
├── klib/                    # ② 迷你 libc
├── scripts/
│   ├── linker.ld            # 链接脚本：决定 .text/.data/.bss/栈/堆的位置
│   ├── isa/riscv.mk         # RISC-V 通用：交叉编译器前缀、-march、-static
│   ├── platform/nemu.mk     # NEMU 平台：源文件列表、链接参数、image/run 目标
│   ├── platform/npc.mk      # NPC 平台：同上；run 目标调用 npc/scripts/run_am.py
│   ├── riscv32-nemu.mk      # ARCH=riscv32-nemu 的入口
│   ├── minirv-npc.mk        # ARCH=minirv-npc 的入口（D4 使用）
│   └── riscv32e-npc.mk      # ARCH=riscv32e-npc 的入口（之后的阶段）
├── tools/minirv/            # minirv 编译器包装：minirv-gcc、inst-replace.h、gen-lut.c
└── docs/                    # 本文档和图片
```

## 4. ARCH 机制：一次编译选出一套实现

`ARCH` 的格式是 `ISA-PLATFORM`。`$(AM_HOME)/Makefile` 做三件事：

1. 检查 `scripts/$(ARCH).mk` 存在，然后拆出 `ISA` 和 `PLATFORM`：`minirv-npc` → `ISA=minirv`，`PLATFORM=npc`。
2. 加上 `-D__ISA_MINIRV__`、`-D__PLATFORM_NPC` 等宏，C 代码可以据此条件编译。例如 `riscv/npc/trm.c` 用 `__ISA_MINIRV__` 把 `PMEM_SIZE` 设成 512 KiB。
3. `-include scripts/$(ARCH).mk`，由它决定用哪些源文件、哪个编译器、什么链接参数。

三个 RISC-V ARCH 的对比：

| | `riscv32-nemu` | `minirv-npc` | `riscv32e-npc` |
| --- | --- | --- | --- |
| 入口文件 | `scripts/riscv32-nemu.mk` | `scripts/minirv-npc.mk` | `scripts/riscv32e-npc.mk` |
| 平台部分 | `platform/nemu.mk` | `platform/npc.mk` | `platform/npc.mk` |
| 编译器 | `riscv64-linux-gnu-gcc` | `tools/minirv/minirv-gcc`（包装 gcc） | `riscv64-linux-gnu-gcc` |
| `-march` | `rv32im_zicsr` | `rv32e_zicsr`，再改写成 8 条指令 | `rv32e_zicsr` |
| 额外源文件 | `riscv/nemu/*`、`platform/nemu/*` | `riscv/npc/*` + `libgcc/*` | `riscv/npc/*` + `libgcc/*` |
| 内存大小（`PMEM_SIZE`） | 128 MiB | 512 KiB | 128 MiB |
| `make run` 做什么 | `make -C $NEMU_HOME run` | `npc/scripts/run_am.py` | 尚未提供 |

## 5. 构建流程

![AM 构建与运行流程](images/am-build-flow.svg)

以讲义要求的命令为例：

```bash
cd ysyx-workbench
export AM_HOME=$PWD/abstract-machine
export NPC_HOME=$PWD/npc
cd am-kernels/tests/cpu-tests
make ARCH=minirv-npc ALL=dummy run
```

1. **生成临时 Makefile**：`cpu-tests/Makefile` 给每个测试写一个 `Makefile.dummy`，内容只有 `NAME`、`SRCS` 和 `include $(AM_HOME)/Makefile`，再用 `make -f Makefile.dummy run` 执行。
2. **载入架构配置**：`$(AM_HOME)/Makefile` 拆出 `ISA`/`PLATFORM`，include `scripts/minirv-npc.mk`。后者又 include `isa/riscv.mk` 和 `platform/npc.mk`，并把 `CC`/`AS`/`CXX` 换成 `minirv-gcc`。
3. **编译**：`tests/dummy.c` → `build/minirv-npc/tests/dummy.o`；同时递归 `make -C am archive` 和 `make -C klib archive`，得到 `am-minirv-npc.a` 和 `klib-minirv-npc.a`。
4. **链接**：`ld -T scripts/linker.ld --defsym=_pmem_start=0x80000000 -e _start --gc-sections` → `build/dummy-minirv-npc.elf`。
5. **生成镜像**（`image` 目标）：`objdump -d` → `.txt`（反汇编，调试用）；`objcopy -O binary` → `.bin`（从 0x80000000 开始的纯内存内容）。
6. **运行**（`run` 目标，定义在 `platform/npc.mk`）：调用 `npc/scripts/run_am.py`。
   - 检查 ELF 是 32 位 RISC-V、入口是 0x80000000、`.bin` 不超过 512 KiB。
   - 用 `nm` 找到 `halt` 函数的地址。
   - 把 `.bin` 每 4 字节转成一行，生成 `.hex`。
   - 执行 `make -C npc sim MODULENAME=ysyx_v3_TopProc_minirv HEX=… BASE=0x80000000 HALT=<halt 地址> CYCLES=1000000 WAVE=0`。
7. **汇总**：`cpu-tests/Makefile` 根据退出码把 `[dummy] PASS` 或 `***FAIL***` 写进 `.result` 并打印。

产物都在 `am-kernels/tests/cpu-tests/build/`：`dummy-minirv-npc.{elf,txt,bin,hex}`。波形在 `npc/build/ysyx_v3_TopProc_minirv/waveform.fst`。

换成 `ARCH=riscv32-nemu` 时，第 1–5 步完全相同（只是编译器和源文件不同），第 6 步改为 `make -C $NEMU_HOME ISA=riscv32 run IMG=….bin ARGS="-l nemu-log.txt -b"`。

## 6. minirv-gcc：为什么 8 条指令也能跑 C 程序

NPC v3 只实现了 `add addi lui lw lbu sw sb jalr`（外加结束用的 `ebreak`），但 gcc 生成的代码会用到 `beq`、`jal`、`sub`、`sll`、`and` 等。`tools/minirv/minirv-common.sh` 在普通编译中间插入了改写步骤：

1. `riscv64-linux-gnu-gcc -S` 先把 C 编译成汇编 `.S`（`.S` 源文件直接复制）。
2. 用 `sed` 把 `lw a0, sym` 这类带符号的伪指令展开成 `la a0, sym; lw a0, 0(a0)`，方便后续宏处理。
3. 在汇编文件第一行插入 `#include "inst-replace.h"`。这个头文件用**同名汇编宏**重新定义了 `jal`、`beq`、`bne`、`blt`、`sub`、`sll`、`srl`、`and`、`or`、`xor`、`slt`、`lb`、`lh`、`sh` 等指令，每一条都展开成只用 8 条基础指令的序列。
   - 需要临时寄存器时借用 `tp`、`gp`，并利用 `sp` 下方的栈空间暂存。
   - 按位运算和移位没法用加法直接做，就**查表**：`gen-lut.c` 第一次编译时生成 `lut.bin`（包含 8 位的 and/or/xor 表和 sll/srl/sra 表），用 `.incbin` 链接进程序。
4. `riscv64-linux-gnu-gcc -c` 把改写后的汇编编译成 `.o`，再把 ELF `e_flags` 的一个字节写成 `0x80`，标记这是 minirv 程序。

在 `build/dummy-minirv-npc.txt` 里能看到改写结果：

```text
8000000c <jal_1>:                       # 原来是 jal _trm_init
8000000c:  800000b7   lui  ra,0x80000
80000010:  03008093   addi ra,ra,48
80000014:  000080e7   jalr ra

80000020 <halt>:
80000020:  00100073   ebreak
80000024:  80000237   lui  tp,0x80000    # 原来的 while (1); 变成跳回自己
80000028:  02420213   addi tp,tp,36
8000002c:  00020067   jr   tp
```

**代价与限制**：

- 程序不能自己使用 `tp`、`gp`，也不能依赖 `sp` 下方的数据。riscv-arch-test 使用了这些寄存器，所以讲义说它无法在 minirv-npc 上运行。
- 一条指令可能展开成几十条，程序会变大、变慢，但正确性不受影响。
- 乘除法本来就没有对应指令（`rv32e` 不含 M 扩展），所以 `scripts/minirv-npc.mk` 额外链接了 `riscv/npc/libgcc/` 里的软件实现（`__mulsi3`、`__divsi3` 等）。

## 7. 运行时：内存布局与启动流程

![AM 运行时与 NEMU/NPC 的交互](images/am-runtime-nemu-npc.svg)

### 7.1 内存布局（`scripts/linker.ld`）

链接脚本从 `_pmem_start + _entry_offset`（即 0x80000000）开始依次放置：

1. `.text`：`entry` 段（`_start`）一定在最前面，所以复位 PC = 0x80000000 时执行的第一条指令就是 `_start`。
2. `.rodata`、`.data`、`.bss`。
3. 按 0x1000 对齐后留出 **32 KiB 栈**：`_stack_top` 到 `_stack_pointer`，栈从 `_stack_pointer` 向低地址增长。
4. 之后按 0x1000 对齐得到 `_heap_start`。TRM 的 `heap = [_heap_start, PMEM_END)` 交给 `malloc` 等使用。

`PMEM_END = 0x80000000 + PMEM_SIZE`：NEMU 是 128 MiB；minirv-npc 是 512 KiB，与 v3 RTL 里数据 RAM 的大小一致。

> 这就是讲义要求"把 NPC 的 PC 初值改成 0x80000000"的原因：链接脚本把 `_start` 放在这里，平台必须从这里开始取指。

### 7.2 启动到结束

两个平台的启动代码完全一样（`riscv/nemu/start.S` 与 `riscv/npc/start.S` 内容相同）：

```text
复位 PC=0x80000000
 └─ _start            (start.S)   s0 = 0; sp = _stack_pointer; jal _trm_init
     └─ _trm_init()   (trm.c)     ret = main(mainargs);
         ├─ main(args)            用户程序
         └─ halt(ret) (trm.c)     a0 = ret; ebreak; while (1);
```

`mainargs` 由 `make … mainargs=xxx` 传入，编译时通过 `-DMAINARGS` 固化在镜像里。

## 8. AM 与 NEMU、NPC 的交互

AM 程序**不会主动调用**平台的任何函数，它只执行指令、读写内存。平台通过**约定**认出程序的意图：

| 约定 | AM 一侧 | 平台一侧 |
| --- | --- | --- |
| 从哪里开始 | 链接到 0x80000000，`_start` 在最前 | 复位 PC = 0x80000000，把镜像放在这里 |
| 程序结束 | `halt(code)`：`a0 = code; ebreak` | 遇到 `ebreak` 就停止，读 `a0` 判断成败 |
| 输出字符 | `putch(ch)` 写串口地址 | 把这个地址当作设备，而不是普通内存 |
| 设备 | `ioe_read/write` 读写设备地址 | 在对应地址实现设备行为（MMIO） |

### 8.1 和 NEMU 的交互

- **装载**：`nemu/src/monitor/monitor.c` 的 `load_img()` 把 `.bin` 读到客户内存 `RESET_VECTOR = CONFIG_MBASE + CONFIG_PC_RESET_OFFSET = 0x80000000`。
- **结束**：`platform/nemu/trm.c` 的 `halt()` 调用 `nemu_trap(code)`，展开为 `mv a0, code; ebreak`。NEMU 的 `isa/riscv32/inst.c` 把 `ebreak` 译码为 `NEMUTRAP(s->pc, R(10))`，设置 `nemu_state = NEMU_END`、`halt_ret = a0`。`cpu/cpu-exec.c` 据此打印 **HIT GOOD TRAP**（`a0 == 0`）或 **HIT BAD TRAP**。
- **输出**：`putch()` 调用 `outb(SERIAL_PORT, ch)`，`SERIAL_PORT = 0xa00003f8`。地址不在 pmem 范围内，`paddr_write()` 会转交 `mmio_write()`，由 NEMU 的串口设备打印出来。注意：**当前 `nemu/.config` 没有打开 `CONFIG_DEVICE`**，此时 `printf` 一类的输出会因地址越界而报错。
- **设备**：`platform/nemu/ioe/*` 通过 `0xa0000000` 起的 MMIO 地址访问时钟、键盘、VGA 等（D5 的内容）。

### 8.2 和 NPC 的交互

- **装载**：`run_am.py` 把 `.bin` 转成 `.hex`。v3 RTL 的指令 ROM 和数据 RAM 都在 `initial` 块里用 `$readmemh(+hex)` 装入同一份镜像，起始地址取 `+base=0x80000000`。
- **结束**：`riscv/npc/trm.c` 的 `halt()` 把 `code` 放进 `a0` 再执行 `ebreak`。RTL 顶层在 `inst == 0x00100073` 时通过 DPI-C 调用 C++ 的 `sim_exit()`。`npc/csrc/main_sim.cpp` 里的 `sim_exit()` 记下 `debug_pc` 和 `x10`，设置 `gotFinish` 让仿真循环停下。
- **判定**（NPC 版的 HIT GOOD/BAD TRAP）：`main_sim.cpp` 检查停下时的 PC 是否等于 `+halt` 传入的 `halt` 地址，以及 `a0` 是否为 0。
  - 都满足 → `[RESULT] PASS`，进程返回 0。
  - 否则 → `[RESULT] FAIL`，返回 1。
  - 跑满 `CYCLES` 还没遇到 `ebreak` → `[RESULT] TIMEOUT`，返回 1。

  返回值一路传回 `make`，cpu-tests 就能统计 PASS/FAIL。
- **输出与设备**：`riscv/npc/trm.c` 的 `putch()` 目前是空函数；`ioe.c`、`timer.c`、`input.c` 只返回 0。NPC 现在还没有任何设备，D5 会补上。

## 9. 对照讲义：D4「搭建面向 minirv 的 AM 运行时环境」

| 讲义任务 | 本仓库的实现 |
| --- | --- |
| 更新 AM，获得 minirv-npc 支持 | `scripts/minirv-npc.mk`、`tools/minirv/` 已存在 |
| PC 初值改为 0x80000000 | v3 的 `+base` 默认 0x80000000，`run_am.py` 显式传入 |
| 为 minirv-npc 提供 `run` 目标 | `scripts/platform/npc.mk` 中的 `run:`，调用 `npc/scripts/run_am.py` |
| 在 `halt()` 中加入 `ebreak` | `am/src/riscv/npc/trm.c`，`a0` 保存退出码 |
| 实现 HIT GOOD/BAD TRAP | `npc/csrc/main_sim.cpp` 输出 `[RESULT] PASS/FAIL/TIMEOUT` |
| 运行 cpu-tests、riscv-tests | 见仓库根目录 README：35 个 cpu-tests 通过，38 个 RV32I riscv-tests 通过 |

## 10. 常用命令

```bash
cd ysyx-workbench
export AM_HOME=$PWD/abstract-machine NPC_HOME=$PWD/npc NEMU_HOME=$PWD/nemu

# 只编译，不运行
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc ALL=dummy

# 编译并在 NPC 上运行一个 / 全部 cpu-tests
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc ALL=dummy run
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc run

# 同一个程序放到 NEMU 上对照
make -C am-kernels/tests/cpu-tests ARCH=riscv32-nemu ALL=dummy run

# riscv-tests（整数指令集合）
make -C am-kernels/tests/riscv-tests ARCH=minirv-npc TEST_ISA=i run

# 运行后打开波形：在 npc 的 run 目标上加 WAVE=1
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc ALL=dummy run WAVE=1
```

调试时最有用的是反汇编文件 `build/<name>-<ARCH>.txt`：可以对照 PC 找到出错的指令，也能看到 minirv-gcc 把每条指令改写成了什么。

## 11. 现状与注意事项

- **halt 地址被打了两次 ebreak**：`trm.c` 的 `halt()` 里已经有 `ebreak`，`run_am.py` 仍会传 `HALT=<halt 地址>`，让指令 ROM 在同一位置再写一次 `ebreak`。两者一致，所以没有副作用；`+halt` 真正有用的是让 `main_sim.cpp` 核对"停在了 halt 里"。
- **klib 还没写完**：`string.c` 中的 `strlen`、`strncpy`、`strncmp`、`memmove`、`memcpy`，`stdio.c` 中的 `printf`、`vsprintf`、`snprintf`、`vsnprintf`，以及 `stdlib.c` 中的 `malloc` 仍是 `panic("Not implemented")`。用到它们的程序会失败。
- **NPC 没有输出**：`putch()` 是空函数，`printf` 即使实现了，在 NPC 上也看不到输出，要到 D5 加串口。
- **NEMU 的设备未开启**：`nemu/.config` 中 `CONFIG_DEVICE` 未设置，在 NEMU 上调用 `putch()` 会访问越界。
- **只支持 v3**：`run_am.py` 要求 `MODULENAME=ysyx_v3_TopProc_minirv`，镜像不能超过 512 KiB。
