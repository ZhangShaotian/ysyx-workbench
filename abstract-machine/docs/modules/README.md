# AM 模块详解：klib、TRM / IOE / CTE / VME / MPE 与 NEMU、NPC 的交互

> 文档版本 rev 1 · 2026-12-06 · 基于当前仓库代码（abstract-machine、nemu、npc）
>
> 上一级文档 [`../README.md`](../README.md) 讲的是 AM 的整体结构、构建流程和 minirv-gcc；
> 本目录按 AM 的五个模块逐个拆开，讲清楚 **每个模块里 klib、AM、NEMU、NPC 各自负责什么、怎么配合**，
> 方便在逐步实现 AM 的过程中对照阅读。

| 文档 | 模块 | 对应阶段 | 当前状态 |
|---|---|---|---|
| [1-TRM.md](1-TRM.md) | TRM 图灵机：启动、堆、输出字符、结束 | PA2 · D4 | NEMU / NPC 都能跑通 cpu-tests；NPC 的 `putch` 为空 |
| [2-IOE.md](2-IOE.md) | IOE 输入输出：时钟、键盘、VGA、声卡、磁盘 | PA2 末 · D5 | 分发框架已给出，设备函数待实现；NEMU 设备未打开 |
| [3-CTE.md](3-CTE.md) | CTE 上下文扩展：异常、系统调用、上下文切换 | PA3 | trap.S 已给出；NEMU 缺 CSR 和 ecall/mret |
| [4-VME.md](4-VME.md) | VME 虚拟内存：分页、地址空间 | PA4 | `vme_init` 已给出；`map` / `ucontext` 和 NEMU MMU 待实现 |
| [5-MPE.md](5-MPE.md) | MPE 多处理器 | 不涉及 | 只需了解 |

---

## 1. 一张图看全局

![AM 五个模块总览](../images/am-modules-overview.svg)

图中每一列是一个模块，从上往下依次是：

1. **程序 + klib**：上层怎么用这个模块；
2. **AM API**：`am/include/am.h` 中声明的函数，所有架构都一样；
3. **AM 实现**：`ARCH=riscv32-nemu` 时被编译进来的源文件；
4. **ISA 层约定**：软件和硬件之间约定好的东西，例如某条指令、某个设备地址、某个 CSR、页表格式；
5. **NEMU 侧**：模拟器要实现什么，AM 才能工作；
6. **NPC 侧**：当前 `minirv-npc` 的情况。

底色：绿色表示已经能工作，橙色表示需要你实现或补全，灰色虚线表示当前平台不支持或不涉及。

---

## 2. 最关键的一句话：四方之间靠「约定」而不是「函数调用」交互

```
   程序 (am-kernels)        ← 只调用 klib 和 AM API
        │  函数调用
   klib (klib/src/*.c)      ← 与架构无关；只调用 AM API，不碰硬件
        │  函数调用
   AM   (am/src/...)        ← 与架构相关；把 API 翻译成「指令 + 地址」
        │  ─────────────────  这里没有函数调用，只有 ISA 层约定
   NEMU / NPC               ← 执行指令；根据地址决定访问内存还是设备
```

AM 编译出来的只是一段 RISC-V 机器码，它**不知道**自己跑在 NEMU 还是 NPC 上，也**不可能**调用 NEMU 的 C 函数。两边能配合，靠的是事先约定好的几样东西：

| 约定 | 例子 | AM 一侧 | NEMU 一侧 | NPC 一侧 |
|---|---|---|---|---|
| 程序从哪里开始 | 入口地址 `0x80000000` | `linker.ld` 把 `_start` 放在最前面 | `RESET_VECTOR` = `CONFIG_MBASE` + 偏移 | 复位 PC，`+base=` |
| 怎么结束 | `ebreak`，结束码在 `a0` | `halt()` | `inst.c` 中的 `NEMUTRAP` | RTL 检测 ebreak，调用 DPI-C `sim_exit()` |
| 怎么访问设备 | 设备寄存器地址（MMIO） | `nemu.h` 中的 `SERIAL_PORT` 等 | `add_mmio_map()` 注册同样的地址 | LSU 地址译码（待设计） |
| 怎么进入异常 | `ecall` / `mret` / CSR | `cte.c`、`trap.S` | `isa_raise_intr()`、CSR 指令 | 实现 Zicsr（之后的阶段） |
| 怎么翻译地址 | `satp` + Sv32 页表格式 | `vme.c` 负责建表 | `isa_mmu_translate()` 负责查表 | 不在当前阶段 |

