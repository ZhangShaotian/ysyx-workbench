# AM × NEMU × NPC 深度解析：两条 `make … run` 命令背后的每一步

> **适用范围**：主仓库提交 `f4f3f9b`（分支 `pa2`）。文中所有命令输出、地址、周期数、文件大小都是 **2026-12-07 在本机实测** 的结果，不是推测。
>
> **工具链**：riscv64-linux-gnu-gcc 13.3.0 · GNU ld 2.42 · Verilator 5.020 · GNU Make 4.3 · Python 3.12.3。
>
> **与其他文档的关系**：[`README.md`](README.md) 是 AM 的概览；[`modules/`](modules/README.md) 按 TRM/IOE/CTE/VME/MPE 讲模块。本文只做一件事：**把下面两条命令从敲下回车到打印 PASS 的全过程拆到「每一个进程、每一个文件、每一条指令、每一个时钟沿」**，并给出面试时必须能回答的问题清单（§14）。
>
> ```bash
> make -C am-kernels/tests/cpu-tests ARCH=minirv-npc   ALL=dummy run   # 命令 A：跑在自己写的 RTL 上
> make -C am-kernels/tests/cpu-tests ARCH=riscv32-nemu ALL=dummy run   # 命令 B：跑在 NEMU 模拟器上
> ```

---

## 目录

