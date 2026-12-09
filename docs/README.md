# 运行指南：想跑一个测试，该在哪个目录运行什么

> 这份文档回答一个问题：**我要跑某个程序或测试，应该 `cd` 到哪里、敲什么命令、结果怎么看。**
> 原理性的内容见各子项目文档（文末「相关文档」）。
> 文中标注的「当前状态」是 2026-12-09 在本机实测的结果。

---

## 1. 先建立一个整体印象

这个仓库里有四类东西，关系如下：

```
  am-kernels/            要运行的程序：hello、cpu-tests、am-tests、benchmarks ……
      │  编译时用 ARCH=… 选择目标平台
      ▼
  abstract-machine/      AM：把程序和对应平台的运行时（启动代码、putch、halt、IOE）链接成镜像
      │
      ├─ ARCH=native        → 直接生成一个 Linux 可执行文件，在本机运行
      ├─ ARCH=riscv32-nemu  → 生成 .bin 镜像，交给 nemu/ 的模拟器运行
      └─ ARCH=minirv-npc    → 生成 .bin 镜像，交给 npc/ 的 Verilator 仿真运行
```

- **NEMU**（`nemu/`）：用 C 写的指令集模拟器，相当于"软件实现的 CPU"。
- **NPC**（`npc/`）：你用 Verilog 写的处理器，用 Verilator 仿真。
- **native**：不模拟任何 CPU，程序直接作为 Linux 进程运行，用来确认"程序本身没写错"。

### 唯一需要记住的规则

> **在程序所在的目录里，运行 `make ARCH=<平台> run`。**

不需要先去 `nemu/` 或 `npc/` 手动编译：`run` 会自动检查并在需要时重新编译 AM、klib 和 NEMU，
然后启动模拟器或仿真。

---

## 2. 环境变量（已经配好）

三个环境变量已写在 `~/.bashrc` 里，新开的终端会自动生效：

```bash
echo $AM_HOME    # /home/marauders/Project/ysyx-workbench/abstract-machine
echo $NEMU_HOME  # /home/marauders/Project/ysyx-workbench/nemu
echo $NPC_HOME   # /home/marauders/Project/ysyx-workbench/npc
```

如果哪个是空的，执行 `source ~/.bashrc` 或重新打开终端。

---

## 3. ARCH 选哪个

| `ARCH=` | 运行在哪里 | `run` 可用？ | 什么时候用 |
|---|---|---|---|
| `native` | 本机 Linux 进程 | ✅ | 先确认程序和 klib 逻辑正确，排除模拟器的问题 |
| `riscv32-nemu` | NEMU 模拟器 | ✅ | PA 的主要平台，调试指令和设备 |
| `minirv-npc` | NPC（v3，8 条指令） | ✅ | 在你自己的 CPU 上跑 |
| `riscv32e-npc` | NPC | ❌ 只能编译 | 只有 `minirv-npc` 定义了 `run` |
| 其他（`riscv64-nemu`、`x86-nemu` …） | — | — | 与当前 NEMU 配置（riscv32）不符，不要用 |

不想每次都输入 ARCH，可以执行 `export ARCH=riscv32-nemu`，之后直接 `make run`。

---

## 4. 速查表

所有目录都相对仓库根目录 `~/Project/ysyx-workbench`。

| 我想跑 | `cd` 到 | 命令 | 当前状态 |
|---|---|---|---|
| hello | `am-kernels/kernels/hello` | `make ARCH=riscv32-nemu run` | ✅ |
| 全部 cpu-tests | `am-kernels/tests/cpu-tests` | `make ARCH=riscv32-nemu run` | ✅ 35/35 PASS |
| 单个 cpu-test | `am-kernels/tests/cpu-tests` | `make ARCH=riscv32-nemu ALL=add run` | ✅ |
| cpu-tests 在 NPC 上 | `am-kernels/tests/cpu-tests` | `make ARCH=minirv-npc ALL=dummy run` | ✅ dummy PASS |
| alu-tests | `am-kernels/tests/alu-tests` | `mkdir -p build && make ARCH=riscv32-nemu run` | ✅（需先建 `build/`） |
| am-tests | `am-kernels/tests/am-tests` | `make ARCH=riscv32-nemu run mainargs=h` | ✅ `h`；其他见 §5.4 |
| riscv-tests | `am-kernels/tests/riscv-tests` | `make ARCH=riscv32-nemu run` | ⚠️ 36/46 PASS |
| coremark | `am-kernels/benchmarks/coremark` | `make ARCH=riscv32-nemu run` | ❌ ABORT（缺指令） |
| dhrystone | `am-kernels/benchmarks/dhrystone` | `make ARCH=riscv32-nemu run` | ❌ ABORT（缺指令） |
| microbench | `am-kernels/benchmarks/microbench` | `make ARCH=riscv32-nemu run mainargs=test` | ❌ 缺 C++ 交叉编译器 |
| 任意程序在本机跑 | 程序目录 | `make ARCH=native run` | ✅ |
| NEMU 本身（内置镜像） | `nemu` | `make run` | ✅ |
| NPC 跑 hex 文件 | `npc` | `make MODULENAME=ysyx_v3_TopProc_minirv HEX=hex/program_lw.hex sim` | 见 [npc/README.md](../npc/README.md) |