所以，**实现一个 AM 模块，几乎总是「AM 一侧写软件 + 平台一侧实现对应硬件」两件事一起做**：

- 只写了 AM 的 `__am_timer_uptime()`，NEMU 没打开设备 → 访问设备地址时 NEMU 报 `out of bound`；
- 只在 NEMU 里实现了 `ecall`，AM 的 `Context` 顺序不对 → 陷入后寄存器全乱。

各模块文档的第 4、5 节分别从 NEMU 和 NPC 的角度讲这件事。

---

## 3. klib：架构无关的运行库

### 3.1 klib 在哪一层

klib（kernel library）实现了一个很小的 libc。它**只用 AM API**，所以同一份 `klib/src/*.c` 在 riscv32-nemu、minirv-npc 等架构上都能直接编译使用。

```
klib/
├── include/
│   ├── klib.h          # 声明：string.h / stdlib.h / stdio.h 的子集 + assert
│   └── klib-macros.h   # 宏：panic、putstr、io_read、io_write、RANGE、LENGTH、ROUNDUP…
└── src/
    ├── string.c        # memset memcpy memmove memcmp strlen strcpy strncpy strcat strcmp strncmp
    ├── stdio.c         # printf sprintf snprintf vsprintf vsnprintf
    ├── stdlib.c        # rand srand abs atoi malloc free
    ├── int64.c         # __divdi3 __moddi3 __udivmoddi4…：64 位除法等编译器运行时函数
    └── cpp.c           # C++ 程序需要的几个空桩（__cxa_guard_acquire 等）
```

注意 `string.c`、`stdio.c`、`stdlib.c` 都包在
`#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)` 里。也就是说，`ARCH=native` 时默认用的是主机的 glibc，而不是你的 klib。如果想在 native 上测试自己的 klib，要打开 `klib.h` 中注释掉的 `#define __NATIVE_USE_KLIB__`。

### 3.2 klib 依赖哪个 AM 模块

| klib 中的功能 | 依赖的 AM API | 所在模块 |
|---|---|---|
| `printf`：格式化后逐字符输出 | `putch()` | TRM |
| `malloc` / `free`：在堆区里分配 | `heap`（`[heap.start, heap.end)`） | TRM |
| `panic()`（klib-macros.h） | `putch()`（经 `putstr`）+ `halt(1)` | TRM |
| `assert()`（klib.h） | `printf()` + `halt(1)` | TRM |
| `io_read()` / `io_write()` 宏 | `ioe_read()` / `ioe_write()` | IOE |
| string 函数、`sprintf`、`rand`、`atoi` | 不依赖任何 AM API，纯计算 | — |

可以看出 **klib 只依赖 TRM 和 IOE**。CTE、VME、MPE 是给操作系统用的，klib 不涉及。

### 3.3 当前实现情况

| 函数 | 状态 | 谁会用到 |
|---|---|---|
| `strcpy` `strcat` `strcmp` `memset` `memcmp` | ✅ 已实现 | cpu-tests `string` |
| `sprintf`（支持 `%s` `%d`） | ✅ 已实现 | cpu-tests `hello-str` |
| `rand` `srand` `abs` `atoi` | ✅ 框架给出 | — |
| `strlen` `strncpy` `strncmp` `memmove` `memcpy` | ❌ `panic("Not implemented")` | gcc 生成的结构体拷贝会调用 `memcpy`；后续大量程序 |
| `printf` `vsprintf` `snprintf` `vsnprintf` | ❌ `panic` | am-tests、benchmark、所有要打印的程序 |
| `malloc` | ❌ `panic` | 需要动态内存的程序；PA3 的 Nanos-lite |

建议：把格式化逻辑集中写在 `vsnprintf` 里，其余四个函数都只是包一层；`printf` 先格式化到一个缓冲区，再逐个 `putch`。am-tests 的 rtc 测试用了 `%02d`，所以之后还需要支持宽度和补零。

---

## 4. 各模块在不同 ARCH 下用的是哪些文件

`ARCH` 决定了每个模块编译进来的是哪个实现（见 `scripts/*.mk` 中的 `AM_SRCS`）：