1. [先给答案：30 秒版与 2 分钟版](#1-先给答案30-秒版与-2-分钟版)
2. [全景架构与五条约定](#2-全景架构与五条约定)
3. [进程调用链与退出码](#3-进程调用链与退出码)
4. [命令 A：minirv-npc 逐步拆解](#4-命令-aminirv-npc-逐步拆解)
5. [命令 B：riscv32-nemu 逐步拆解](#5-命令-briscv32-nemu-逐步拆解)
6. [内存布局](#6-内存布局)
7. [并排对比：同一份 dummy.c 在两个平台上](#7-并排对比同一份-dummyc-在两个平台上)
8. [失败路径：出错时会看到什么](#8-失败路径出错时会看到什么)
9. [设计取舍：为什么这样设计](#9-设计取舍为什么这样设计)
10. [验证过程中发现的问题与坑](#10-验证过程中发现的问题与坑)
11. [调试手册](#11-调试手册)
12. [如何自己复现本文的每个数字](#12-如何自己复现本文的每个数字)
13. [源码索引](#13-源码索引)
14. [面试必答问题清单](#14-面试必答问题清单)

---

## 1. 先给答案：30 秒版与 2 分钟版

### 30 秒版（电梯演讲）

> AM 是一层很薄的裸机运行时：它用 `am.h` 定义了一组与平台无关的 API（TRM/IOE/CTE/VME/MPE），每个 `ARCH` 用自己的 `start.S`、`trm.c` 和编译参数去实现它们，最后产出一个**从 0x80000000 开始的平坦内存镜像**。NEMU 和 NPC 都不知道 AM 的存在，它们只是「复位后从 0x80000000 取指，遇到 `ebreak` 就停下并检查 `a0`」的机器。判定结果被转换成**进程退出码**，层层传回 cpu-tests 的 Makefile，变成 PASS / FAIL。

### 2 分钟版

1. **cpu-tests/Makefile** 给 `dummy` 生成一个三行的临时 Makefile（`NAME`、`SRCS`、`include $(AM_HOME)/Makefile`），然后在 `if` 里执行 `make -f Makefile.dummy ARCH=… run`，根据退出码记 PASS/FAIL。
2. **AM 的 Makefile** 把 `ARCH` 拆成 `ISA` 和 `PLATFORM`，`-include scripts/$(ARCH).mk` 选出编译器、`-march`、源文件列表和 `run` 规则；编译 `dummy.c`，递归编出 `am-$(ARCH).a` 和 `klib-$(ARCH).a`，用 `linker.ld` 把 `_start` 链到 0x80000000，再 `objcopy -O binary` 成 `.bin`。
3. **分叉点**是 `scripts/platform/*.mk` 里的 `run` 目标：
   - **NEMU**：`make -C $NEMU_HOME run IMG=….bin ARGS="-l log -b"`。NEMU 把 `.bin` `fread` 进 128 MiB 的 `pmem` 数组，从 0x80000000 开始取指—译码—执行；`ebreak` 被译成 `NEMUTRAP(pc, a0)`，`a0==0` 打印 HIT GOOD TRAP，`main` 返回 0。
   - **NPC**：`run_am.py` 检查 ELF、用 `nm` 找 `halt` 地址、把 `.bin` 转成每行一个字的 `.hex`，再调 `make -C npc sim`；Verilator 把 RTL 编成 C++ 模型，ROM 和 RAM 各自 `$readmemh` 同一个 `.hex`，PC 复位到 `+base`；单周期 CPU 每个上升沿执行一条指令；`ebreak` 通过 DPI-C 调用 `sim_exit()` 记下 PC 和 `a0`，C++ 测试平台判定 `pc==halt && a0==0` 才算 PASS 并 `return 0`。
4. **为什么 NPC 只有 8 条指令也能跑 C**：`minirv-gcc` 在 gcc 和汇编器之间插了一层，用同名汇编宏把 `jal`、`beq`、`sub`、`and`、`sll`… 全部改写成只用 `add addi lui lw lbu sw sb jalr` 的序列，逻辑和移位运算靠一张 288 KiB 的查找表。代价是代码膨胀和周期数暴涨（`prime`：NEMU 5,169 条，NPC 1,323,745 拍）。

---

## 2. 全景架构与五条约定

![全景：AM、构建产物、NEMU、NPC 与五条约定](images/dd-1-overview.svg)

### 2.1 四方各自的职责

| 角色 | 位置 | 它知道什么 | 它**不**知道什么 |
| --- | --- | --- | --- |
| 程序 | `am-kernels/tests/cpu-tests/tests/dummy.c` | `main` 的返回值就是测试结果 | 自己跑在哪个平台上 |
| klib | `abstract-machine/klib/` | 怎样用 AM API 实现 libc 函数 | 平台、ISA |
| AM | `abstract-machine/am/`、`scripts/` | 当前 `ARCH` 的入口、结束方式、内存大小 | 平台内部是 C 还是 RTL |
| 平台 | `nemu/`、`npc/` | 从哪里取第一条指令、`ebreak` 意味着结束、`a0` 是返回码 | AM、klib、测试的存在 |

### 2.2 五条约定（AM 与平台之间唯一的接口）

AM 程序**从不调用**平台的任何函数；双方只靠约定配合。这是整个架构最核心的一点。

| # | 约定 | 软件侧怎么保证 | NEMU 怎么配合 | NPC 怎么配合 |
| --- | --- | --- | --- | --- |
| ① | 入口 / 复位 PC = 0x80000000 | `linker.ld`：`. = _pmem_start + _entry_offset`，`.text` 第一项是 `*(entry)`，`start.S` 把 `_start` 放进 `entry` 段 | `RESET_VECTOR = CONFIG_MBASE + CONFIG_PC_RESET_OFFSET` | `+base=80000000` → `base_addr` → `pc_file.reset_pc`；`run_am.py` 校验 `e_entry` |
| ② | 镜像格式 = 平坦字节 | `objcopy -S --set-section-flags .bss=alloc,contents -O binary` | `fread` 到 `guest_to_host(RESET_VECTOR)` | `.bin` → `.hex`（每行一个小端字）→ `$readmemh` |
| ③ | 程序结束 = `a0=code; ebreak` | `halt()`；`_trm_init` 里 `halt(main(mainargs))` | `INSTPAT ebreak → NEMUTRAP(s->pc, R(10))` | `inst==0x00100073` @posedge → DPI-C `sim_exit()` |
| ④ | 内存大小 | `PMEM_SIZE`：NEMU 128 MiB，minirv 512 KiB | `CONFIG_MSIZE=0x8000000` | `MEM_DEPTH=131072` 字 = 512 KiB |
| ⑤ | 结果 = 进程退出码 | cpu-tests 用 `if make …` 判断 | `return is_exit_status_bad()` | `main_sim.cpp` `return result` |

### 2.3 「AM 接上平台」的那一行

两条命令在构建阶段几乎完全相同，真正把 AM 和平台连接起来的只有 `scripts/platform/*.mk` 里的 `run` 规则：

```make
# scripts/platform/nemu.mk:26-27
run: image
	$(MAKE) -C $(NEMU_HOME) ISA=$(ISA) run ARGS="$(NEMUFLAGS)" IMG=$(IMAGE).bin

# scripts/platform/npc.mk:24-32（只对 ARCH=minirv-npc 生效）
run: image
	python3 $(NPC_HOME)/scripts/run_am.py --bin $(IMAGE).bin --elf $(IMAGE).elf \
		--nm $(CROSS_COMPILE)nm --module $(MODULENAME) --cycles $(CYCLES) --wave $(WAVE)
```

面试时如果被问「AM 和 NEMU/NPC 是怎么连起来的」，**先说五条约定，再指出这两条 `run` 规则**，就抓住了要点。

---

## 3. 进程调用链与退出码

![两条命令的进程调用链和退出码回传](images/dd-2-call-chain.svg)

**命令 A（minirv-npc）的进程树**：

```text
L0 make -C am-kernels/tests/cpu-tests ARCH=minirv-npc ALL=dummy run
└─ L1 /bin/sh -c 'echo … > Makefile.dummy; if make -s -f Makefile.dummy ARCH=minirv-npc run; then …'
   └─ L2 make -s -f Makefile.dummy ARCH=minirv-npc run          ← include $AM_HOME/Makefile
      ├─ minirv-gcc … tests/dummy.c                           （编译）
      ├─ make -s -C $AM_HOME/am archive                        （递归）
      ├─ make -s -C $AM_HOME/klib archive                      （递归）
      ├─ riscv64-linux-gnu-ld / objdump / objcopy              （链接、反汇编、出镜像）
      └─ L3 python3 npc/scripts/run_am.py --bin … --elf … --nm … --module … --cycles 1000000 --wave 0
         └─ L4 make -C npc sim MODULENAME=ysyx_v3_TopProc_minirv HEX=… BASE=0x80000000 HALT=0x80000020 …
            ├─ flock …/.git make -C … .git_commit MSG="sim RTL" （课程追踪）
            ├─ verilator --trace-fst --cc --exe --build -j 0 -Wall …
            └─ L5 python3 scripts/run_image.py --module … --hex … --halt 0x80000020 …
               └─ L6 obj_dir/Vysyx_v3_TopProc_minirv waveform.fst +hex=… +base=80000000 +cycles=1000000 +halt=80000020
```

**命令 B（riscv32-nemu）的进程树**：

```text
L0 make -C am-kernels/tests/cpu-tests ARCH=riscv32-nemu ALL=dummy run
└─ L1 /bin/sh -c '… if make -s -f Makefile.dummy ARCH=riscv32-nemu run; then …'
   └─ L2 make -s -f Makefile.dummy ARCH=riscv32-nemu run
      ├─ riscv64-linux-gnu-gcc …；make -C am archive；make -C klib archive；ld；objdump；objcopy
      └─ L3 make -C $NEMU_HOME ISA=riscv32 run ARGS="-l …/build/nemu-log.txt -b" IMG=…/dummy-riscv32-nemu.bin
         ├─ flock … .git_commit MSG="compile NEMU"   （$(BINARY):: compile_git）
         ├─ flock … .git_commit MSG="run NEMU"
         └─ L4 nemu/build/riscv32-nemu-interpreter -l …/nemu-log.txt -b …/dummy-riscv32-nemu.bin
```

**退出码怎样一路传回**：

| 层 | NPC 链 | NEMU 链 |
| --- | --- | --- |
| 最底层 | `main_sim.cpp` 返回 `result`（0 / 1） | `nemu-main.c` 返回 `is_exit_status_bad()`（0 / 1） |
| ↑ | `run_image.py` 返回 `returncode`（被信号 N 杀死时返回 128+N） | — |
| ↑ | `make sim` 命令失败 → make 打印 `Error 1`，自身退出 2 | `make run` 命令失败 → `native.mk:38: run Error 1`，退出 2 |
| ↑ | `run_am.py` 用 `subprocess.call` 原样返回 2 | — |
| ↑ | `platform/npc.mk:30: run` 失败 → 退出 2 | `platform/nemu.mk:27: run` 失败 → 退出 2 |
| L1 | `if` 为假 → `printf "[%14s] ***FAIL***"` 追加到 `.result` | 同左 |
| L0 | 外层 make **始终退出 0**（失败被 `if` 吃掉），最后 `cat .result; rm .result` | 同左 |

> 实测：`make -C am-kernels/tests/cpu-tests ARCH=minirv-npc ALL=prime run`（默认周期数下 TIMEOUT）外层退出码仍是 0。所以 **CI 不能只看 make 的退出码**，要解析 `.result` 的输出。

---

## 4. 命令 A：minirv-npc 逐步拆解

完整的实际输出（去掉了 `make[n]: Entering directory` 噪音）：

```text
# Building dummy-run [minirv-npc]
+ CC tests/dummy.c
# Building am-archive [minirv-npc]
# Building klib-archive [minirv-npc]
+ LD -> build/dummy-minirv-npc.elf
# Creating image [minirv-npc]
+ OBJCOPY -> build/dummy-minirv-npc.bin
[AM] entry=0x80000000 halt=0x80000020 HEX=…/cpu-tests/build/dummy-minirv-npc.hex
Running ysyx_v3_TopProc_minirv, HEX: …/dummy-minirv-npc.hex
[IMAGE] readmemh: …/dummy-minirv-npc.hex, BASE=0x80000000, CYCLES=1000000
[ROM] Loading …/dummy-minirv-npc.hex
[HALT] Patched instruction ROM at 80000020 with EBREAK
[RAM] Loading …/dummy-minirv-npc.hex
[DPI-C] ebreak detected, exiting simulation...
[STATE] cycles=19 pc=80000024 x0=00000000 x1=80000058 x2=80008ff4 x3=00000000 … x10=00000000 …
[RESULT] PASS: halt_pc=80000020 a0=00000000
Simulation completed: ysyx_v3_TopProc_minirv, waveform: ./build/ysyx_v3_TopProc_minirv/waveform.fst
test list [1 item(s)]: dummy
[         dummy] PASS
```

每一行输出都能对应到下面某一步。

### 4.1 第 0 步：环境变量

`~/.bashrc` 里导出了 `AM_HOME`、`NPC_HOME`、`NEMU_HOME`。它们分别被这样使用：

| 变量 | 谁读 | 不设会怎样 |
| --- | --- | --- |
| `AM_HOME` | `Makefile.dummy` 的 `include ${AM_HOME}/Makefile`；`minirv-common.sh` 找 `inst-replace.h` 和 `lut.bin` | include 失败；AM Makefile 第 23 行也会报 `$AM_HOME must be an AbstractMachine repo` |
| `NPC_HOME` | `platform/npc.mk`：`NPC_HOME ?= $(abspath $(AM_HOME)/../npc)` | 有默认值，可以不设 |
| `NEMU_HOME` | `platform/nemu.mk` 的 `make -C $(NEMU_HOME)`；根 `Makefile` 的追踪逻辑 `YSYX_HOME = $(NEMU_HOME)/..` | NEMU 跑不了；`npc/Makefile:142` 会补一个默认值，所以 NPC 不受影响 |

### 4.2 第 1 步：`am-kernels/tests/cpu-tests/Makefile`

```make
RESULT = .result
ifneq ($(MAKECMDGOALS),clean)
$(shell > $(RESULT))                                    # 解析阶段就清空 .result
endif
ALL = $(basename $(notdir $(shell find tests/. -name "*.c")))
all: $(addprefix Makefile., $(ALL))
	@echo "test list [$(words $(ALL)) item(s)]:" $(ALL)
Makefile.%: tests/%.c latest
	@/bin/echo -e "NAME = $*\nSRCS = $<\ninclude $${AM_HOME}/Makefile" > $@
	@if make -s -f $@ ARCH=$(ARCH) $(MAKECMDGOALS); then \
		printf "[%14s] $(COLOR_GREEN)PASS$(COLOR_NONE)\n" $* >> $(RESULT); \
	else \
		printf "[%14s] $(COLOR_RED)***FAIL***$(COLOR_NONE)\n" $* >> $(RESULT); \
	fi
	-@rm -f Makefile.$*
run: all
	@cat $(RESULT)
	@rm $(RESULT)
```

逐点解释：

- **`ALL=dummy` 为什么能只跑一个测试**：命令行变量的优先级高于 Makefile 内的普通赋值，所以第 12 行的 `find` 结果被覆盖。
- **`$*` 和 `$<`**：模式规则 `Makefile.%` 中，`$*` 是匹配到的词干 `dummy`，`$<` 是第一个先决条件 `tests/dummy.c`。
- **`$${AM_HOME}`**：`$$` 是 make 对 `$` 的转义，写进文件的是字面量 `${AM_HOME}`，由子 make 从**环境变量**展开。
- **`latest`**：没有规则、也没有同名文件的目标在 `.PHONY` 里，永远「过期」，所以 `Makefile.dummy` 每次都会重新生成、每个测试每次都会重新跑。
- **`$(MAKECMDGOALS)`**：外层敲的是 `run`，于是子 make 执行的也是 `run`。如果外层只敲 `make … ALL=dummy`（目标是默认的 `all`），`MAKECMDGOALS` 为空，子 make 走 AM Makefile 的默认目标 `image`，只编译不运行。
- **为什么用 `make` 而不是 `$(MAKE)`**：这里写死了 `make`，不会继承 `-j` 的 jobserver；但命令行变量（`ARCH`、`mainargs`、`CYCLES`…）仍然会通过环境变量 `MAKEFLAGS` 传下去。
- **失败不会中断**：子 make 失败发生在 `if` 条件里，shell 不会因此返回非 0，外层 make 继续跑下一个测试。

### 4.3 第 2 步：AM 顶层 Makefile 的解析

子 make 读入 `Makefile.dummy`，进而 include `$(AM_HOME)/Makefile`。按文件顺序发生：

1. **打印**：`$(info # Building $(NAME)-$(MAKECMDGOALS) [$(ARCH)])` → `# Building dummy-run [minirv-npc]`。
2. **检查**：`$AM_HOME/am/include/am.h` 存在；`ARCH` 必须在 `scripts/*.mk` 的文件名列表里；`SRCS` 必须已定义。
3. **拆分 ARCH**：`$(subst -, ,minirv-npc)` → `ISA=minirv`，`PLATFORM=npc`。
4. **库**：`LIBS := $(sort $(LIBS) am klib)`。右边引用了 `LIBS` 自己：用 `=`（递归展开）会变成自引用，make 报 `Recursive variable … references itself`；`:=` 立即求值，没有这个问题（源码注释 "lazy evaluation causes infinite recursions" 指的就是这个）。
5. **CFLAGS**：

   ```make
   CFLAGS += -O2 -MMD -Wall -Werror $(INCFLAGS) \
             -D__ISA__=\"$(ISA)\" -D__ISA_$(shell echo $(ISA) | tr a-z A-Z)__ \
             -D__ARCH__=$(ARCH) -D__ARCH_$(shell echo $(ARCH) | tr a-z A-Z | tr - _) \
             -D__PLATFORM__=$(PLATFORM) -D__PLATFORM_$(shell echo $(PLATFORM) | tr a-z A-Z | tr - _) \
             -DARCH_H=\"$(ARCH_H)\" \
             -fno-asynchronous-unwind-tables -fno-builtin -fno-stack-protector \
             -Wno-main -U_FORTIFY_SOURCE -fvisibility=hidden
   ```

   得到的关键宏：`__ISA_MINIRV__`、`__ARCH_MINIRV_NPC`、`__PLATFORM_NPC`、`ARCH_H="arch/riscv.h"`（`isa/riscv.mk` 覆盖了默认的 `arch/$(ARCH).h`）。`riscv/npc/trm.c` 正是用 `__ISA_MINIRV__` 把 `PMEM_SIZE` 设成 512 KiB 的。

6. **`-include scripts/$(ARCH).mk`**（第 96 行）。`minirv-npc.mk` 依次 include `isa/riscv.mk` 与 `platform/npc.mk`，然后覆盖 `CC/AS/CXX` 为 `minirv-gcc/g++`、追加 `-march=rv32e_zicsr -mabi=ilp32e`、追加 libgcc 源文件。

**一个容易被问到的细节——「# overwrite」注释为什么成立？**
`CFLAGS` 第一次出现时用的是 `+=`，此前未定义，所以它是**递归展开**变量；`isa/riscv.mk` 里 `CFLAGS += $(COMMON_CFLAGS) -static` 追加的是未展开的 `$(COMMON_CFLAGS)` 文本。之后 `minirv-npc.mk` 再 `COMMON_CFLAGS += -march=rv32e_zicsr -mabi=ilp32e`，等到真正执行编译命令时才展开，于是命令行里同时出现 `-march=rv64g … -march=rv32e_zicsr`，**gcc 取最后一个 `-march`**。链接参数同理：`-melf64lriscv … -melf32lriscv`，ld 取最后一个。

实际的编译命令（`make -n` 打印，路径缩写）：

```text
minirv-gcc -std=gnu11 -O2 -MMD -Wall -Werror -I…/cpu-tests/include -I$AM_HOME/am/include/ -I$AM_HOME/klib/include/
  -D__ISA__=\"minirv\" -D__ISA_MINIRV__ -D__ARCH__=minirv-npc -D__ARCH_MINIRV_NPC -D__PLATFORM__=npc -D__PLATFORM_NPC
  -DARCH_H=\"arch/riscv.h\" -fno-asynchronous-unwind-tables -fno-builtin -fno-stack-protector -Wno-main
  -U_FORTIFY_SOURCE -fvisibility=hidden -fno-pic -march=rv64g -mcmodel=medany -mstrict-align
  -march=rv32e_zicsr -mabi=ilp32e -static -fdata-sections -ffunction-sections -DMAINARGS=\"\"
  -ffreestanding -D_LIBC_LIMITS_H_ -c -o …/build/minirv-npc/tests/dummy.o …/tests/dummy.c
```

各选项的作用（面试常问）：

| 选项 | 作用 |
| --- | --- |
| `-fno-builtin` | 不把 `memset`、`printf` 等当成编译器内建函数，调用一定落到 klib 的实现上 |
| `-ffreestanding` | 声明没有宿主 libc；`main` 不再特殊 |
| `-D_LIBC_LIMITS_H_` | 让 gcc 自带的 `limits.h` 不去 include 宿主的 glibc `limits.h`（宿主没有 32 位 RISC-V libc） |
| `-fno-stack-protector` | 不插栈金丝雀（需要 libc 的 `__stack_chk_fail`） |
| `-fno-asynchronous-unwind-tables` | 不生成 `.eh_frame`，镜像更小 |
| `-fno-pic` / `-static` | 位置相关代码、静态链接；没有动态加载器 |
| `-mcmodel=medany` | 符号可以在任意地址的 ±2 GiB 内，用 PC 相对寻址（`auipc`）；minirv 用宏把 `la` 改成绝对寻址 |
| `-mstrict-align` | 不生成非对齐访存；NPC 遇到非对齐的字访问会 `$fatal` |
| `-ffunction-sections -fdata-sections` | 每个函数、每个变量单独一个段，配合 `--gc-sections` 删掉没用到的 |
| `-fvisibility=hidden` | 符号默认不导出（静态链接下影响很小） |
| `-MMD` | 生成 `.d` 依赖文件，供 make 判断头文件变化（minirv 下有坑，见 §10.1） |
| `-DMAINARGS=\"$(mainargs)\"` | 把命令行 `mainargs=…` 固化进镜像，作为 `main` 的参数 |

**`image` 目标的先决条件顺序**：`platform/npc.mk`（第 96 行被 include）先定义了 `image: $(IMAGE).elf`，AM Makefile 第 146 行再定义 `image: image-dep`。make 合并后的先决条件顺序是 `.elf` 在前、`image-dep` 在后，所以输出里 `+ LD` 出现在 `# Creating image` **之前**。

### 4.4 第 3 步：minirv-gcc 编译

![minirv-gcc 的五步流水](images/dd-3-minirv-gcc.svg)

`CC` 被换成了 `tools/minirv/minirv-gcc`，它只有一行：`exec bash "$(dirname "$0")/minirv-common.sh" gcc "$@"`。`minirv-common.sh` 的工作（`bash -x` 实测）：

```bash
src=${*: -1}          # 最后一个参数：源文件
dst=${*: -2:1}        # 倒数第二个：-o 之后的目标文件
cc=$1                 # gcc 或 g++
flags=${*: 2:$#-4}    # 第 2 个起共 $#-4 个：所有编译选项 + 末尾的 -c
```

1. **C → 汇编**：`riscv64-linux-gnu-gcc $flags -S -o X.S X.c`（`.S` 源文件直接 `cp`）。`flags` 里还带着 `-c`，但 gcc 遇到 `-S` 会在生成汇编后停下。
2. **sed 展开符号访存**：把 `lw a0, sym` 改成 `la a0, sym; lw a0, 0(a0);`，`sw a1, sym, t0` 改成 `la t0, sym; sw a1, 0(t0);`。原因：`lw/sw` 是真指令，不能被同名宏接管；而 GAS 对「`lw rd, symbol`」这种伪指令形式的内建展开会用 `auipc`，minirv 没有 `auipc`。先拆出 `la`，再由宏把 `la` 变成 `lui + addi`。
3. **注入宏**：在汇编文件第一行插入 `#include ".../inst-replace.h"`；在 `flock` 保护下，如果 `lut.bin` 不存在就编译运行 `gen-lut.c` 生成它（294,912 B）。`flock` 是为了 `make -j` 时不重复生成、不读到写了一半的文件。
4. **汇编 → 目标文件**：`riscv64-linux-gnu-gcc -I<源目录> $flags -D_LUT_BIN_PATH=\"…/lut.bin\" -Wno-trigraphs -c -o X.o X.S`。大写 `.S` 会先过 C 预处理器（展开 `#include` 和 `#define`），再由 GAS 展开 `.macro`；`.incbin _LUT_BIN_PATH` 把查找表原样嵌进 `.rodata`。
5. **打标记**：`echo -ne '\x80' | dd of=X.o bs=1 seek=39 count=1 conv=notrunc`。ELF32 头里 `e_flags` 位于偏移 36–39（小端），第 39 字节是最高字节。`readelf -h` 实测最终 ELF 的 `Flags: 0x80000008, RVE, soft-float ABI`：`0x8` 是标准的 `EF_RISCV_RVE`，`0x80000000` 是非标准的「这是 minirv 程序」标记。

**`inst-replace.h` 的改写策略**（详见图中表格）：

- **地址与跳转**：`la` = `lui %hi(sym)` + `addi %lo(sym)`；`jal/call/j/tail` 一律变成 `la` + `jalr`。
- **减法**：`a − b = a + ~b + 1`；`not` 逐字节查 `xor8` 表。
- **按位运算**：把两个操作数存到 `sp` 下方，逐字节拼成 16 位索引，查 256×256 的 `and8/or8/xor8` 表，再拼回 32 位。
- **移位**：按移位量选 `sll8/srl8/sra8` 表（每张 32×256 个字），4 个字节分别查表再相加。
- **比较与分支**：用 `msb`（`sw` 后 `lbu` 最高字节）取符号位，组成 3 位索引查真值表得到 `tp∈{0,1}`；把「目标地址」和「不跳地址」写进栈上两个槽，用 `tp×4` 选出一个，`jalr` 过去。
- **乘除法**：`rv32e` 不含 M 扩展，gcc 自己会生成 `__mulsi3`/`__divsi3` 调用，由 `am/src/riscv/npc/libgcc/` 实现。

**宏的约束**：编译器不能使用 `tp`、`gp`（被当作临时寄存器）；`sp` 下方的 −4..−28 字节被当作暂存区。实测 `matrix-mul` 结束时 `[STATE]` 里 `x3(gp)` 和 `x4(tp)` 都是非 0 值，正是宏留下的痕迹。

**dummy 里的实际展开**（`build/dummy-minirv-npc.txt`）：

```text
8000000c <jal_1>:                       # start.S 的 jal _trm_init（jal_1 是宏插入的调试标签）
8000000c:  800000b7   lui  ra,0x80000
80000010:  03008093   addi ra,ra,48 # 80000030 <_trm_init>
80000014:  000080e7   jalr ra

80000020 <halt>:
80000020:  00100073   ebreak
80000024:  80000237   lui  tp,0x80000    # while (1); → j . → la tp + jr tp
80000028:  02420213   addi tp,tp,36
8000002c:  00020067   jr   tp
```

### 4.5 第 4 步：递归构建 am 与 klib

`LINKAGE` 依赖伪目标 `am` 和 `klib`，规则是 `@$(MAKE) -s -C $(AM_HOME)/$* archive`。

- `am/Makefile`：`NAME := am`，`SRCS = $(addprefix src/, $(AM_SRCS))`，再 include 同一个 AM Makefile，`archive` 目标用 `ar rcs` 打包。`ARCH` 经 `MAKEFLAGS` 传进来，所以 `AM_SRCS` 也来自同一个 `minirv-npc.mk`。
- `am-minirv-npc.a` 的成员（`ar t` 实测）：`start.o trm.o ioe.o timer.o input.o cte.o trap.o vme.o mpe.o div.o muldi3.o multi3.o ashldi3.o unused.o`。
- `klib/Makefile`：`SRCS = $(shell find src/ -name "*.c")`。dummy 没有引用任何 klib 函数，所以链接时一个成员都不会被拉进来。
- 两个库都已是最新时，屏幕上只有 `# Building am-archive [minirv-npc]` 而没有 `+ CC`。

### 4.6 第 5 步：链接

```text
riscv64-linux-gnu-ld -z noexecstack -melf64lriscv -T $AM_HOME/scripts/linker.ld
  --defsym=_pmem_start=0x80000000 --defsym=_entry_offset=0x0 --gc-sections -e _start -melf32lriscv
  -o …/build/dummy-minirv-npc.elf
  --start-group …/build/minirv-npc/tests/dummy.o $AM_HOME/am/build/am-minirv-npc.a $AM_HOME/klib/build/klib-minirv-npc.a --end-group
```

| 选项 | 作用 |
| --- | --- |
| `-T linker.ld` | 用 AM 自己的链接脚本，而不是 ld 默认的 Linux 用户态布局 |
| `--defsym=_pmem_start=0x80000000` | 链接脚本和 C 代码（`extern char _pmem_start`）都依赖这个符号；它在 `nm` 里显示为 `A`（绝对符号） |
| `--gc-sections` | 从入口出发做可达性分析，删掉没被引用的段（因此 NEMU 的 dummy 里连 `halt` 函数都没了，见 §5.3） |
| `-e _start` | 设置 ELF 头的 `e_entry`。平台并不读它，但 `run_am.py` 会检查它 |
| `--start-group … --end-group` | 反复扫描这组库直到没有新的未定义符号，解决 am 与 klib 互相依赖（例如 klib 的 `printf` 要 AM 的 `putch`，AM 可能要 klib 的 `memset`） |

`linker.ld`：

```ld
ENTRY(_start)
PHDRS { text PT_LOAD; data PT_LOAD; }
SECTIONS {
  . = _pmem_start + _entry_offset;
  .text : { *(entry) *(.text*) } : text      /* _start 一定在最前 */
  etext = .; _etext = .;
  .rodata : { *(.rodata*) }
  .data : { *(.data) } : data                /* 注意：只有 .data，不含 .data.* */
  edata = .; _data = .;
  .bss : { _bss_start = .; *(.bss*) *(.sbss*) *(.scommon) }
  _stack_top = ALIGN(0x1000);
  . = _stack_top + 0x8000;                    /* 32 KiB 栈 */
  _stack_pointer = .;
  end = .; _end = .;
  _heap_start = ALIGN(0x1000);
}
```

dummy-minirv-npc.elf 的实际结果（`readelf -S` 与 `nm -n`）：

```text
[1] .text              80000000  size 0x58
[2] .srodata.mainargs  80000058  size 0x1      ← 孤儿段，见 §6

80000000 T _start        8000000c t jal_1        80000018 T main
80000020 T halt          80000030 T _trm_init    80000058 r mainargs
80001000 R _stack_top    80009000 R _stack_pointer = _heap_start = end
```

### 4.7 第 6 步：`.txt` 与 `.bin`

```make
image: $(IMAGE).elf
	@$(OBJDUMP) -d $(IMAGE).elf > $(IMAGE).txt
	@echo + OBJCOPY "->" $(IMAGE_REL).bin
	@$(OBJCOPY) -S --set-section-flags .bss=alloc,contents -O binary $(IMAGE).elf $(IMAGE).bin
```

- `-O binary` 输出「从最低的可加载段地址开始、到最高地址结束」的平坦字节，第 0 字节对应 0x80000000。dummy-minirv-npc.bin 是 **89 B**（0x58 的 `.text` + 1 B 的空字符串 `mainargs`）。
- `-S` 去掉符号和调试信息（`.bin` 本来也不含它们）。
- `--set-section-flags .bss=alloc,contents` 是**唯一让 .bss 变成 0 的机制**：`start.S` 没有清零循环。实验：`int arr[64];`（`.bss` 0x100 B）的镜像有这个选项时是 0x14c B，去掉后只有 0x49 B。

### 4.8 第 7 步：`npc/scripts/run_am.py`

```text
[AM] entry=0x80000000 halt=0x80000020 HEX=…/dummy-minirv-npc.hex
```

`prepare_image()` 依次做：

1. **校验 ELF 头**：前 7 字节必须是 `7f 45 4c 46 01 01 01`（ELF、32 位、小端、版本 1），`e_machine`（偏移 18）必须是 243（`EM_RISCV`），`e_entry`（偏移 24）必须是 0x80000000。
2. **校验大小**：`.bin` 非空且不超过 512 KiB（v3 的存储容量）。
3. **找 halt**：`riscv64-linux-gnu-nm --defined-only`，筛出类型为 `t`/`T`、名字恰好是 `halt` 的符号，要求唯一、4 字节对齐、落在镜像范围内。这就是 `riscv/npc/trm.c` 给 `halt` 加 `__attribute__((noinline))` 的原因：一旦被内联，就没有 `halt` 符号了。
4. **生成 .hex**：先把 `.bin` 补 0 到 4 的倍数（89 → 92 B），再按小端每 4 字节解成一个 32 位字，每行写 8 个十六进制数字，共 23 行。没有 `@地址` 行，所以 `$readmemh` 会从数组下标 0 开始装。
5. **调用 NPC**：`subprocess.call(["make", "-C", NPC, "sim", "MODULENAME=ysyx_v3_TopProc_minirv", "HEX=…", "BASE=0x80000000", "HALT=0x80000020", "CYCLES=1000000", "WAVE=0"])`，返回值原样作为自己的退出码。

### 4.9 第 8 步：`make -C npc sim`

```make
sim: export GIT_COMMITTER_NAME = $(TRACER)
sim: export GIT_COMMITTER_EMAIL = tracer@ysyx.org
sim: check_modulename check_hex
	$(call git_commit, "sim RTL") # DO NOT REMOVE THIS LINE!!!
	@mkdir -p $(SIM_BUILD_DIR)
	$(VERILATOR_SIM) $(VERILATOR_FLAGS_SIM) $(MAIN_MODULE) $(VSRCS_SIM)
	@echo "Running $(MODULENAME), HEX:" …
	@python3 scripts/run_image.py --module … --hex … --wave "$(SIM_WAVE_FILE)" --binary "$(SIM_OBJ_DIR)/V$(MODULENAME)" \
		--base … --cycles … --halt …
	@echo "Simulation completed: …"
	@if [ "$(WAVE)" = "1" ]; then gtkwave $(SIM_WAVE_FILE); fi
```

1. **`check_modulename` / `check_hex`**：`MODULENAME` 必须在 `SIM_SRCDIR_<名字>` 表里登记过（v1/v2/v3 各自一个目录，避免同名模块混进同一次编译）；`HEX` 必须是可读文件。
2. **课程追踪提交**：`git_commit` 宏在根 `Makefile` 里定义：用 `flock` 锁住 `.git`，备份 index，`git checkout --detach` + `git reset --soft tracer-ysyx` 切到追踪分支，`git add -A` 后以 `tracer-ysyx` 身份提交，再切回工作分支并恢复 index。工作区文件不动。`git log tracer-ysyx` 能看到每次运行留下的 `> sim RTL` 提交。
3. **Verilator**：

   ```text
   verilator --trace-fst --cc --exe --build -j 0 -Wall --top-module ysyx_v3_TopProc_minirv --Wno-DECLFILENAME
     --CFLAGS -DMODULE_NAME="\"Vysyx_v3_TopProc_minirv\"" --CFLAGS -DHEADER_NAME_MODULE="\"Vysyx_v3_TopProc_minirv.h\""
     --CFLAGS -DMODULE_YSYX_V3_TOPPROC_MINIRV --Mdir build/ysyx_v3_TopProc_minirv/obj_dir
     csrc/main_sim.cpp <v3_proc_minirv 下所有 .v/.sv>
   ```

   - `--cc`：把 RTL 翻译成 C++ 类 `Vysyx_v3_TopProc_minirv`；`--exe` + `main_sim.cpp`：生成可执行文件；`--build -j 0`：直接调用 make 编译；`--trace-fst`：支持 FST 波形；`-Wall`：所有 lint 警告都当错误处理。
   - `-DMODULE_YSYX_V3_TOPPROC_MINIRV` 让同一个 `main_sim.cpp` 只编译 v3 的那段测试平台代码。
   - 依赖没变时 Verilator 不会重新生成 C++，只进 `obj_dir` 跑一次 make（输出里的 `make[3]: Entering directory '…/obj_dir'`）。
4. **`run_image.py`**：不是 Logisim 格式（第一行不是 `v3.0 hex words addressed`），所以 `BASE` 用传入的 0x80000000；校验 `HALT` 在 ROM 范围内且 4 字节对齐；打印 `[IMAGE] readmemh: …`；然后执行：

   ```text
   obj_dir/Vysyx_v3_TopProc_minirv ./build/ysyx_v3_TopProc_minirv/waveform.fst \
       +hex=…/dummy-minirv-npc.hex +base=80000000 +cycles=1000000 +halt=80000020
   ```

   注意 `+base` 和 `+halt` 不带 `0x`：RTL 用 `$value$plusargs("base=%h", …)` 读，C++ 用 `strtoull(…, 16)` 读。

### 4.10 第 9 步：仿真内部

![NPC：C++ 测试平台、v3 数据通路、ebreak 那一拍](images/dd-4-npc-sim.svg)

#### 4.10.1 测试平台 `npc/csrc/main_sim.cpp`

```cpp
// 1. 解析 plusargs
+halt=80000020 → expected_halt = 0x80000020, check_halt = true
+cycles=1000000 → max_cycles = 1000000             // 不给则默认 1000
// 2. sim_init
contextp = new VerilatedContext;
contextp->commandArgs(argc, argv);                  // 让 RTL 的 $value$plusargs 读得到 +hex/+base/+halt
top = new Vysyx_v3_TopProc_minirv{contextp};
contextp->traceEverOn(true); top->trace(tfp, 99); tfp->open(argv[1]);
// 3. 复位：rstn 1 → 0 → 1，每步 eval + dump，不给时钟
// 4. 主循环
for (; cycles < max_cycles && !contextp->gotFinish(); ++cycles) {
    top->clk = 0; step_and_dump_wave();             // eval; time++; dump
    top->clk = 1; step_and_dump_wave();             // 上升沿：执行一条指令
}
// 5. 打印 [STATE]，按 check_halt 判 TIMEOUT / FAIL / PASS，return result
```

**initial 块什么时候执行？** Verilator 5 生成的 `eval_step()` 在第一次被调用时（`__Vm_didInit` 为假）依次执行 `_eval_static`、`_eval_initial`、`_eval_settle`。所以 `$readmemh` 和打 ebreak 补丁发生在**复位序列的第一次 `eval()`**，而不是 `new` 的时候。

#### 4.10.2 存储初始化（`initial` 块）

`ysyx_inst_mem.sv`（ROM）：

1. `$value$plusargs("hex=%s", image_path)`，打不开就 `$fatal`。
2. 把 131072 个字**全部填成 NOP（0x00000013）**，打印 `[ROM] Loading …`，`$readmemh(image_path, mem)` 从下标 0 装入 23 个字。
3. 如果有 `+halt`：下标 = `(halt − base) >> 2` = 8，把 `mem[8]` 改成 `0x00100073`，打印 `[HALT] Patched …`。

`ysyx_data_mem.sv`（RAM）：全部填 0，打印 `[RAM] Loading …`，再 `$readmemh` 同一个文件。

**为什么 ROM 和 RAM 都装一份完整镜像？** 单周期 CPU 在同一拍里既要取指又可能要访存，需要两个独立端口。最简单的做法是两块存储（哈佛结构）各存一份：代码在 ROM 里被取指，`.rodata`/`.data`/`.bss` 在 RAM 里被读写。代价：容量翻倍、对代码区的 store 不会影响取指（不支持自修改代码）。

#### 4.10.3 一条指令在数据通路上走一遍

`ysyx_v3_TopProc_minirv.sv` 是纯组合的单周期通路，所有状态（PC、寄存器堆、RAM）在上升沿更新：

```text
pc_out ──► inst_mem（组合读）──► decoder ──► rs1/rs2 ──► regfile（组合读）
                                     │                        │
                                     └─ imm ─┐                ▼
                                             └────► ALU: rs1 + (is_add ? rs2 : imm)  （只有加法）
                                                     │
                       alu_out = 访存地址 ◄──────────┤
                       data_mem（组合读，posedge 字节写）│
                                                     ▼
              prf_wdata = is_load ? load_data : is_bru ? pc+4 : alu_out   ──► regfile（posedge 写）
              next_pc   = is_bru ? {alu_out[31:1], 1'b0} : pc+4           ──► pc_file（posedge）
```

8 条指令如何共用这一条加法器：

| 指令 | ALU 计算 | 写回 | 访存 | 下一 PC |
| --- | --- | --- | --- | --- |
| `add` | rs1 + rs2 | alu_out | — | pc+4 |
| `addi` | rs1 + imm_i | alu_out | — | pc+4 |
| `lui` | x0 + imm_u（译码器把 rs1 强制成 0） | alu_out | — | pc+4 |
| `lw` / `lbu` | rs1 + imm_i（地址） | load_data | 读 | pc+4 |
| `sw` / `sb` | rs1 + imm_s（地址） | 不写 | 写（`wstrb` 字节使能） | pc+4 |
| `jalr` | rs1 + imm_i（目标） | pc+4 | — | alu_out & ~1 |
| `ebreak` | — | 不写 | — | pc+4（随后仿真结束） |

其余任何编码都让 `valid=0`，下一个上升沿 `$fatal(1, "Unsupported instruction …")`。寄存器堆是 32 个（RTL 不区分 rv32e），`x0` 读出恒为 0、写入被忽略。

#### 4.10.4 ebreak 那一拍：为什么 `halt_pc=80000020` 而 `[STATE] pc=80000024`

```systemverilog
always @(posedge clk) if (rstn) begin
    if (!valid) $fatal(1, "Unsupported instruction %08x at PC=%08x", inst, pc_out);
    if (inst == 32'h00100073) begin
        $display("[DPI-C] ebreak detected, exiting simulation...");
        sim_exit();                      // import "DPI-C" function void sim_exit();
    end
end
```

```cpp
void sim_exit() {                        // 在 eval() 内部被调用
    exit_pc = top->debug_pc;
    exit_a0 = top->debug_regs[10];
    contextp->gotFinish(true);           // 只置标志，eval 会正常跑完
}
```

查看 Verilator 生成的 `_eval_nba()`，第 19 拍上升沿的实际顺序是：

1. `_nba_sequent__TOP__0`：只对 `posedge clk` 敏感的块（断言、ebreak 检测、RAM 写）。此时调用 `sim_exit()`，`top->debug_pc` 端口仍是上一次组合求值的结果 **0x80000020**，`debug_regs[10]` 是 0。
2. `_nba_sequent__TOP__1`：`posedge clk or negedge rstn` 的块（PC、寄存器堆），`pc_out ← pc+4 = 0x80000024`。
3. `_nba_comb`：重新计算组合逻辑，`debug_pc` 端口这时才变成 0x80000024。
4. 回到 `main`：`++cycles` 得 19，`gotFinish()` 为真，退出循环。`[STATE]` 读到的是第 3 步之后的值。

> **面试加分点**：这个设计**依赖 Verilator 的调度顺序**（DPI 调用发生在端口刷新之前）。更稳健的写法是把要的值作为参数传出去：`import "DPI-C" function void sim_exit(input int pc, input int a0);` 然后 `sim_exit(pc_out, rf[10])`。

#### 4.10.5 判定

```cpp
if (!contextp->gotFinish())                        → "[RESULT] TIMEOUT …", result = 1
else if (exit_pc != expected_halt || exit_a0 != 0) → "[RESULT] FAIL …",    result = 1
else                                               → "[RESULT] PASS …",    result = 0
```

这就是 NPC 版的 HIT GOOD / BAD TRAP。它比 NEMU 多检查了 PC：确认 `ebreak` 来自 `halt()`，而不是程序跑飞后碰巧执行到的某个 `0x00100073`。

### 4.11 第 10 步：结果回传

`result=0` → `run_image.py` 返回 0 → `make sim` 成功 → `run_am.py` 返回 0 → `make -f Makefile.dummy run` 成功 → `if` 为真 → `.result` 追加 `[         dummy] PASS` → 外层 `run` 目标打印 `test list [1 item(s)]: dummy` 和 `.result`。

### 4.12 dummy 在 NPC 上的 19 拍

| 拍 | PC | 指令 | 来源 |
| --- | --- | --- | --- |
| 1 | 80000000 | `li s0,0` | `start.S: mv s0, zero`（帧指针清零，便于回溯终止） |
| 2–3 | 80000004 | `lui sp,0x80009` / `mv sp,sp` | `start.S: la sp, _stack_pointer` → 0x80009000 |
| 4–6 | 8000000c | `lui ra` / `addi ra,ra,48` / `jalr ra` | `start.S: jal _trm_init`（宏展开） |
| 7 | 80000030 | `addi sp,sp,-12` | `_trm_init` 开辟栈帧 → sp = 0x80008ff4 |
| 8–9 | 80000034 | `lui a0` / `addi a0,a0,88` | `a0 = &mainargs` = 0x80000058 |
| 10 | 8000003c | `sw ra,8(sp)` | 保存返回地址 |
| 11–13 | 80000040 | `lui ra` / `addi ra,ra,24` / `jalr ra` | `call main` |
| 14–15 | 80000018 | `li a0,0` / `ret` | `dummy.c: return 0` |
| 16–18 | 8000004c | `lui ra` / `addi ra,ra,32` / `jalr ra` | `call halt`，ra = 0x80000058 |
| 19 | 80000020 | `ebreak` | `halt()`：a0 = 0 → `sim_exit()` |

最终 `[STATE]` 里 `x1=80000058`（第 18 拍 `jalr` 写的返回地址）、`x2=80008ff4`（第 7 拍的栈指针）、`x10=0`，与上表一致。单周期，所以 **CPI = 1，19 拍 = 19 条指令**。

---

## 5. 命令 B：riscv32-nemu 逐步拆解

完整实际输出（去掉目录噪音和 ANSI 颜色）：

```text
# Building dummy-run [riscv32-nemu]
+ CC tests/dummy.c
# Building am-archive [riscv32-nemu]
+ CC src/platform/nemu/trm.c
+ AR -> build/am-riscv32-nemu.a
# Building klib-archive [riscv32-nemu]
+ LD -> build/dummy-riscv32-nemu.elf
# Creating image [riscv32-nemu]
+ OBJCOPY -> build/dummy-riscv32-nemu.bin
[src/utils/log.c:30 init_log] Log is written to …/cpu-tests/build/nemu-log.txt
[src/memory/paddr.c:50 init_mem] physical memory area [0x80000000, 0x87ffffff]
[src/monitor/monitor.c:61 load_img] The image is …/dummy-riscv32-nemu.bin, size = 57
[src/monitor/monitor.c:28 welcome] Trace: ON
[src/monitor/monitor.c:32 welcome] Build time: 18:52:37, Dec  6 2026
Welcome to riscv32-NEMU!
For help, type "help"
[src/cpu/cpu-exec.c:136 cpu_exec] nemu: HIT GOOD TRAP at pc = 0x80000030
[src/cpu/cpu-exec.c:104 statistic] host time spent = 5,691 us
[src/cpu/cpu-exec.c:105 statistic] total guest instructions = 13
[src/cpu/cpu-exec.c:106 statistic] simulation frequency = 2,284 inst/s
test list [1 item(s)]: dummy
[         dummy] PASS
```

### 5.1 与命令 A 相同的部分

第 1 步（cpu-tests/Makefile）和第 2 步（AM Makefile 解析）完全相同，只是 `-include scripts/riscv32-nemu.mk`：

```make
include $(AM_HOME)/scripts/isa/riscv.mk
include $(AM_HOME)/scripts/platform/nemu.mk
CFLAGS  += -DISA_H=\"riscv/riscv.h\"
COMMON_CFLAGS += -march=rv32im_zicsr -mabi=ilp32   # overwrite
LDFLAGS       += -melf32lriscv                     # overwrite
AM_SRCS += riscv/nemu/start.S riscv/nemu/cte.c riscv/nemu/trap.S riscv/nemu/vme.c
```

### 5.2 编译差异

| | minirv-npc | riscv32-nemu |
| --- | --- | --- |
| `CC` | `tools/minirv/minirv-gcc`（包装） | `riscv64-linux-gnu-gcc`（原生） |
| `-march` / `-mabi` | `rv32e_zicsr` / `ilp32e` | `rv32im_zicsr` / `ilp32` |
| 额外宏 | `-ffreestanding -D_LIBC_LIMITS_H_` | `-DISA_H=\"riscv/riscv.h\" -I…/platform/nemu/include` |
| AM 源文件 | `riscv/npc/*` + `platform/dummy/{vme,mpe}.c` + `libgcc/*` | `platform/nemu/{trm.c, ioe/*, mpe.c}` + `riscv/nemu/*` |
| `run` | `run_am.py` | `make -C $NEMU_HOME run` |

**为什么输出里每次都会 `+ CC src/platform/nemu/trm.c`？** `platform/nemu.mk` 写了 `.PHONY: $(AM_HOME)/am/src/platform/nemu/trm.c`。`trm.o` 的 `.d` 文件里记录的正是这个绝对路径（编译规则用 `$(realpath $<)`），伪目标永远过期，所以 `trm.c` 每次都重编。目的是让 `mainargs=…` 的变化（通过 `-DMAINARGS` 进入 `trm.c`）一定生效。minirv-npc 也写了同样的 `.PHONY`，**但没有生效**，见 §10.1。

### 5.3 产物：13 条指令

```text
80000000 <_start>:
80000000:  00000413   li    s0,0
80000004:  00009117   auipc sp,0x9
80000008:  ffc10113   addi  sp,sp,-4 # 80009000 <_end>
8000000c:  00c000ef   jal   80000018 <_trm_init>

80000010 <main>:
80000010:  00000513   li    a0,0
80000014:  00008067   ret

80000018 <_trm_init>:
80000018:  ff010113   addi  sp,sp,-16
8000001c:  00000517   auipc a0,0x0
80000020:  01c50513   addi  a0,a0,28 # 80000038 <_etext>
80000024:  00112623   sw    ra,12(sp)
80000028:  fe9ff0ef   jal   80000010 <main>
8000002c:  00050513   mv    a0,a0
80000030:  00100073   ebreak                   ← halt() 被内联进 _trm_init
80000034:  0000006f   j     80000034 <_trm_init+0x1c>
```

和 NPC 版相比有三处不同：

1. **`auipc` + `addi`**：`-mcmodel=medany` 用 PC 相对寻址，`la sp, _stack_pointer` 是 `auipc sp,0x9; addi sp,sp,-4`（0x80000004 + 0x9000 − 4 = 0x80009000）。minirv 没有 `auipc`，只能用 `lui + addi` 绝对寻址。
2. **真正的 `jal`**：一条指令完成调用。
3. **`halt` 被内联**：`platform/nemu/trm.c` 的 `halt` 没有 `noinline`，和 `_trm_init` 在同一个编译单元里，`-O2` 把它内联了；独立的 `.text.halt` 段没人引用，被 `--gc-sections` 删掉，**ELF 里根本没有 `halt` 符号**。NEMU 不需要知道 halt 在哪里，所以无所谓；NPC 需要，所以 `riscv/npc/trm.c` 必须 `noinline`。

`mv a0,a0` 来自 `nemu_trap` 的内联汇编模板 `"mv a0, %0; ebreak"`：编译器已经把返回值放在 `a0`，模板里的 `mv` 仍然照写。

镜像大小：`.text` 0x38 + 1 B `mainargs` = **57 B**（日志里的 `size = 57`）。

### 5.4 `make -C $NEMU_HOME run`

```text
make -C …/nemu ISA=riscv32 run ARGS="-l …/cpu-tests/build/nemu-log.txt -b" IMG=…/dummy-riscv32-nemu.bin
```

- **`ISA=riscv32` 其实没被使用**：NEMU 的 Makefile 用 `GUEST_ISA ?= $(call remove_quote,$(CONFIG_ISA))`，ISA 来自 menuconfig 生成的 `include/config/auto.conf`（`.config` 里 `CONFIG_ISA="riscv32"`）。
- **`ARGS`**：`native.mk` 里是 `override ARGS ?= --log=$(BUILD_DIR)/nemu-log.txt`。命令行已经给了 `ARGS`，`?=` 不生效；`override ARGS += $(ARGS_DIFF)` 在 DiffTest 关闭时追加空串。
- **`$(BINARY):: compile_git`**：双冒号规则。每个双冒号规则独立判断，所以「提交一次追踪快照」每次都执行，而真正的链接规则 `$(BINARY):: $(OBJS) $(ARCHIVES)` 只在目标文件变化时才执行。
- **`run: run-env`** → `git_commit "run NEMU"` → 执行 `$(NEMU_EXEC)` = `nemu/build/riscv32-nemu-interpreter -l …/nemu-log.txt -b …/dummy-riscv32-nemu.bin`。

### 5.5 NEMU 初始化

![NEMU 内部：初始化、执行循环、访存路径、退出码](images/dd-5-nemu-exec.svg)

`main()`（`nemu-main.c`）→ `init_monitor(argc, argv)`（`monitor/monitor.c`）：

| 顺序 | 函数 | 做了什么 |
| --- | --- | --- |
| 1 | `parse_args` | `getopt_long(argc, argv, "-bhl:d:p:", …)`：`-l` → `log_file`；`-b` → `sdb_set_batch_mode()`；optstring 开头的 `-` 让非选项参数以返回值 1 交出来 → `img_file` |
| 2 | `init_rand` | 设置随机种子 |
| 3 | `init_log` | 打开 `-l` 指定的日志文件 |
| 4 | `init_mem` | `pmem` 是 `static uint8_t pmem[CONFIG_MSIZE]`（`CONFIG_PMEM_GARRAY`，128 MiB 宿主机全局数组）；`CONFIG_MEM_RANDOM` 时 `memset(pmem, rand(), CONFIG_MSIZE)` |
| 5 | `init_device` | `CONFIG_DEVICE` 未开启，跳过 |
| 6 | `init_isa` | 先把内置的 5 字小程序拷到 `RESET_VECTOR`，再 `restart()`：`cpu.pc = RESET_VECTOR`，`cpu.gpr[0] = 0` |
| 7 | `load_img` | `fread(guest_to_host(RESET_VECTOR), size, 1, fp)`，覆盖内置程序，返回 57 |
| 8 | `init_difftest` | 没有 `--diff` 参数，DiffTest 也未开启 |
| 9 | `init_sdb` | 编译表达式正则、初始化监视点池 |
| 10 | `init_disasm` | `CONFIG_ITRACE` 开启，初始化 LLVM 反汇编器（`riscv32-pc-linux-gnu`） |
| 11 | `welcome` | 打印 Trace、Build time、`Welcome to riscv32-NEMU!` |

`guest_to_host(paddr) = pmem + paddr − CONFIG_MBASE`：客户物理地址 0x80000000 对应宿主数组的第 0 字节。

### 5.6 执行循环

`engine_start()` → `sdb_mainloop()`：批处理模式下直接 `cmd_c(NULL)` → `cpu_exec(-1)` 然后 `return`，不进入交互循环。

```c
void cpu_exec(uint64_t n) {                 // n = (uint64_t)-1 = 2^64 − 1
  g_print_step = (n < MAX_INST_TO_PRINT);   // false：不往屏幕打印每条指令
  … nemu_state.state = NEMU_RUNNING;
  execute(n);
  … switch (nemu_state.state) { case NEMU_END: Log("HIT GOOD/BAD TRAP …"); statistic(); }
}
static void execute(uint64_t n) {
  Decode s;
  for (; n > 0; n--) {
    exec_once(&s, cpu.pc);                  // 取指、译码、执行，cpu.pc = s.dnpc
    g_nr_guest_inst++;
    trace_and_difftest(&s, cpu.pc);         // 写 itrace 日志、检查监视点
    if (nemu_state.state != NEMU_RUNNING) break;
    IFDEF(CONFIG_DEVICE, device_update());
  }
}
```

`exec_once` → `isa_exec_once`：

```c
s->isa.inst.val = inst_fetch(&s->snpc, 4);  // vaddr_ifetch → paddr_read；snpc += 4
decode_exec(s);                             // s->dnpc = s->snpc，再逐条 INSTPAT 匹配
```

**INSTPAT 机制**：

```c
INSTPAT("??????? ????? ????? 000 ????? 00100 11", addi, I, R(rd) = src1 + imm);
```

- `pattern_decode` 把模式串转成 `key`、`mask`、`shift`：`0`/`1` 位进 `mask`，`?` 位不进；末尾连续的 `?` 计入 `shift`。匹配条件是 `((inst >> shift) & mask) == key`。
- 函数标了 `always_inline`、模式串是常量，`-O2` 下整个解析在编译期折叠成常量比较。
- 命中后 `decode_operand` 按类型（I/U/S/J/R/B/N）取出 `rs1`、`rs2`、`imm`，执行动作，然后 `goto *(__instpat_end)` 跳到结尾（GCC 的「标签作为值」扩展）。
- 最后一条 `INSTPAT("??????? … ??", inv, N, INV(s->pc))` 兜底：任何没匹配上的编码都是非法指令。
- 每条指令执行完都 `R(0) = 0`，用「事后清零」代替「写之前判断 rd 是否为 0」。
- `snpc`（static next PC）= pc + 4；`dnpc`（dynamic next PC）初值等于 `snpc`，跳转指令改写它；`exec_once` 最后 `cpu.pc = s->dnpc`。

### 5.7 ebreak → HIT GOOD TRAP → 退出码

```c
INSTPAT("0000000 00001 00000 000 00000 11100 11", ebreak, N, NEMUTRAP(s->pc, R(10)));
#define NEMUTRAP(thispc, code) set_nemu_state(NEMU_END, thispc, code)
```

1. 第 13 条指令（0x80000030）匹配 `ebreak` → `set_nemu_state(NEMU_END, 0x80000030, a0=0)`。
2. `ebreak` 本身照常收尾：`cpu.pc = dnpc`，`g_nr_guest_inst++`，写日志；然后 `state != RUNNING`，`break`。
3. `cpu_exec` 打印 `nemu: HIT GOOD TRAP at pc = 0x80000030`（`halt_ret != 0` 则是 `HIT BAD TRAP`），再打印统计。
4. `main` 返回 `is_exit_status_bad()`：`(state == NEMU_END && halt_ret == 0) || state == NEMU_QUIT` 为真时返回 0。

### 5.8 itrace 日志

`CONFIG_ITRACE=y`，`ITRACE_COND="true"`，每条指令的「PC、字节、反汇编」都会交给 `log_write`。但 `log_write` 还要过 `log_enable()`：只有 `CONFIG_TRACE_START ≤ g_nr_guest_inst ≤ CONFIG_TRACE_END`（`.config` 里是 0 和 10000）时才写，而且每写一行都 `fflush`。所以 `cpu-tests/build/nemu-log.txt` 最多记录前 10,000 条指令（实测 shuixianhua 跑了 6,078 条，日志 6,088 行）：

```text
0x80000000: 00 00 04 13 addi	s0, zero, 0x0
0x80000004: 00 00 91 17 auipc	sp, 0x9
…
0x80000030: 00 10 00 73 ebreak
```

注意所有测试共用同一个 `build/nemu-log.txt`，后跑的测试会覆盖前一个的日志。

---

## 6. 内存布局

![内存布局：镜像、孤儿段、平台物理内存](images/dd-6-memory-map.svg)

要点（详见图）：

- **两个 ARCH 用同一个 `linker.ld`**，所以布局规则完全一样；差别只在代码长度和 `PMEM_SIZE`（堆的上界）。
- **栈**：`.bss` 之后按 4 KiB 对齐得到 `_stack_top`，往上 32 KiB 是 `_stack_pointer`，`start.S` 把 `sp` 设成它，栈向低地址增长。没有任何栈溢出检测：栈一旦长过 `_stack_top` 就会悄悄踩坏 `.bss`。
- **堆**：`heap = [_heap_start, &_pmem_start + PMEM_SIZE)`，在 C 代码里定义。minirv-npc 是 0x80009000–0x80080000（476 KiB）；NEMU 是 0x80009000–0x88000000。
- **孤儿段**：`-fdata-sections` 让每个变量自成一段（`.data.a`、`.srodata.mainargs`），但 `linker.ld` 只写了 `*(.data)` 和 `*(.rodata*)`，都匹配不到。ld 按段属性把它们放到相近的输出段后面，所以**能正常工作**，但 `edata` 符号会落在 `.data.a` 之前（bubble-sort-minirv-npc：`edata=0x80048c00`，`.data.a` 在 0x80048c00–0x80048c50）。AM 没有用 `edata`，因此目前无害。
- **查找表的代价**：minirv 程序只要用到一次逻辑或移位运算，就会链接进 288 KiB 的 `lut.bin`。`prime-minirv-npc.bin` 是 300,584 B，占了 512 KiB 的 57%；NEMU 版只有 276 B。
- **`.align 8` 是 256 字节对齐**：RISC-V 的 GAS 中 `.align n` 表示 2^n 字节，所以 bubble-sort 的 `.rodata` 从 0x80000800 开始。

---

## 7. 并排对比：同一份 dummy.c 在两个平台上

| 方面 | riscv32-nemu | minirv-npc |
| --- | --- | --- |
| 执行引擎 | C 解释器：`exec_once` 循环 | Verilator 把 RTL 翻译成的 C++ 模型，逐时钟沿求值 |
| 指令集 | RV32IM（缺 `lb slti ori mulhsu mulhu`，见 §10.4）+ `ebreak` | 8 条 + `ebreak` |
| 编译器 | 原生 gcc，`rv32im_zicsr` | gcc + 宏改写，`rv32e_zicsr` |
| 镜像装载 | `fread` 进 `pmem` | `.hex` → 两次 `$readmemh`（ROM、RAM） |
| 存储结构 | 一块 128 MiB（冯·诺依曼） | ROM、RAM 各 512 KiB（哈佛） |
| 未初始化内存 | 随机值（`CONFIG_MEM_RANDOM`） | ROM 是 NOP，RAM 是 0 |
| 复位 PC | `RESET_VECTOR`（编译期配置） | `+base`（运行期参数） |
| 结束条件 | 任何 `ebreak` | 任何 `ebreak`（ROM 中 halt 处被补丁成 ebreak） |
| 判定 | 只看 `a0` | `a0 == 0` **且** `pc == halt` |
| 超时保护 | 无（死循环就一直跑） | `CYCLES`（默认 1,000,000）→ TIMEOUT |
| 非法指令 | `INV()` → `NEMU_ABORT`，打印提示，退出码 1 | `$fatal`，仿真立即终止 |
| 越界访存 | `panic` → `assert(0)` → SIGABRT | `$fatal("Data address out of range")` |
| 字符输出 | `outb(0xa00003f8)` → 需要 `CONFIG_DEVICE`（当前关闭） | `putch` 是空函数 |
| 调试手段 | itrace 日志、sdb（非批处理时）、监视点 | 波形（FST）、`[STATE]` 寄存器快照 |
| dummy 指令数 | 13 | 19 拍（CPI = 1） |
| dummy 镜像 | 57 B | 89 B（.hex 92 B） |

不同测试的规模对比（实测）：

| 测试 | NEMU 指令数 | NPC 周期数 | 膨胀倍数 | NPC 默认 CYCLES 下 |
| --- | ---: | ---: | ---: | --- |
| dummy | 13 | 19 | 1.5× | PASS |
| prime | 5,169 | 1,323,745 | 256× | TIMEOUT |
| matrix-mul | 8,961 | 3,112,588 | 347× | TIMEOUT |
| shuixianhua | 6,078 | 3,297,755 | 543× | TIMEOUT |

膨胀主要来自 minirv 没有乘除法、比较和移位：`prime` 里一个 `%` 在 NEMU 上是一条 `rem`，在 NPC 上是一次 `__modsi3` 软件调用，循环里每次比较、移位又都展开成几十条。

全套 cpu-tests 的现状（2026-12-07）：**NEMU 35/35 通过**（33.8 s）；**NPC 32/35 通过**（65.9 s），失败的 3 个都是 TIMEOUT，加大 `CYCLES` 后全部通过。

### 7.1 交叉验证：把 minirv 镜像直接交给 NEMU

minirv 镜像只用到 `add addi lui lw lbu sw sb jalr` 和 `ebreak`，这 9 条 NEMU 全都支持；rv32e 程序只用 x0–x15，在 32 个寄存器的 NEMU 上也能运行。所以可以绕过 NPC，直接让 NEMU 执行 NPC 要执行的那个镜像：

```bash
# 一定要给 -l：不给的话日志（包括前 10000 条 itrace）会打到 stdout
./nemu/build/riscv32-nemu-interpreter -l /tmp/nemu-minirv.log -b am-kernels/tests/cpu-tests/build/dummy-minirv-npc.bin
./nemu/build/riscv32-nemu-interpreter -l /tmp/nemu-minirv.log -b am-kernels/tests/cpu-tests/build/prime-minirv-npc.bin
```

| 镜像 | NEMU 结果 | NEMU 指令数 | NPC 周期数 | NPC 结束 PC |
| --- | --- | ---: | ---: | --- |
| dummy-minirv-npc.bin | HIT GOOD TRAP at pc = 0x80000020 | 19 | 19 | 0x80000020 |
| prime-minirv-npc.bin | HIT GOOD TRAP at pc = 0x800004e0 | 1,323,745 | 1,323,745 | 0x800004e0 |

两边执行同一个镜像，**指令数和结束 PC 完全相同**，而 NPC 是单周期（CPI = 1），所以这是 NPC 执行路径正确的有力证据（虽然还不是逐条比较寄存器的 DiffTest）。它也把问题拆成了两半：

- minirv 镜像在 NEMU 上能通过 → minirv-gcc 的改写是对的；
- 同一镜像在 NPC 上结果、周期数都一致 → NPC 的实现是对的。

---

## 8. 失败路径：出错时会看到什么

以下输出都是在仓库外的临时目录里用临时测试程序实测的（不改仓库）。

### 8.1 `main` 返回非 0（`int main() { return 3; }`）

NPC：

```text
[DPI-C] ebreak detected, exiting simulation...
[STATE] cycles=19 pc=80000024 … x10=00000003 …
[RESULT] FAIL: halt_pc=80000020 a0=00000003
make[1]: *** [Makefile:165: sim] Error 1
make: *** […/scripts/platform/npc.mk:30: run] Error 2
```

NEMU：

```text
nemu: HIT BAD TRAP at pc = 0x80000030
total guest instructions = 13
make[1]: *** […/nemu/scripts/native.mk:38: run] Error 1
make: *** […/scripts/platform/nemu.mk:27: run] Error 2
```

### 8.2 死循环（`while (1) x++;`）

NPC（`CYCLES=5000`）：

```text
[RESULT] TIMEOUT: halt not reached within 5000 cycles
```

NEMU：没有指令数上限，会一直执行下去，只能手动 Ctrl-C。itrace 日志只记前 10,000 条（`CONFIG_TRACE_END`），所以日志不会无限增长，但也看不到死循环里最新执行的指令；要看最后的位置，得去掉 `-b` 进 sdb，执行一段时间后用 `info r` 看 PC。

### 8.3 其他失败

| 情况 | 现象 |
| --- | --- |
| NPC 遇到不认识的指令 | `%Fatal: … Unsupported instruction XXXXXXXX at PC=…`，仿真终止 |
| NPC 访存越界 / 字访问不对齐 | `Data address out of range` / `Unaligned word access` |
| NPC 取指越界或 PC 不对齐 | `Invalid instruction address` |
| 程序中途 `check()` 失败 | `halt(1)`，NPC `FAIL a0=00000001`，NEMU `HIT BAD TRAP` |
| `.bin` 超过 512 KiB | `run_am: AM binary must fit in the v3 512 KiB memory` |
| `halt` 被内联或改名 | `run_am: ELF must contain one aligned halt function inside the binary` |
| NEMU 遇到未实现的指令 | `invalid opcode(PC = …)` 加两段提示，`NEMU_ABORT`，退出码 1 |
| NEMU 访问 pmem 之外（如 `putch`） | `address = 0xa00003f8 is out of bound of pmem …`，寄存器转储后 SIGABRT |

---

## 9. 设计取舍：为什么这样设计

**为什么要有 AM 这一层？** 让程序与平台解耦。没有 AM，每个测试都要自己写启动代码、链接脚本、结束方式，换一个平台就要改一遍。有了 AM，`dummy.c` 一行不改，换 `ARCH` 就换平台；同时 klib 只需写一份。

**为什么用 `ebreak` + `a0` 作为结束约定？** `ebreak` 本来就是「交给调试器」的语义，正常程序不会用到；`a0` 是 RISC-V ABI 的第一个参数/返回值寄存器，`halt(code)` 调用时 `code` 天然就在 `a0` 里，不需要额外的存储或 MMIO。真实硬件上没有调试器时 `ebreak` 会触发异常，所以 `halt` 后面还有 `while (1);` 兜底，并且 `am.h` 把 `halt` 声明为 `noreturn`。

**为什么喂 `.bin` 而不是 `.elf`？** 平台不需要 ELF 解析器；`.bin` 就是复位那一刻的内存内容，和把固件烧进 ROM 是同一回事。代价是丢掉了符号信息，所以 NPC 额外用 `nm` 把 `halt` 地址作为参数传进去。

**为什么 NPC 要 `.hex` 而不直接读 `.bin`？** `$readmemh` 只认十六进制文本。在 RTL 里可以用 `$fread` 读二进制，但那样要在 SystemVerilog 里处理字节序和不足 4 字节的结尾；放在 Python 里做更简单、更容易校验。

**为什么 NPC 要检查 `pc == halt`？** 只看 `a0` 的话，程序跑飞后碰巧执行到某个 `0x00100073`（或某个寄存器碰巧是 0）也会被判成 PASS。检查 PC 能确认结束确实来自 `halt()`。NEMU 没做这个检查。

**为什么 ROM 在 halt 处再打一次 ebreak？** `run_image.py` 的通用机制：它也用来跑 Logisim 格式的 `mem.hex`/`sum.hex`，那些镜像本身没有 `ebreak`，要靠补丁在已知位置停下（`KNOWN_HALTS` 按文件 SHA-256 匹配）。对 AM 程序来说 `halt` 的第一条指令本来就是 `ebreak`，补丁冗余但无害，还能保证即使 `halt` 代码写错也一定在那里停下。

**为什么用 DPI-C 而不是 `$finish`？** `$finish` 只能结束仿真，拿不到「结束时的 PC 和 a0」，也不能自定义退出码。DPI-C 让 RTL 回调 C++，由测试平台决定怎么判定、返回什么。Verilator 下 `$finish` 实际上也是设置 `gotFinish`，二者对主循环的效果一样。

**为什么 NPC 的复位 PC 是运行期参数 `+base`，NEMU 是编译期配置？** NPC 的 v3 还要兼容 Logisim 镜像（`BASE=0`），用 plusargs 可以不重新 Verilate 就切换。NEMU 是通用模拟器，地址空间由 menuconfig 决定。

**为什么 minirv 用宏改写而不是改 gcc？** 改编译器后端工作量巨大；用汇编宏在「编译器之后、汇编器之前」改写，任何能被 gcc 编译的 C 程序都能用，代价只是代码膨胀和性能下降。这也说明「ISA 的最小完备集」可以很小：有加法、立即数、`lui`、按字节和按字的读写、间接跳转，就能模拟其余一切。

**为什么只有加法的 ALU 能执行 `lui` 和 `jalr`？** `lui` 让译码器把 `rs1` 选成 `x0`，于是 `alu = 0 + imm_u`；`jalr` 的目标 `rs1 + imm` 本身就是加法，只需把最低位清零；`load/store` 的地址也是 `rs1 + imm`。一个加法器复用到底。

---

## 10. 验证过程中发现的问题与坑

写这份文档时实际跑了一遍，发现了下面这些与文档或预期不一致的地方。**这些都没有修改**，只是记录；面试时主动提出并说明原因，比被问住要好得多。

### 10.1 minirv-npc 下 `.d` 依赖文件被覆盖：`mainargs` 和头文件改动不会触发重编

- **现象**：`make -C am-kernels/tests/cpu-tests ARCH=minirv-npc ALL=dummy mainargs=hello` 不会重编 `trm.c`，镜像里的 `mainargs` 仍是空串；同样的命令换成 `riscv32-nemu` 会重编，镜像里是 `hello`。
- **原因**：`minirv-common.sh` 的第 ① 步（`-S`）和第 ④ 步（`-c`）都带着 `-MMD`，第 ④ 步的输入是 `build/…/trm.S`，它写出的 `trm.d` 覆盖了第 ① 步的结果，只剩下 `trm.S` 和 `inst-replace.h` 两个依赖：

  ```text
  …/am/build/minirv-npc/src/riscv/npc/trm.o: \
   …/am/build/minirv-npc/src/riscv/npc/trm.S \
   …/abstract-machine/tools/minirv/inst-replace.h
  ```

  于是 `platform/npc.mk` 里 `.PHONY: $(AM_HOME)/am/src/riscv/npc/trm.c` 这个「强制重编」的技巧失效（`.d` 里已经没有这个绝对路径）；修改 `am.h`、`klib.h` 等头文件也不会触发重编。修改 `.c` 本身仍会触发（模式规则 `%.o: %.c` 的直接依赖）。
- **影响**：改头文件或 `mainargs` 后要 `make clean`。
- **可能的修法**：第 ① 步加 `-MF <dst>.d -MT <dst>`，第 ④ 步去掉 `-MMD`（或写到另一个文件）。

### 10.2 默认 `CYCLES=1000000` 下有 3 个 cpu-tests 超时

- 仓库根 README 写的是 35 个 cpu-tests 全部通过；实测默认参数下 `matrix-mul`、`prime`、`shuixianhua` 是 TIMEOUT（需要 131 万 ~ 330 万拍）。
- 加 `CYCLES=4000000` 后全部 PASS：`make -C am-kernels/tests/cpu-tests ARCH=minirv-npc run CYCLES=4000000`。

### 10.3 `edata` / `_data` 符号不可靠

孤儿段 `.data.*`、`.sdata*`、`.srodata*` 没写进 `linker.ld`，`edata` 会落在真正的数据结束之前（§6）。目前 AM 没用这个符号，但以后如果写「把 .data 从 ROM 拷到 RAM」之类的代码，就会出错。修法：`.data : { *(.data*) *(.sdata*) }`，`.rodata : { *(.rodata*) *(.srodata*) }`。

### 10.4 NEMU 还缺 5 条 RV32IM 指令

`nemu/src/isa/riscv32/inst.c` 里没有 `lb`、`slti`、`ori`、`mulhsu`、`mulhu`。cpu-tests 恰好没用到（35/35 通过），但 riscv-tests 或更大的程序会触发 `invalid opcode`。

### 10.5 字符输出两边都不可用

- NEMU：`.config` 没开 `CONFIG_DEVICE`，`putch` 写 `0xa00003f8` 会越界 panic。
- NPC：`riscv/npc/trm.c` 的 `putch` 是空函数，RTL 也没有串口。
- 所以目前 `hello-str` 这类测试能通过，是因为它们只比较字符串、不打印。

### 10.6 `sim_exit()` 依赖调度顺序

见 §4.10.4。能工作，但换仿真器或 Verilator 版本时有风险；把 PC 和 a0 作为 DPI 参数传出去更稳健。

### 10.7 `WAVE=0` 仍然记录波形

`WAVE` 只控制最后要不要打开 GTKWave；`main_sim.cpp` 每次 `eval` 后都 `tfp->dump()`。实测 matrix-mul（311 万拍）在 `WAVE=0` 下仍写出 17 MB 的 `waveform.fst`，仿真耗时 23 s（约 13.5 万拍/秒）。没有单独测量关闭波形后的速度，但长测试里波形记录很可能占了相当一部分时间。

### 10.8 小问题

- **`ISA=riscv32` 传给 NEMU 但没被使用**（§5.4）。
- **每次运行都往 `tracer-ysyx` 分支提交一次**：这是课程要求，不影响工作分支；但它会让 `.git` 持续变大。
- **NEMU 日志被覆盖**：所有 cpu-tests 共用 `build/nemu-log.txt`。
- **`nemu_trap` 多出一条 `mv a0,a0`**：内联汇编模板写死了 `mv`。

---

## 11. 调试手册

| 症状 | 先看什么 | 再看什么 |
| --- | --- | --- |
| NPC `FAIL`，`a0≠0` | 程序逻辑：`check()` 在哪里失败？`build/<name>-minirv-npc.txt` 里找调用 `halt` 的位置 | 同一程序先在 NEMU 上跑，NEMU 也 BAD TRAP 说明是程序/klib 问题，否则是 NPC 或 minirv-gcc 问题 |
| NPC `FAIL`，`halt_pc` 不对 | 停在了别的 `ebreak` 上，或者跑飞了 | 打开波形（`WAVE=1`），看 PC 第一次离开预期路径的位置 |
| NPC `TIMEOUT` | 是太慢还是死循环？先加大 `CYCLES` | `[STATE]` 里的 PC 落在哪个函数里（对照 `.txt`） |
| NPC `Unsupported instruction` | 用 `.txt` 查这个 PC：是不是 minirv-gcc 漏改写的指令，或者跳到了数据区 | 检查是否用了内联汇编、`.S` 文件里是否直接写了不支持的指令 |
| NEMU `HIT BAD TRAP` | `nemu-log.txt` 里最后几十条指令 | 去掉 `-b` 用 sdb 单步（`si`）、看寄存器（`info r`）、设监视点 |
| NEMU `invalid opcode` | 日志里的 PC → `.txt` 查是哪条指令 | 在 `inst.c` 里补上对应的 `INSTPAT` |
| 改了头文件或 `mainargs` 没生效（minirv） | §10.1 | `make clean` 后重跑 |

**把同一个 `*-minirv-npc.bin` 交给 NEMU 跑**（§7.1）能把「改写错误」和「RTL 错误」分开；**同一个程序先跑 NEMU、再跑 NPC** 也是很有效的定位方法：NEMU 是「参考模型」，两边结果不一致就说明 NPC（或 minirv-gcc 改写）有问题。更进一步就是 DiffTest：每执行一条指令就把 NPC 的寄存器和 NEMU 比对，第一处不一致就是 bug 所在（后续阶段会做）。

---

## 12. 如何自己复现本文的每个数字

```bash
cd ~/Project/ysyx-workbench
export AM_HOME=$PWD/abstract-machine NPC_HOME=$PWD/npc NEMU_HOME=$PWD/nemu

# 两条主命令
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc   ALL=dummy run
make -C am-kernels/tests/cpu-tests ARCH=riscv32-nemu ALL=dummy run

# 看每一步真正执行的命令（不执行）
cd am-kernels/tests/cpu-tests
printf 'NAME = dummy\nSRCS = tests/dummy.c\ninclude %s/Makefile\n' "$AM_HOME" > /tmp/Makefile.dummy
make -n -B -f /tmp/Makefile.dummy ARCH=minirv-npc run
cd -

# 产物
B=am-kernels/tests/cpu-tests/build
riscv64-linux-gnu-readelf -h  $B/dummy-minirv-npc.elf       # Flags: 0x80000008, RVE
riscv64-linux-gnu-readelf -lS $B/dummy-minirv-npc.elf
riscv64-linux-gnu-nm -n       $B/dummy-minirv-npc.elf
cat $B/dummy-minirv-npc.txt $B/dummy-riscv32-nemu.txt
cat am-kernels/tests/cpu-tests/build/nemu-log.txt
cat abstract-machine/am/build/minirv-npc/src/riscv/npc/trm.d  # §10.1

# 包装脚本的实际行为
bash -x $AM_HOME/tools/minirv/minirv-common.sh gcc -O2 -MMD -march=rv32e_zicsr -mabi=ilp32e -c -o /tmp/x.o /tmp/x.c

# 全套测试和长测试
make -C am-kernels/tests/cpu-tests ARCH=riscv32-nemu run
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc   run
make -C am-kernels/tests/cpu-tests ARCH=minirv-npc   ALL=prime run CYCLES=50000000

# 交叉验证：NEMU 直接执行 minirv 镜像（§7.1）
./nemu/build/riscv32-nemu-interpreter -l /tmp/nemu-minirv.log -b am-kernels/tests/cpu-tests/build/prime-minirv-npc.bin

# Verilator 生成的调度代码（§4.10.4）
grep -n "sim_exit\|_nba_sequent" npc/build/ysyx_v3_TopProc_minirv/obj_dir/*DepSet*__0.cpp
```

---

## 13. 源码索引

| 主题 | 文件:行 |
| --- | --- |
| 测试驱动、临时 Makefile、PASS/FAIL | `am-kernels/tests/cpu-tests/Makefile:12-30` |
| ARCH 检查与拆分 | `abstract-machine/Makefile:22-36` |
| LIBS 与 LINKAGE | `abstract-machine/Makefile:58-63` |
| CFLAGS 与预定义宏 | `abstract-machine/Makefile:81-91` |
| include `$(ARCH).mk` | `abstract-machine/Makefile:96` |
| 编译 / 递归 / 链接 / 打包规则 | `abstract-machine/Makefile:107-138` |
| image 目标 | `abstract-machine/Makefile:146-150` |
| RISC-V 通用参数 | `abstract-machine/scripts/isa/riscv.mk:1-8` |
| minirv-npc 入口 | `abstract-machine/scripts/minirv-npc.mk:1-19` |
| riscv32-nemu 入口 | `abstract-machine/scripts/riscv32-nemu.mk:1-10` |
| NPC 平台：image、run | `abstract-machine/scripts/platform/npc.mk:18-32` |
| NEMU 平台：image、run | `abstract-machine/scripts/platform/nemu.mk:21-27` |
| 链接脚本 | `abstract-machine/scripts/linker.ld:1-33` |
| `_start` | `abstract-machine/am/src/riscv/npc/start.S:1-8`（与 `riscv/nemu/start.S` 相同） |
| NPC 的 TRM（noinline halt） | `abstract-machine/am/src/riscv/npc/trm.c:8-34` |
| NEMU 的 TRM（nemu_trap） | `abstract-machine/am/src/platform/nemu/trm.c:13-27` |
| `nemu_trap`、设备地址 | `abstract-machine/am/src/platform/nemu/include/nemu.h:13-44` |
| 编译器包装 | `abstract-machine/tools/minirv/minirv-common.sh:5-36` |
| 指令改写宏 | `abstract-machine/tools/minirv/inst-replace.h` |
| 查找表生成 | `abstract-machine/tools/minirv/gen-lut.c:19-24` |
| `.bin` → `.hex`、halt 查找 | `npc/scripts/run_am.py:16-39` |
| 调用 `make sim` | `npc/scripts/run_am.py:56-60` |
| `sim` 目标、Verilator 参数 | `npc/Makefile:133-169` |
| plusargs 生成、退出码 | `npc/scripts/run_image.py:63-100` |
| 测试平台 | `npc/csrc/main_sim.cpp:67-74, 84-115, 403-415, 422-440` |
| 顶层 + ebreak 检测 | `npc/vsrc/ysyx_24080034_npc/v3_proc_minirv/top/ysyx_v3_TopProc_minirv.sv:15-63` |
| ROM 装载与补丁 | `…/v3_proc_minirv/ifu/ysyx_inst_mem.sv:13-39` |
| RAM | `…/v3_proc_minirv/lsu/ysyx_data_mem.sv:11-40` |
| 译码 | `…/v3_proc_minirv/idu/ysyx_decoder.sv:12-33` |
| 追踪提交 | `Makefile:20-52`（仓库根） |
| NEMU 构建与 run | `nemu/Makefile:28-61`，`nemu/scripts/native.mk:21-38` |
| NEMU 参数解析、装载 | `nemu/src/monitor/monitor.c:49-144` |
| 批处理 | `nemu/src/monitor/sdb/sdb.c:45-48, 218-226` |
| 执行循环 | `nemu/src/cpu/cpu-exec.c:59-143` |
| 指令表、ebreak | `nemu/src/isa/riscv32/inst.c:48-127` |
| INSTPAT 实现 | `nemu/include/cpu/decode.h` |
| pmem、越界 | `nemu/src/memory/paddr.c:20-65`，`nemu/include/memory/paddr.h:21-36` |
| NEMUTRAP、非法指令 | `nemu/include/cpu/cpu.h:26-27`，`nemu/src/engine/interpreter/hostcall.c:21-51` |
| 退出码 | `nemu/src/utils/state.c:20-24`，`nemu/src/nemu-main.c:45` |

---

## 14. 面试必答问题清单

下面的问题按主题分组，难度从基础到深入。每题都给了简短的参考答案（点开查看），括号里是本文对应章节。建议先遮住答案自己说一遍，**能在 30 秒内说清楚、并能指出具体文件和行为证据**才算过关。

### A. 全局架构

<details><summary>A1. 用一句话说明 AM 是什么、解决了什么问题。</summary>

AM 是裸机程序与执行平台之间的一层薄抽象：对上用 `am.h` 提供平台无关的 API（TRM/IOE/CTE/VME/MPE），对下由每个 ARCH 实现，使同一份程序换个 `ARCH` 就能在 NEMU、NPC、native 上运行。（§1、§2）
</details>

<details><summary>A2. AM、NEMU、NPC 之间有函数调用吗？它们靠什么协作？</summary>

没有。AM 程序只执行指令、读写内存。双方靠五条约定协作：入口地址 0x80000000、平坦 `.bin` 镜像、`a0=code; ebreak` 表示结束、内存大小、进程退出码表示结果。（§2.2）
</details>

<details><summary>A3. 两条命令在哪一步分叉？</summary>

在 AM Makefile `-include scripts/$(ARCH).mk` 时就选定了编译器和源文件，但真正接上平台的是 `scripts/platform/*.mk` 的 `run` 规则：nemu.mk 调 `make -C $NEMU_HOME run`，npc.mk 调 `python3 run_am.py`。（§2.3）
</details>

<details><summary>A4. TRM 是什么？dummy 用到了 AM 的哪些部分？</summary>

TRM（Turing Machine）是最小运行环境：有内存（`heap`）、能输出字符（`putch`）、能结束（`halt`），以及「调用 `main`」这件事。dummy 只用到 `_start`、`_trm_init`、`halt`，klib 一个函数都没用。（§4.5、§4.12）
</details>

<details><summary>A5. 为什么同一份 dummy.c 在 NEMU 上 13 条指令，在 NPC 上 19 拍？</summary>

NEMU 版有 `auipc` 和 `jal`，一条指令完成寻址或调用；`halt` 被内联进 `_trm_init`。minirv 版每次 `la`/`call` 都展开成 `lui+addi(+jalr)`，而且 `halt` 是 `noinline` 的独立函数，多一次调用。NPC 单周期，CPI=1，所以 19 拍就是 19 条指令。（§5.3、§4.12）
</details>

<details><summary>A6. NEMU 和 NPC 分别在验证流程里扮演什么角色？</summary>

NEMU 是 ISA 级参考模型（快、易调试），NPC 是要验证的 RTL 实现。同一程序先在 NEMU 上通过，再在 NPC 上跑；不一致就说明 NPC 或 minirv 改写有问题。下一步是 DiffTest，逐条指令比较寄存器。（§11）
</details>

<details><summary>A7. 如果要让 AM 支持一个新平台（例如 FPGA 上的 SoC），最少要做哪些事？</summary>

新增 `scripts/<isa>-<plat>.mk`（编译器、`-march`、`AM_SRCS`、链接参数、`image`/`run` 规则）；实现 `start.S`（设置 `sp`，跳 `_trm_init`）和 `trm.c`（`heap`、`putch`、`halt`）；确定入口地址、内存大小和结束方式（FPGA 上通常写一个 MMIO 寄存器或进死循环）；其余 IOE/CTE 按需实现。（§2）
</details>

<details><summary>A8. 「同一份程序换个 ARCH 就能跑」有什么前提？</summary>

程序只通过 AM API 和 klib 访问平台；不写平台相关的内联汇编、不假设内存大小或设备地址；对 minirv 还要求不使用 `tp`/`gp`、不依赖 `sp` 下方的内容。（§4.4）
</details>

### B. 构建系统与 Make

<details><summary>B1. cpu-tests 的 Makefile 怎么做到每个测试独立构建？</summary>

模式规则 `Makefile.%` 为每个测试生成一个三行的临时 Makefile（`NAME`、`SRCS`、`include $(AM_HOME)/Makefile`），在 `if` 里 `make -s -f` 它，结束后删除。（§4.2）
</details>

<details><summary>B2. `ALL=dummy` 为什么能覆盖 Makefile 里的 `ALL = …find…`？</summary>

命令行变量的优先级高于 Makefile 中的普通赋值（除非 Makefile 用 `override`）。（§4.2）
</details>

<details><summary>B3. `$${AM_HOME}` 中的 `$$` 是什么意思？如果没 export AM_HOME 会怎样？</summary>

`$$` 是 make 对 `$` 的转义，写进临时文件的是字面量 `${AM_HOME}`，由子 make 从环境变量展开。没 export 的话子 make 看不到，include 失败。（§4.2）
</details>

<details><summary>B4. `latest` 目标有什么用？</summary>

它是 `.PHONY` 且没有同名文件，永远「过期」，作为 `Makefile.%` 的先决条件，强制每次都重新生成临时 Makefile、重新运行测试。（§4.2）
</details>

<details><summary>B5. 某个测试失败，外层 make 的退出码是多少？为什么？</summary>

0。失败发生在 recipe 的 `if` 条件里，`else` 分支的 `printf` 成功，整条命令返回 0；所以外层 make 继续跑完所有测试。实测 `ALL=prime`（TIMEOUT）外层仍返回 0。（§3）
</details>

<details><summary>B6. 一个子进程返回 1，为什么 make 打印「Error 1」，上一层却看到 2？</summary>

make 报告的是失败命令的退出码（1），但 make 自身因目标构建失败而以 2 退出。上一层 make 或 Python 看到的就是 2。（§3）
</details>

<details><summary>B7. `ARCH=minirv-npc` 怎样变成 `ISA` 和 `PLATFORM`？C 代码怎样感知它们？</summary>

`$(subst -, ,$(ARCH))` 拆成两个词，`$(word 1,…)` 和 `$(word 2,…)` 取出；再通过 `-D__ISA_MINIRV__ -D__PLATFORM_NPC -D__ARCH_MINIRV_NPC` 等宏传给 C 代码，例如 `riscv/npc/trm.c` 用 `__ISA_MINIRV__` 选择 512 KiB。（§4.3）
</details>

<details><summary>B8. `isa/riscv.mk` 先加了 `-march=rv64g`，为什么最后是 rv32e？</summary>

`CFLAGS` 是递归展开变量，`$(COMMON_CFLAGS)` 在使用时才展开；`minirv-npc.mk` 之后又往 `COMMON_CFLAGS` 追加了 `-march=rv32e_zicsr`，命令行中两者都在，gcc 取最后一个 `-march`。`-melf64lriscv`/`-melf32lriscv` 同理。（§4.3）
</details>

<details><summary>B9. 为什么 `LIBS := …` 必须用 `:=`？</summary>

右边是 `$(sort $(LIBS) am klib)`，引用了自己。用 `=` 时 `LIBS` 是递归展开变量，展开时又要展开自己，make 报 `Recursive variable … references itself`；`:=` 在赋值时立即求值，取的是旧值。（§4.3）
</details>

<details><summary>B10. 输出里为什么 `+ LD` 在 `# Creating image` 之前？</summary>

`platform/npc.mk` 先被 include，定义了 `image: $(IMAGE).elf`；AM Makefile 后面才定义 `image: image-dep`。合并后先决条件顺序是 `.elf` 在前。（§4.3）
</details>

<details><summary>B11. 为什么 NEMU 版每次都重编 `trm.c`？</summary>

`platform/nemu.mk` 把 `trm.c` 的绝对路径声明成 `.PHONY`，而 `.d` 文件里记录的正是这个绝对路径，伪目标永远过期；目的是让 `mainargs` 变化一定生效。（§5.2）
</details>

<details><summary>B12. minirv-npc 下 `mainargs=hello` 为什么不生效？怎么修？</summary>

包装脚本两次编译都带 `-MMD`，第二次（输入是生成的 `.S`）覆盖了 `.d`，里面不再有 `trm.c` 的绝对路径和头文件，`.PHONY` 技巧失效，`trm.o` 不重编。修法：第一次编译加 `-MF/-MT` 指向最终目标、第二次去掉 `-MMD`；临时办法是 `make clean`。（§10.1）
</details>

<details><summary>B13. `make -C npc sim` 里的 `git_commit` 做了什么？会不会弄乱我的工作分支？</summary>

用 `flock` 锁住 `.git`，备份 index，`git checkout --detach` + `git reset --soft tracer-ysyx` 切到追踪分支，`git add -A` 后以 tracer 身份提交，再切回原分支并恢复 index。工作区文件不动，所以不会弄乱工作分支。（§4.9）
</details>

<details><summary>B14. 传给 NEMU 的 `ISA=riscv32` 有用吗？</summary>

没用。NEMU 的 `GUEST_ISA` 来自 menuconfig 生成的 `CONFIG_ISA`。（§5.4）
</details>

### C. 编译、链接与 ELF

<details><summary>C1. `_start` 为什么一定在 0x80000000？</summary>

`start.S` 把 `_start` 放进名为 `entry` 的段；`linker.ld` 的位置计数器从 `_pmem_start + _entry_offset = 0x80000000` 开始，`.text` 的第一项是 `*(entry)`。（§4.6）
</details>

<details><summary>C2. `-e _start` 和 `ENTRY(_start)` 决定了 CPU 从哪里开始执行吗？</summary>

不决定。它们只写 ELF 头的 `e_entry`。平台根本不读 ELF：NEMU 从 `RESET_VECTOR` 开始，NPC 从 `+base` 开始。真正保证一致的是链接脚本的布局；`run_am.py` 检查 `e_entry` 只是防止二者不一致。（§4.6、§4.8）
</details>

<details><summary>C3. `start.S` 只有三行，它做了什么？为什么要把 s0 清零？</summary>

`mv s0, zero`（帧指针清零，栈回溯在这里终止）；`la sp, _stack_pointer`（建立栈，C 代码才能运行）；`jal _trm_init`（进入 C）。（§4.12）
</details>

<details><summary>C4. 谁把 .bss 清零？如果不清零在 NEMU 和 NPC 上分别会怎样？</summary>

没有代码清零；靠 `objcopy --set-section-flags .bss=alloc,contents` 把 `.bss` 以全 0 写进 `.bin`，装载时就是 0。如果不这样做：NEMU 的 pmem 是 `memset(rand())`，全局变量初值是随机垃圾；NPC 的 RAM 初值是 0，bug 会被掩盖。实测 `int arr[64]` 的镜像有该选项是 0x14c B，没有是 0x49 B。（§4.7、§6）
</details>

<details><summary>C5. `--gc-sections` 删掉了什么？为什么 NEMU 版 ELF 里没有 `halt`？</summary>

配合 `-ffunction-sections -fdata-sections`，从入口出发删掉不可达的段。NEMU 版 `halt` 被内联进 `_trm_init`，独立的 `.text.halt` 没人引用，被删除。（§5.3）
</details>

<details><summary>C6. 为什么 minirv 的 `halt` 必须 `noinline`？</summary>

`run_am.py` 要从 ELF 中找到唯一的 `halt` 符号作为 HALT 地址，测试平台据此检查结束 PC。内联后就没有这个符号了。另外 `register int a0 asm("a0") = code;` 加 `"r"(a0)` 约束保证执行 `ebreak` 时 `a0` 里确实是返回码。（§4.8）
</details>

<details><summary>C7. `--start-group … --end-group` 解决什么问题？</summary>

静态库按顺序只扫描一次，后面的库引用前面库的符号会找不到。group 让 ld 反复扫描这一组，直到没有新的未定义符号，解决 am 和 klib 的相互依赖。（§4.6）
</details>

<details><summary>C8. `-mcmodel=medany` 和 `-mstrict-align` 是什么意思？</summary>

`medany`：符号可在任意地址 ±2 GiB 范围内，用 `auipc` 做 PC 相对寻址（NEMU 版的 `auipc sp,0x9`）。`strict-align`：不生成非对齐访存，NPC 遇到非对齐字访问会 `$fatal`。（§4.3）
</details>

<details><summary>C9. `-fno-builtin` 和 `-ffreestanding` 有什么作用？</summary>

`-fno-builtin`：不把 `memcpy`、`printf` 等当内建函数优化，调用一定落到 klib；`-ffreestanding`：声明没有宿主 libc，`main` 不特殊。注意即使这样，gcc 仍可能为结构体赋值生成 `memcpy`/`memset` 调用，所以 klib 必须提供它们。（§4.3）
</details>

<details><summary>C10. `-O binary` 输出的 `.bin` 第 0 字节对应哪个地址？有什么陷阱？</summary>

对应最低的可加载段地址，这里是 0x80000000。陷阱：如果有一个段被放在很高的地址，`.bin` 会被填充到那个地址，体积暴涨；`.bss` 默认不输出（这里用 flags 改了）。（§4.7）
</details>

<details><summary>C11. 什么是孤儿段？这里有什么后果？</summary>

链接脚本没有提到的输入段。`-fdata-sections` 产生 `.data.a`、`.srodata.mainargs`，`linker.ld` 只写了 `*(.data)` 和 `*(.rodata*)`，ld 按属性把它们放到相近输出段后面。能运行，但 `edata` 符号落在 `.data.a` 之前，不可靠。（§6、§10.3）
</details>

<details><summary>C12. 栈有多大？在哪里？堆的上界是怎么来的？有没有栈溢出检查？</summary>

32 KiB，`[_stack_top, _stack_pointer)`，在 `.bss` 之后按 4 KiB 对齐。堆的上界在 C 代码里：`&_pmem_start + PMEM_SIZE`（NEMU 128 MiB，minirv 512 KiB）。没有任何溢出检查，栈长过 `_stack_top` 会踩坏 `.bss`。（§6）
</details>

<details><summary>C13. `e_flags = 0x80000008` 是什么？</summary>

`0x8` 是标准的 `EF_RISCV_RVE`（rv32e），`0x80000000` 是 `minirv-common.sh` 用 `dd` 写入第 39 字节的非标准标记，表示这是 minirv 程序。（§4.4）
</details>

<details><summary>C14. rv32e 和 rv32i 有什么区别？ilp32e 呢？</summary>

rv32e 只有 16 个通用寄存器（x0–x15）；ilp32e 是对应的 ABI：参数寄存器只有 a0–a5，栈对齐为 4 字节（ilp32 是 16）。`arch/riscv.h` 用 `__riscv_e` 把 `NR_REGS` 设成 16。（§4.4）
</details>

<details><summary>C15. `mainargs` 是怎么传给 `main` 的？</summary>

`make … mainargs=xxx` → `-DMAINARGS=\"xxx\"` → `trm.c` 中 `static const char mainargs[] = MAINARGS;` → `_trm_init` 调 `main(mainargs)`。字符串被固化在镜像的 `.srodata.mainargs` 段里。（§4.3、§4.12）
</details>

<details><summary>C16. `halt` 声明为 `noreturn`，为什么还要写 `while (1);`？</summary>

编译器要求 `noreturn` 函数真的不返回；如果平台不认识 `ebreak`（真实硬件上会触发异常并可能返回），死循环保证不会执行到垃圾代码。（§9）
</details>

### D. minirv-gcc

<details><summary>D1. minirv-gcc 做了哪几步？</summary>

① gcc `-S` 编成汇编；② sed 把 `lw rd, sym` 一类展开成 `la + lw 0(rd)`；③ 首行插入 `#include "inst-replace.h"`，必要时生成 `lut.bin`；④ gcc 把改写后的 `.S` 汇编成 `.o`（cpp 展开 include，GAS 展开宏）；⑤ `dd` 在 `e_flags` 写 minirv 标记。（§4.4）
</details>

<details><summary>D2. 为什么需要 sed 那一步，而不能全靠宏？</summary>

`lw`、`sw` 是真实指令，不能被同名宏覆盖（否则所有正常的 `lw` 也会被改写）；而 GAS 对 `lw rd, symbol` 伪指令形式的内建展开会用 `auipc`，minirv 没有。所以先用 sed 把它拆成 `la` + 普通 `lw`，`la` 再由宏改成 `lui + addi`。（§4.4）
</details>

<details><summary>D3. 只有 8 条指令，怎么实现 `beq`？</summary>

先算出条件：相等用逐字节比较表（`seq`），得到 `tp∈{0,1}`；把「跳转目标」和「不跳的下一条」两个地址写进 `sp` 下方的两个槽，用 `tp×4` 作偏移 `lw` 出其中一个，`jalr` 过去。本质是用查表 + 间接跳转代替条件跳转。（§4.4）
</details>

<details><summary>D4. 按位与怎么用加法和读写实现？</summary>

把两个操作数存到栈上，每次取各自一个字节拼成 16 位索引（`sb` 到一个字的低两个字节再 `lw`），在 256×256 的 `and8` 表里 `lbu` 结果字节，4 个字节拼回 32 位，大约 38 条指令。（§4.4）
</details>

<details><summary>D5. 查找表多大？什么时候生成？为什么要 flock？</summary>

294,912 B：and/or/xor 各 64 KiB，sll/srl/sra 各 32 KiB。第一次编译 minirv 程序时由 `gen-lut.c` 生成；`flock` 保证 `make -j` 并行编译时只生成一次，也不会读到写了一半的文件。（§4.4）
</details>

<details><summary>D6. 为什么 riscv-arch-test 不能在 minirv-npc 上跑？</summary>

改写宏把 `tp`、`gp` 当临时寄存器，并使用 `sp` 下方的栈空间；arch-test 自己会用这些寄存器，结果会被宏破坏。（§4.4）
</details>

<details><summary>D7. 乘除法在 minirv 上怎么处理？</summary>

`-march=rv32e` 不含 M 扩展，gcc 自己生成对 `__mulsi3`、`__divsi3`、`__modsi3` 等的调用，`minirv-npc.mk` 把 `riscv/npc/libgcc/` 的软件实现加进 `AM_SRCS`。这些函数里的移位和分支又会被宏展开，所以非常慢。（§4.4、§7）
</details>

<details><summary>D8. minirv 改写的代价有多大？举具体数字。</summary>

`prime`：NEMU 5,169 条指令，NPC 1,323,745 拍（256×）；`shuixianhua` 543×。镜像：prime 在 NEMU 上 276 B，minirv 上 300,584 B（主要是 LUT）。（§7）
</details>

<details><summary>D9. 如果在宏展开中途来了一个中断会怎样？</summary>

宏把临时数据放在 `sp` 下方；中断处理程序压栈会覆盖这些数据，宏恢复执行时读到错误的值。所以 minirv 的改写方案与中断不兼容（目前 NPC 也没有中断）。（§4.4）
</details>

<details><summary>D10. 为什么 `lui` 不能被拆成 `addi` + 移位？</summary>

`inst-replace.h` 文件头说明：链接器只能提供 `%hi(sym)`（[31:12]）和 `%lo(sym)`（[11:0]），提供不了「[31:20]」「[19:12]」这样的切分，而移位本身又要用到 `lui`。所以 `lui` 必须是硬件指令。（§4.4）
</details>

### E. NEMU

<details><summary>E1. NEMU 启动后到执行第一条指令之间做了什么？</summary>

`parse_args` → `init_rand` → `init_log` → `init_mem`（128 MiB 数组，随机填充）→（设备未开）→ `init_isa`（拷内置程序，`pc = 0x80000000`）→ `load_img`（fread 镜像覆盖）→ `init_difftest`（未开）→ `init_sdb` → `init_disasm` → `welcome`；然后 `engine_start` → 批处理 `cmd_c` → `cpu_exec(-1)`。（§5.5）
</details>

<details><summary>E2. `-b` 参数的作用？没有它会怎样？</summary>

批处理模式：`sdb_mainloop` 直接 `cmd_c` 执行到结束并返回，不等待用户输入。没有 `-b` 会进入 sdb 交互提示符，`make run` 会卡住等输入。（§5.6）
</details>

<details><summary>E3. NEMU 的客户物理地址怎样映射到宿主内存？</summary>

`pmem` 是宿主机上 128 MiB 的全局数组；`guest_to_host(p) = pmem + p − 0x80000000`。`in_pmem(addr)` 用 `addr − MBASE < MSIZE` 一次无符号比较检查上下界。（§5.5）
</details>

<details><summary>E4. 解释 INSTPAT 的匹配原理。为什么它不慢？</summary>

模式串被解析成 key/mask/shift，`?` 位不参与比较，条件是 `((inst >> shift) & mask) == key`。`pattern_decode` 是 `always_inline` 且输入是常量串，`-O2` 下在编译期折叠成常量，所以运行时就是一串「移位、与、比较」。命中后用计算 goto 跳到结尾。（§5.6）
</details>

<details><summary>E5. `snpc` 和 `dnpc` 有什么区别？</summary>

`snpc`（static next PC）是顺序执行的下一条（取指时 +4）；`dnpc`（dynamic next PC）是实际的下一条，默认等于 `snpc`，跳转指令改写它。`exec_once` 最后 `cpu.pc = dnpc`。（§5.6）
</details>

<details><summary>E6. NEMU 怎样保证 x0 恒为 0？</summary>

每条指令执行后 `R(0) = 0` 强制清零，而不是在写寄存器前判断 `rd != 0`。（§5.6）
</details>

<details><summary>E7. ebreak 在 NEMU 里怎么处理？结束后谁打印 HIT GOOD TRAP？</summary>

`INSTPAT ebreak → NEMUTRAP(s->pc, R(10))` → `set_nemu_state(NEMU_END, pc, a0)`；`execute` 循环检查到状态不是 RUNNING 就 break；`cpu_exec` 根据 `halt_ret` 打印 HIT GOOD/BAD TRAP 和统计。（§5.7）
</details>

<details><summary>E8. NEMU 的进程退出码怎样决定？</summary>

`main` 返回 `is_exit_status_bad()`：`(state == NEMU_END && halt_ret == 0) || state == NEMU_QUIT` 时为 0，否则 1。越界 panic 则是 `assert(0)` → SIGABRT。（§5.7）
</details>

<details><summary>E9. 在 NEMU 上遇到未实现的指令会怎样？</summary>

落到兜底的 `inv` 模式，`invalid_inst()` 打印该处的 8 个字节和排查提示，`set_nemu_state(NEMU_ABORT, pc, -1)`，最终退出码 1。（§8.3）
</details>

<details><summary>E10. 现在在 NEMU 上调用 `putch` 会怎样？为什么？</summary>

`putch` 写 `0xa00003f8`，不在 pmem 里；`.config` 没开 `CONFIG_DEVICE`，`paddr_write` 不走 MMIO，直接 `out_of_bound` → panic → SIGABRT。（§10.5）
</details>

<details><summary>E11. 为什么 NEMU 要 `memset(pmem, rand())` 而不是清零？</summary>

模拟真实硬件上电后内存内容不确定，尽早暴露「依赖未初始化内存」的 bug。也正因此 `.bss` 必须靠镜像显式写 0。（§4.7）
</details>

<details><summary>E12. NEMU 的 RV32IM 实现完整吗？</summary>

不完整：缺 `lb`、`slti`、`ori`、`mulhsu`、`mulhu`。cpu-tests 没用到，所以 35/35 通过，但 riscv-tests 会暴露。（§10.4）
</details>

<details><summary>E13. itrace 记录在哪里？怎么用？</summary>

`CONFIG_ITRACE` 开启时 `exec_once` 把「PC、指令字节、LLVM 反汇编」写进 `logbuf`，`trace_and_difftest` 写到 `-l` 指定的文件（不给 `-l` 就写到 stdout）。注意 `log_enable()` 只让第 0~10000 条指令写入（`CONFIG_TRACE_START/END`），程序更长时日志里看不到后面的指令，需要调大 `CONFIG_TRACE_END` 或改用条件 `ITRACE_COND`。（§5.8）
</details>

<details><summary>E14. NEMU 为什么是小端？宿主机字节序有影响吗？</summary>

RISC-V 是小端，`host_read` 直接把宿主内存解释成整数，宿主（x86-64）也是小端，所以无需转换。如果宿主是大端，这里就必须做字节交换。（§5.5）
</details>

<details><summary>E15. 13 条指令用了 5.7 ms，频率只有 2,284 inst/s，说明 NEMU 很慢吗？</summary>

不能这么说。13 条指令的计时误差太大，而且 itrace 打开时每条指令都要做 LLVM 反汇编，前 10000 条还要逐行写文件并 `fflush`。要评价性能，应该用长程序（如 microbench）并关闭 itrace。（§5）
</details>

<details><summary>E16. 什么是 DiffTest？在这套框架里怎么用？</summary>

每执行一条指令，把被测实现（DUT，如 NPC）的寄存器状态和参考实现（REF，如 NEMU 编成的 .so）比较，第一处不一致就是 bug 的位置。NEMU 里有 `difftest_step` 等接口，`--diff` 参数指定 REF；当前未开启。（§11）
</details>

### F. NPC RTL

<details><summary>F1. 画出 v3 的单周期数据通路，说明一条 `lw` 怎么执行。</summary>

PC → ROM（组合读）→ 译码 → 寄存器堆读 rs1 → ALU 算 `rs1 + imm` → 作为地址组合读 RAM → 写回选择 `load_data` → 上升沿写 rd；同时 PC ← PC+4。（§4.10.3）
</details>

<details><summary>F2. 只有加法的 ALU 怎么支持 `lui` 和 `jalr`？</summary>

`lui`：译码器把 `rs1` 选为 x0，`alu = 0 + imm_u`。`jalr`：目标就是 `rs1 + imm`，再把最低位清零；写回的是 `pc+4`。（§4.10.3、§9）
</details>

<details><summary>F3. 为什么是哈佛结构？代价是什么？</summary>

单周期 CPU 同一拍既要取指又要访存，需要两个端口；最简单的是两块独立存储。代价：同一镜像存两份（容量翻倍）；store 只改 RAM，不支持自修改代码。（§4.10.2）
</details>

<details><summary>F4. ROM 初始化时为什么先全部填 NOP？</summary>

`$readmemh` 只覆盖文件里有的部分；其余位置如果是 X 或 0，取到的就是非法指令。填 NOP（`addi x0,x0,0`）让未装载区域是确定的、可执行的。同时有范围检查，越界取指会 `$fatal`，不会悄悄执行 NOP。（§4.10.2）
</details>

<details><summary>F5. 复位是同步还是异步？复位后的状态是什么？</summary>

异步、低有效：`always @(posedge clk or negedge rstn)`。复位时 PC ← `base_addr`（来自 `+base`），寄存器全部清 0。测试平台用 `rstn 1→0→1` 三次 `eval`，不需要时钟沿。（§4.10.1）
</details>

<details><summary>F6. 字节写是怎么实现的？`lbu` 呢？</summary>

写：`wstrb = byte_access ? (4'b0001 << lane) : 4'b1111`，数据左移 `lane×8` 位，按 `wstrb` 逐字节写。读：先读整个字，`lbu` 取 `word_data[8*lane +: 8]` 零扩展。`lane = addr[1:0]`。（§4.10.3）
</details>

<details><summary>F7. 遇到不支持的指令会怎样？谁判断？</summary>

译码器输出 `valid = wr_en | is_store | (inst == ebreak)`；任何其他编码 `valid=0`，顶层在上升沿 `$fatal(1, "Unsupported instruction …")`，仿真终止。（§4.10.3）
</details>

<details><summary>F8. 寄存器堆是 32 个还是 16 个？x0 怎么保证为 0？</summary>

RTL 是 32 个（不区分 rv32e，程序只用到前 16 个）。读端口 `raddr == 0 ? 0 : rf[raddr]`，写端口 `wen && waddr != 0` 才写。（§4.10.3）
</details>

<details><summary>F9. `+base` 改成 0 会怎样？为什么要支持它？</summary>

复位 PC 和存储的起始地址都变成 0，用来跑 Logisim 格式的旧镜像（`mem.hex`/`sum.hex`）。AM 程序链接在 0x80000000，必须用默认值。（§9）
</details>

<details><summary>F10. 为什么 NPC 的判定要求 `pc == halt`？</summary>

确认结束确实来自 `halt()`，而不是程序跑飞后碰巧执行到某个 `0x00100073`，或寄存器碰巧为 0 造成的误判 PASS。（§4.10.5）
</details>

<details><summary>F11. `+halt` 让 ROM 在 halt 处又写了一次 ebreak，这多余吗？</summary>

对 AM 程序是多余的（`halt` 第一条指令本来就是 `ebreak`），但无害；这是 `run_image.py` 为 Logisim 镜像准备的通用机制，那些镜像自己没有 `ebreak`。它还保证即使 halt 代码出错也一定停下。（§9）
</details>

<details><summary>F12. 这个 CPU 的关键路径在哪里？</summary>

PC → ROM 读 → 译码 → 寄存器堆读 → 加法器 → RAM 组合读 → 写回多路选择 → 寄存器堆写入端（`lw` 指令）。单周期设计的时钟周期由最长的这条路径决定，这也是后续要做流水线的原因。（§4.10.3）
</details>

<details><summary>F13. 如果要给 NPC 加一个串口让 `putch` 能用，怎么做？</summary>

RTL：在 LSU 前做地址译码，把 `0xa00003f8` 这样的地址交给一个设备模块（仿真时可以用 DPI-C 调 C++ 的 `putchar`），其余地址仍进 RAM。AM：`riscv/npc/trm.c` 的 `putch` 改成 `outb(SERIAL_PORT, ch)`（minirv 有 `sb`）。（§10.5）
</details>

<details><summary>F14. 单周期 CPU 的 CPI 是多少？19 拍和 19 条指令的对应关系怎么验证？</summary>

CPI = 1。dummy 的动态指令序列数出来正好 19 条（§4.12 表格），与 `[STATE] cycles=19` 一致；最终 `x1=0x80000058`、`x2=0x80008ff4` 也与逐条推演吻合。（§4.12）
</details>

### G. Verilator、DPI-C 与仿真

<details><summary>G1. Verilator 做了什么？和 iverilog 这类仿真器有什么不同？</summary>

Verilator 把可综合的（System）Verilog 翻译成周期精确的 C++ 模型（`--cc`），和用户的 C++ 测试平台一起编成可执行文件（`--exe --build`）。它不是事件驱动解释器，所以快得多，但对 `#delay` 等不可综合语法支持有限。（§4.9）
</details>

<details><summary>G2. plusargs 是怎么从命令行传到 RTL 的？</summary>

`run_image.py` 把参数写成 `+hex=… +base=… +halt=…`；`main_sim.cpp` 调 `contextp->commandArgs(argc, argv)`；RTL 用 `$value$plusargs("hex=%s", …)` 读取。（§4.9）
</details>

<details><summary>G3. RTL 的 initial 块什么时候执行？</summary>

Verilator 5 在第一次 `eval()` 时（`__Vm_didInit` 为假）执行 `_eval_static`、`_eval_initial`、`_eval_settle`，也就是复位序列的第一步，而不是构造模型对象时。（§4.10.1）
</details>

<details><summary>G4. DPI-C 是什么？`sim_exit` 是怎么从 RTL 调到 C++ 的？</summary>

SystemVerilog 的直接编程接口：`import "DPI-C" function void sim_exit();` 声明一个 C 函数，Verilator 生成包装函数和 `V…__Dpi.h` 原型，RTL 调用时直接调到 C++ 里的 `sim_exit()`。（§4.10.4）
</details>

<details><summary>G5. 为什么 `[RESULT] halt_pc=80000020`，`[STATE] pc=80000024`？</summary>

`sim_exit()` 在第 19 拍上升沿的 `_nba_sequent__TOP__0` 里被调用，此时 `debug_pc` 端口还是旧值 0x80000020；之后 `_nba_sequent__TOP__1` 把 `pc_out` 更新为 +4，`_nba_comb` 刷新端口，`[STATE]` 读到的是 0x80000024。（§4.10.4）
</details>

<details><summary>G6. 上面这个行为稳健吗？怎么改进？</summary>

不稳健，依赖 Verilator 的调度顺序和端口刷新时机。改进：`sim_exit(input int pc, input int a0)`，RTL 里 `sim_exit(pc_out, rf[10])` 直接传值。（§4.10.4、§10.6）
</details>

<details><summary>G7. `gotFinish(true)` 会立刻停止仿真吗？</summary>

不会，它只是设置一个标志；当前 `eval()` 会正常跑完，主循环在下一次判断条件时退出。（§4.10.4）
</details>

<details><summary>G8. 主循环里一个时钟周期调用几次 `eval`？时间怎么推进？</summary>

两次：`clk=0` 一次、`clk=1` 一次，每次 `timeInc(1)` 并 dump 一次波形。所以波形时间 = 2 × 周期数（加上复位的 3 步）。（§4.10.1）
</details>

<details><summary>G9. `WAVE=0` 会让仿真不记录波形吗？</summary>

不会。`WAVE` 只控制最后是否启动 GTKWave；`tfp->dump()` 每次 eval 都执行。matrix-mul 在 `WAVE=0` 下仍生成 17 MB 的 FST。要提速应在 C++ 里加开关，或编译时不开 `--trace-fst`。（§10.7）
</details>

<details><summary>G10. 为什么每次 `make sim` 都要跑 verilator？会很慢吗？</summary>

`verilator --build` 会检查依赖（`__ver.d`、`__verFiles.dat`），源文件没变就不重新生成 C++，只在 obj_dir 里跑一次 make，几乎不花时间。（§4.9）
</details>

<details><summary>G11. `-Wall` 下为什么要写 `lint_off SYNCASYNCNET`？</summary>

`rstn` 既用于异步复位（敏感表 `negedge rstn`），又在同步逻辑里作为条件（`if (rstn) …`），Verilator 会警告同一信号同时用作同步和异步。这里是有意为之，所以局部关闭这条警告。（§4.10）
</details>

<details><summary>G12. 仿真进程被信号杀死时，退出码怎么传？</summary>

`subprocess.run` 返回负数 −N；`run_image.py` 转换成 `128 + N`（与 shell 的约定一致），再往上传。（§3）
</details>

### H. 验证、调试与失败分析

<details><summary>H1. 现在 cpu-tests 在两个平台上的通过情况？</summary>

NEMU 35/35；NPC 默认 `CYCLES=1000000` 下 32/35，`matrix-mul`、`prime`、`shuixianhua` 超时，加大 `CYCLES` 后全部通过。（§7、§10.2）
</details>

<details><summary>H2. NPC 报 FAIL 且 `a0=1`，怎么定位？</summary>

`a0=1` 通常是 `check()` 失败调用了 `halt(1)`。先在 NEMU 上跑同一程序：NEMU 也失败 → 程序或 klib 的问题；NEMU 通过 → NPC 或 minirv 改写的问题。再用波形或 `.txt` 找到调用 `halt` 的位置，对比两边寄存器。（§11）
</details>

<details><summary>H3. NPC 报 TIMEOUT，怎么区分「太慢」和「死循环」？</summary>

先加大 `CYCLES`；如果仍超时，看 `[STATE]` 里的 PC 落在哪个函数，多次运行用不同 `CYCLES` 看 PC 是否在一个很小的范围内打转。（§11）
</details>

<details><summary>H4. 怎样确认 minirv-gcc 的改写是正确的？</summary>

看 `.txt` 中的展开结果；用同一个 C 程序分别跑 NEMU（不经改写）和 NPC（经改写），结果一致。更直接的办法：minirv 镜像只用到 8 条基础指令和 `ebreak`，NEMU 都支持，所以可以把 `<name>-minirv-npc.bin` 直接交给 NEMU 跑。实测 dummy 和 prime 都是 HIT GOOD TRAP，指令数分别是 19 和 1,323,745。这样就把「改写是否正确」和「NPC 是否正确」分开了。（§7.1）
</details>

<details><summary>H5. 为什么说「外层 make 返回 0」对 CI 是个坑？</summary>

失败被 `if` 吃掉，外层 make 永远成功；CI 必须解析 `.result` 的输出（或统计 `***FAIL***`），不能只看退出码。（§3）
</details>

<details><summary>H6. 怎样构造一个最小的 BAD TRAP / TIMEOUT 用例？</summary>

在任意目录写 `int main(){return 3;}`，配一个 `NAME/SRCS/include $(AM_HOME)/Makefile` 的 Makefile，`make ARCH=… run`；死循环用 `while(1)`，NPC 上配合小的 `CYCLES`。不需要改仓库。（§8）
</details>

<details><summary>H7. 本文发现了哪些问题？你会怎么修？</summary>

.d 被覆盖导致 `mainargs`/头文件改动不重编（修包装脚本的 `-MF/-MT`）；默认 CYCLES 太小（调大或按测试配置）；`edata` 不可靠（链接脚本补 `*(.data*)`）；NEMU 缺 5 条指令（补 INSTPAT）；`sim_exit` 依赖调度顺序（DPI 传参）；`WAVE=0` 仍记录波形（加开关）。（§10）
</details>

<details><summary>H8. 如果 NPC 和 NEMU 的结果不一致，最可能的三个原因？</summary>

① NPC 某条指令实现错误（如符号扩展、字节通道、jalr 最低位）；② minirv 改写在某个边界情况下错误；③ 程序依赖了未初始化内存（NEMU 随机、NPC 为 0）或其他平台差异。（§7、§11）
</details>

<details><summary>H9. 如何证明 dummy 在 NPC 上确实执行了你认为的那 19 条指令？</summary>

打开波形看每拍的 `pc` 和 `inst`；或者对照 `.txt` 逐条推演寄存器变化，与 `[STATE]` 的最终值（x1、x2、x10）比较。还有一个独立证据：把同一个 `dummy-minirv-npc.bin` 交给 NEMU 执行，NEMU 统计的指令数也是 19，停在同一个 PC 0x80000020。（§4.12、§7.1）
</details>

<details><summary>H10. NPC 有没有单元测试？</summary>

有，`npc/tests/` 下三个 Python 脚本：`test_am_runtime.py` 在临时目录里用真实的 AM 构建 dummy、`return 1`、死循环三个程序，检查 NPC 分别给出 PASS、FAIL、TIMEOUT；`test_minirv.py` 在 v3 上跑一组 `.hex` 程序，检查周期数、寄存器、`halt_pc`、`pc == halt + 4`，并确认切换 HEX 不会触发重新编译；`test_hex_selection.py` 检查 `make sim` 对不同模块和镜像的选择以及波形输出。（§13）
</details>

### I. 性能与取舍

<details><summary>I1. 为什么 NPC 上的程序比 NEMU 慢这么多？分成两部分说。</summary>

① 指令数膨胀：minirv 没有比较、移位、逻辑和乘除，prime 膨胀 256×；② 仿真本身：Verilator 模型每拍要 eval 两次并写 FST 波形，实测约 13.5 万拍/秒。（§7、§10.7）
</details>

<details><summary>I2. 如果要让 NPC 跑得更快，按收益排序你会做什么？</summary>

① 在硬件上实现完整 RV32I（消除改写，收益最大）；② 关闭或按需开启波形；③ 加 M 扩展；④ Verilator 加 `-O3`、`--x-assign fast` 等，或多线程。（§7、§10.7）
</details>

<details><summary>I3. 为什么 NEMU 选择解释执行而不是 JIT？</summary>

教学和参考模型优先简单、可调试、易于与 RTL 对比；解释器每条指令边界清晰，itrace、监视点、DiffTest 都容易实现。JIT 快但复杂，难以逐条检查状态。（§5.6）
</details>

<details><summary>I4. 为什么 `.bin` 格式比 ELF 更适合硬件仿真？有什么缺点？</summary>

平坦、不需要解析，直接对应存储内容；缺点是丢失符号与段信息，地址空洞会被填充，需要额外传 halt 地址等元数据。（§9）
</details>

<details><summary>I5. 为什么用 Python 脚本做 .bin → .hex，而不是在 Makefile 里用 shell 或在 RTL 里读二进制？</summary>

Python 容易做严格校验（ELF 头、入口、大小、halt 符号）并给出清晰错误；shell 处理字节序和补齐比较繁琐；RTL 里 `$fread` 要自己处理字节序和尾部，也不利于复用。（§4.8）
</details>

<details><summary>I6. 512 KiB 的存储对 minirv 程序意味着什么？</summary>

代码、只读数据（含 288 KiB 的 LUT）、数据、栈、堆全在里面；prime 镜像已占 57%，留给堆的空间很少，大程序可能放不下。（§6）
</details>

### J. 延伸与开放题

<details><summary>J1. 把 NPC 从单周期改成五级流水线，AM 和测试流程需要改吗？</summary>

AM 不需要改，五条约定不变。测试平台要改：ebreak 要在提交（写回）阶段才算结束，否则流水线里更早的指令还没完成；`[STATE]` 和 halt PC 的取值也要取自提交阶段。还要处理数据冒险、控制冒险。

</details>

<details><summary>J2. 如果 NPC 加上 cache，ebreak 结束时内存里的值一定是最新的吗？</summary>

不一定。写回式 cache 中的数据可能还没写回主存；如果判定依赖内存内容，需要在结束前刷 cache，或者让测试平台从 cache 读。当前判定只看寄存器，不受影响。
</details>

<details><summary>J3. CTE 要求 NPC 支持什么？minirv 的改写方案和它有什么冲突？</summary>

需要 CSR（mtvec、mepc、mcause、mstatus）、`ecall`、`mret` 和异常进入/返回逻辑。冲突：宏使用 `sp` 下方的栈空间和 tp/gp，异常处理压栈会破坏它们；所以做 CTE 前应先让硬件实现完整的 RV32I。
</details>

<details><summary>J4. 现在两个平台都没有串口，测试怎么知道 `printf` 对不对？</summary>

目前不知道。`hello-str` 一类测试用 `sprintf` 写进缓冲区再比较字符串，不依赖输出。真正的输出要等 IOE/串口实现之后。
</details>

<details><summary>J5. 如何把这套流程搬到 FPGA 上？</summary>

存储改成 BRAM，用 `$readmemh` 或 `.coe/.mem` 文件初始化；ebreak 结束和 DPI-C 不可综合，改成写 GPIO/LED 或内存映射的「测试结束」寄存器；复位 PC 改为参数或常量；结果通过 UART 或 LED 输出。
</details>

<details><summary>J6. DiffTest 要求 DUT 和 REF 的初始状态一致，这里有哪些差异需要处理？</summary>

内存初值（NEMU 随机、NPC 为 0）、寄存器初值、复位 PC、镜像装载位置；DiffTest 初始化时要把 DUT 的内存和寄存器拷给 REF。另外 NEMU 必须支持 minirv 程序使用的所有指令（它支持），且两边对 ebreak 的处理要一致。
</details>

<details><summary>J7. 如果面试官问「这里面你自己写了什么」，怎么回答？</summary>

按事实说，并以 `git log` 为准（下面是从提交记录里看到的，请按你的实际情况调整）：v1→v3 的 RTL（单周期、8 条指令、DPI-C 结束、halt 检查）、`main_sim.cpp` 的测试平台与判定、`run_am.py`/`run_image.py` 的镜像转换与校验、AM 的 minirv-npc `run` 目标与 `halt`、NEMU 的指令实现与批处理模式、klib 的字符串函数。框架部分（AM Makefile、minirv-gcc、NEMU 框架）来自课程，要能讲清它们的原理和你发现的问题。
</details>

<details><summary>J8. 这套架构最大的局限是什么？</summary>

① 平台与程序只靠约定，没有协议版本或校验，约定一变两边都要改；② minirv 方案性能差、限制多（tp/gp/栈、无中断）；③ NPC 的结果判定依赖仿真器调度细节；④ 构建依赖追踪有漏洞（§10.1）；⑤ 没有输出设备，调试只能靠波形和寄存器快照。
</details>

<details><summary>J9. 用一张图向面试官讲清楚整个流程，你会画哪几个框？</summary>

左：dummy.c → klib → AM API → ARCH 实现（start.S/trm.c）；中：.elf → .bin（→ .hex + halt）；右：NEMU（fread、取指译码执行、ebreak→NEMUTRAP）和 NPC（$readmemh、单周期、ebreak→DPI-C）；底：五条约定和退出码回传。即本文图 1。
</details>

<details><summary>J10. 两小时的面试里，最可能被追问到底的三个点？</summary>

① ebreak 那一拍的时序与 DPI-C（§4.10.4）；② minirv 如何用 8 条指令实现分支和逻辑运算（§4.4）；③ 链接脚本、入口地址、.bss 清零与镜像格式（§4.6、§4.7、§6）。每个点都要能从「为什么」讲到「具体在哪一行代码」，并给出实测证据。
</details>