失败原因和修复方法见 [§9 当前状态与常见报错](#9-当前状态与常见报错)。

---

## 5. 各类测试详解

### 5.1 单个程序：hello

```bash
cd am-kernels/kernels/hello
make ARCH=riscv32-nemu run                  # 在 NEMU 上
make ARCH=riscv32-nemu run mainargs=ysyx    # 给 main(const char *args) 传参数
make ARCH=native run                        # 在本机直接运行
```

预期输出（夹在 NEMU 的蓝色日志中间）：

```
Hello, AbstractMachine!
mainargs = ''.
...
nemu: HIT GOOD TRAP at pc = 0x800000b0
```

- `HIT GOOD TRAP`：`main` 返回 0，程序正常结束。
- `HIT BAD TRAP`：`main` 返回非 0，或者程序调用了 `halt(1)`（比如 `assert`、`panic`）。
- `ABORT`：NEMU 遇到了未实现的指令或非法访存，见 §8。

程序的输出走 stderr，会立即显示；NEMU 的日志走 stdout，会被缓冲。所以程序输出常常出现在日志**前面**，这是正常的。

`kernels/` 下的其他程序（`snake`、`typing-game`、`slider`、`bad-apple`、`litenes` 等）用法相同，但大多需要键盘、时钟、VGA，要等 IOE 实现后才能在 NEMU 上运行。可以先用 `ARCH=native` 看效果。

### 5.2 cpu-tests：指令正确性的主力测试

```bash
cd am-kernels/tests/cpu-tests
make ARCH=riscv32-nemu run              # 跑 tests/ 下全部 35 个
make ARCH=riscv32-nemu ALL=add run      # 只跑一个，名字就是 tests/add.c 去掉 .c
make ARCH=minirv-npc ALL=dummy run      # 在 NPC 上跑
```

结果汇总在最后：

```
[           add] PASS
[         dummy] PASS
[      goldbach] ***FAIL***
```

某个测试失败时，单独用 `ALL=<名字>` 再跑一次，就能看到完整的 NEMU 输出和出错的 pc。

### 5.3 alu-tests：所有整数类型的运算

```bash
cd am-kernels/tests/alu-tests
mkdir -p build                 # 这个 Makefile 不会自己创建 build/，第一次运行前必须执行
make ARCH=riscv32-nemu run
```

它先在本机编译运行 `gen_alu_test.c`，生成 `build/alu_test.c`（约 4000 个测试），再把这个文件编译到 NEMU 上运行。
**全部通过时什么都不输出**，只有 `HIT GOOD TRAP`。出错时会打印：

```
line 123: signed int: -2147483648  -  -1  ==  -2147483647 =>  FAIL (...)
```

### 5.4 am-tests：AM 各模块（IOE、CTE …）的测试

用 `mainargs` 选择子测试：

```bash
cd am-kernels/tests/am-tests
make ARCH=riscv32-nemu run mainargs=H   # 列出所有子测试
make ARCH=riscv32-nemu run mainargs=h   # hello
```

| `mainargs` | 测试内容 | 依赖 | 当前状态 |
|---|---|---|---|
| `h` | hello | 串口 | ✅ |
| `t` | 实时时钟 | 时钟（IOE） | ❌ 不会结束：`__am_timer_uptime` 还返回 0，按 `Ctrl+C` 退出 |
| `d` | 扫描设备 | IOE | 待 IOE 实现 |
| `k` | 键盘 | 键盘（IOE） | 待 IOE 实现 |
| `v` | 显示 | VGA（IOE） | 待 IOE 实现；NEMU 的 `vga_update_screen` 也还是 TODO |
| `a` | 声卡 | 声卡（IOE） | 待 IOE 实现 |
| `i` | 中断 / yield | CTE | PA3 |
| `m`、`p` | 多处理器、x86 虚存 | MPE / VME | 与当前平台无关 |

### 5.5 riscv-tests：官方逐指令测试

```bash
cd am-kernels/tests/riscv-tests
make ARCH=riscv32-nemu run                 # rv32ui + rv32um，共 46 项
make ARCH=riscv32-nemu ALL=addi run        # 只跑一条指令的测试
make ARCH=riscv32-nemu TEST_ISA=i run      # 只跑基础整数指令，不含乘除
```

这是检查"每条指令是否实现正确"最直接的方法。和 cpu-tests 不同，只要有一项 FAIL，整个 `make` 的返回值就不为 0。

### 5.6 benchmarks：性能测试

```bash
cd am-kernels/benchmarks/coremark  && make ARCH=riscv32-nemu run
cd am-kernels/benchmarks/dhrystone && make ARCH=riscv32-nemu run
cd am-kernels/benchmarks/microbench && make ARCH=riscv32-nemu run mainargs=test   # test / train / ref 三种规模
```

这三个程序会用到更多指令和更完整的 `printf`，适合在 cpu-tests、riscv-tests 都通过之后再跑。

---

## 6. 直接运行 NEMU 或 NPC

### 6.1 NEMU（在 `nemu/` 目录）

```bash
cd nemu
make menuconfig        # 修改配置（打开 Devices、DiffTest、trace 等）
make                   # 编译 → build/riscv32-nemu-interpreter
make run               # 运行内置的小镜像，进入 sdb 调试器 (nemu)
make run IMG=/path/to/xxx-riscv32-nemu.bin   # 运行指定镜像
make gdb               # 用 gdb 调试 NEMU 本身
```

- 改了 `make menuconfig` 以后，建议先 `make clean` 再 `make`。`make clean` 只删除 `build/`，不会删除配置。
- **不要用 `make distclean`**：它会把 `.config` 也删掉。
- 每次 `make run` 时，框架会自动往 `tracer-ysyx` 分支提交一次记录。这是一生一芯的追踪机制，是正常行为。

### 6.2 NPC（在 `npc/` 目录）

```bash
cd npc
make MODULENAME=ysyx_v3_TopProc_minirv HEX=hex/program_lw.hex sim WAVE=0
```

处理器版本、hex 文件和参数的说明见 [npc/README.md](../npc/README.md)。用 AM 程序跑 NPC 时，在程序目录用 `ARCH=minirv-npc` 即可（§5.2），不需要来这里。

---

## 7. 编译产物在哪里

以 hello 为例，`make ARCH=riscv32-nemu run` 之后：

```
am-kernels/kernels/hello/build/
├── hello-riscv32-nemu.elf   带符号的 ELF，可以用 nm、objdump 查看
├── hello-riscv32-nemu.bin   纯二进制镜像，NEMU 和 NPC 加载的就是它
├── hello-riscv32-nemu.txt   反汇编，ABORT 时用 pc 在这里查是哪条指令
├── nemu-log.txt             NEMU 日志（开启 ITRACE 时包含指令 trace）
└── riscv32-nemu/            .o 中间文件
```

`ARCH=native` 生成的是 `build/hello-native`，可以直接 `./build/hello-native` 运行。

---

## 8. 调试技巧

### 8.1 不要让 NEMU 一口气跑完，进入 sdb 单步

AM 默认给 NEMU 加了 `-b`（批处理模式），所以会直接运行到结束。在命令行把 `NEMUFLAGS` 清空，就会停在 `(nemu)` 提示符：

```bash
make ARCH=riscv32-nemu run NEMUFLAGS=                              # 去掉 -b，同时去掉日志路径
make ARCH=riscv32-nemu run NEMUFLAGS="-l build/nemu-log.txt"       # 只去掉 -b，保留日志
```

然后可以使用 `si`、`info r`、`x`、`w`、`c` 等命令。

### 8.2 看到 `ABORT at pc = 0x...` 时

```bash
grep '800009e8:' build/*-riscv32-nemu.txt
# 800009e8:  0017e793   ori  a5,a5,1     ← 这条指令 NEMU 还没实现
```

在 `nemu/src/isa/riscv32/inst.c` 里补上对应的 `INSTPAT` 即可。

### 8.3 先用 native 排除程序本身的问题

同一个程序，`ARCH=native` 能跑通而 `ARCH=riscv32-nemu` 不行，问题就在 NEMU（指令或设备）这一侧；
两边都不行，问题在程序或 klib。

### 8.4 编辑器里的红色报错

NEMU 的 clangd 报错（`unknown type name` 等）是因为缺少编译参数，执行一次即可：

```bash
python3 $NEMU_HOME/scripts/gen-compile-commands.py
```

然后在 VSCode 里运行 `clangd: Restart language server`。修改 `make menuconfig` 后要重新生成。

---

## 9. 当前状态与常见报错

### 9.1 NEMU 还缺的指令

riscv-tests 中 FAIL 的 10 项是：`lb`、`ori`、`sb`、`slti`、`div`、`divu`、`mulhsu`、`mulhu`、`rem`、`remu`。原因分两类：

- `inst.c` 里**还没有**的指令：`lb`、`ori`、`slti`、`mulhsu`、`mulhu`。coremark、dhrystone 的 ABORT 也是因为这些指令。
- 已经实现但**结果不对**的：`div`、`divu`、`rem`、`remu`。现在直接用 C 的 `/`、`%` 计算，没有处理 RISC-V 规范要求的两种边界情况：
  除数为 0（商应为全 1，余数应为被除数）、`INT_MIN / -1`（商应为 `INT_MIN`，余数应为 0）。
- `sb` 本身没问题：它的测试用 `lb` 读回结果，补上 `lb` 后就会通过。

### 9.2 klib 的 printf 只支持 `%d` 和 `%s`

当前 `abstract-machine/klib/src/stdio.c` 的 `printf` 只够 alu-tests 使用。遇到 `%x`、`%5d`、`%ld` 等格式时会停止输出。
`vsprintf`、`snprintf`、`vsnprintf` 还是 `panic("Not implemented")`。

### 9.3 常见报错对照

| 报错 | 原因 | 解决 |
|---|---|---|
| `Expected $ARCH in {...}, Got ""` | 没写 `ARCH=` | 加上 `ARCH=riscv32-nemu` |
| `No rule to make target 'run'` | 不在程序目录 | `cd` 到程序目录（有 `Makefile` 且包含 `$(AM_HOME)/Makefile` 的地方） |
| `Nothing to be done for 'run'` | `ARCH=riscv32e-npc` 没有 `run` 目标 | NPC 用 `ARCH=minirv-npc` |
| `cannot open output file build/gen_alu_test` | alu-tests 没有 `build/` | `mkdir -p build` |
| `riscv64-linux-gnu-g++: No such file or directory` | microbench 有 C++ 源文件 | `sudo apt install g++-riscv64-linux-gnu` |
| `ABORT at pc = ...` | NEMU 未实现的指令 | 见 §8.2 |
| `address = 0xa00003f8 is out of bound` | NEMU 没打开 Devices | `cd nemu && make menuconfig` 打开 Devices，再 `make clean && make` |
| `SDL2/SDL.h: No such file or directory` | 没装 SDL2 | `sudo apt install libsdl2-dev`（本机已装） |
| `AM Panic: Not implemented` | 调用了 klib 中未实现的函数 | 在 `abstract-machine/klib/src/` 中实现它 |
| 程序卡住不结束 | 等待未实现的设备（如时钟恒为 0） | `Ctrl+C`，检查 `am/src/platform/nemu/ioe/` |

---

## 10. 清理

```bash
make clean                                  # 仓库根目录：清理 NPC、AM、cpu-tests、riscv-tests（不包括 NEMU）
make clean                                  # 在某个程序目录：只清理这个程序的 build/
make -C nemu clean                          # 清理 NEMU 的编译结果，保留 .config
```

一般不需要手动清理：改了 AM、klib 或 NEMU 的源码，下次 `run` 时会自动重新编译。

---

## 相关文档

| 文档 | 内容 |
|---|---|
| [abstract-machine/docs/README.md](../abstract-machine/docs/README.md) | AM 的分层架构、ARCH 机制、TRM/IOE/CTE/VME/MPE |
| [abstract-machine/docs/deep-dive-am-nemu-npc.md](../abstract-machine/docs/deep-dive-am-nemu-npc.md) | 一条 `make … run` 命令背后的每一步 |
| [nemu/docs/README.md](../nemu/docs/README.md) | NEMU 架构、函数调用图 |
| [npc/README.md](../npc/README.md) | NPC 处理器版本、hex 文件和仿真参数 |