| 模块 | `riscv32-nemu` | `minirv-npc` / `riscv32e-npc` | `native` |
|---|---|---|---|
| 启动 | `riscv/nemu/start.S` | `riscv/npc/start.S` | 主机的 `main()` |
| TRM | `platform/nemu/trm.c` | `riscv/npc/trm.c` | `native/trm.c` |
| IOE | `platform/nemu/ioe/*.c` | `riscv/npc/ioe.c` `timer.c` `input.c` | `native/ioe/*.c`（SDL） |
| CTE | `riscv/nemu/cte.c` `trap.S` | `riscv/npc/cte.c` `trap.S` | `native/cte.c`（用信号模拟） |
| VME | `riscv/nemu/vme.c` | `platform/dummy/vme.c`（空） | `native/vme.c`（用 mmap 模拟） |
| MPE | `platform/nemu/mpe.c` | `platform/dummy/mpe.c`（空） | `native/mpe.c`（用进程模拟多核） |
| 额外 | — | `riscv/npc/libgcc/*`（软件乘除） | — |

`riscv/npc/vme.c` 和 `riscv/npc/mpe.c` 虽然存在，但 `scripts/platform/npc.mk` 选的是 `platform/dummy/` 下的版本。

`native` 的实现是在 Linux 进程里「假装」成一台机器，**适合先在 native 上验证程序和 klib 是否正确**，再到 NEMU / NPC 上排查硬件问题。

---

## 5. 建议的实现顺序与验证方法

| 步骤 | 内容 | 验证 |
|---|---|---|
| 1 | TRM + klib 的 string / sprintf | `cpu-tests`：`make ARCH=riscv32-nemu run`、`make ARCH=minirv-npc run` |
| 2 | klib 的 `printf`，NEMU 打开 `CONFIG_DEVICE`（串口） | `am-tests`：`make ARCH=riscv32-nemu run mainargs=h` 能打印 Hello |
| 3 | IOE：时钟 → 键盘 → VGA →（声卡） | `am-tests` 的 `mainargs=t` / `k` / `v` / `a`；`benchmarks/microbench` |
| 4 | NPC 的串口、时钟（D5） | 在 NPC 上跑 `mainargs=h`、`t` |
| 5 | CTE：NEMU 的 CSR / ecall / mret，AM 的 Context 和事件 | `am-tests` 的 `mainargs=i`；`kernels/yield-os` |
| 6 | VME：NEMU 的 MMU，AM 的 `map` / `ucontext` | PA4 的 Nanos-lite |

am-tests 的入口在 `am-kernels/tests/am-tests/src/main.c`，`mainargs` 的第一个字符决定跑哪个测试，并会自动调用对应的 `ioe_init()` / `cte_init()` / `vme_init()`：

```c
CASE('h', hello);
CASE('i', hello_intr, IOE, CTE(simple_trap));
CASE('d', devscan, IOE);
CASE('m', mp_print, MPE);
CASE('t', rtc_test, IOE);
CASE('k', keyboard_test, IOE);
CASE('v', video_test, IOE);
CASE('a', audio_test, IOE);
CASE('p', vm_test, CTE(vm_handler), VME(simple_pgalloc, simple_pgfree));  // 只支持 x86
```

---

## 6. 图片索引

| 图 | 内容 |
|---|---|
| [`am-modules-overview.svg`](../images/am-modules-overview.svg) | 五个模块 × 六个层次的总览矩阵 |
| [`am-trm-flow.svg`](../images/am-trm-flow.svg) | 内存布局、启动流程、`putch` / `halt` 在 NEMU 和 NPC 上的路径 |
| [`am-ioe-flow.svg`](../images/am-ioe-flow.svg) | 一次 `io_read` 从程序到 NEMU 设备回调的 10 个步骤、设备地址表 |
| [`am-cte-flow.svg`](../images/am-cte-flow.svg) | 一次 `yield()` 的 8 个步骤、栈上的 Context 布局 |
| [`am-vme-sv32.svg`](../images/am-vme-sv32.svg) | Sv32 两级页表翻译、AM 建表与 NEMU 查表的分工 |
| [`am-mpe.svg`](../images/am-mpe.svg) | 单核与多核平台上 MPE 的不同实现 |

SVG 是纯文本，可以直接编辑；每个文件开头的注释里有版本号，修改后请同步更新版本号和图中的日期。
