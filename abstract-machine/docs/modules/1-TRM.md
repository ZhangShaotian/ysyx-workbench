# TRM（Turing Machine）：最简单的运行时环境

> rev 1 · 2026-12-06 · 返回 [模块总览](README.md)

![TRM 流程](../images/am-trm-flow.svg)

## 1. TRM 解决什么问题

一个只做计算的程序要在裸机上运行，最少需要：

1. 程序被放在正确的内存位置，PC 指向第一条指令；
2. 一个可用的栈（C 函数调用要用）；
3. 一种结束运行、并告诉外界结果的方法。

再加上两个「几乎所有程序都想要」的东西：

4. 一块可以自由使用的内存（堆），给 `malloc` 用；
5. 输出一个字符的能力，给 `printf` 用。

TRM 就是这五件事。它是唯一一个**所有 AM 程序都必须依赖**的模块，cpu-tests 只用到了 TRM。

## 2. API

```c
// am/include/am.h
extern Area heap;                       // 堆区 [heap.start, heap.end)
void putch(char ch);                    // 输出一个字符
void halt(int code) __attribute__((__noreturn__));  // 结束运行，code 为结束码
```

另外还有一个**不在 am.h 里、但每个 TRM 都要实现**的内部入口 `_trm_init()`：由汇编的 `_start` 跳过来，负责调用 `main()`。

## 3. 代码结构（riscv32-nemu）

| 文件 | 作用 |
|---|---|
| `scripts/linker.ld` | 决定内存布局：代码从 `_pmem_start + _entry_offset`（即 `0x80000000`）开始，`entry` 节最先；然后是 .rodata / .data / .bss，接着 32 KiB 栈，最后是堆起点 `_heap_start` |
| `am/src/riscv/nemu/start.S` | `_start`：`s0 = 0`（帧指针清零，便于回溯），`sp = _stack_pointer`，`jal _trm_init` |
| `am/src/platform/nemu/trm.c` | `heap`、`putch`、`halt`、`_trm_init` 的实现 |
| `am/src/platform/nemu/include/nemu.h` | `nemu_trap()` 宏（各 ISA 不同）、设备地址、`PMEM_SIZE` |

### 3.1 内存布局

```
0x80000000 ┌──────────────┐ ← _start（entry 节，linker.ld 保证在最前）
           │ .text        │
           │ .rodata      │
           │ .data        │
           │ .bss         │
_stack_top ├──────────────┤ (4 KiB 对齐)
           │ 栈 32 KiB ↓  │
_stack_pointer = _heap_start ├──┤ ← sp 初值，也是堆的起点
           │ heap ↓↑      │ ← heap = RANGE(&_heap_start, PMEM_END)
PMEM_END   └──────────────┘   NEMU：0x80000000 + 128 MiB
                              minirv-npc：0x80000000 + 512 KiB（与 v3 NPC 的数据 RAM 一致）
```

- 栈向低地址增长，从 `_stack_pointer` 往下用；堆从 `_heap_start` 往上用，两者**不重叠**。
- 栈只有 32 KiB，没有任何溢出检查。递归太深会悄悄踩坏 .bss，这类 bug 很难查。
- `heap` 只是告诉你「这段内存可以用」，**怎么分配由 klib 的 `malloc` 自己管理**。

### 3.2 执行流程

```c
_start:                  // start.S
  mv  s0, zero
  la  sp, _stack_pointer
  jal _trm_init

void _trm_init() {       // trm.c
  int ret = main(mainargs);   // mainargs 来自 make ... mainargs=xxx，编译时用 -DMAINARGS 写死
  halt(ret);
}
```

`main` 的返回值就是结束码：返回 0 表示 GOOD TRAP，否则 BAD TRAP。

## 4. 与 klib 的关系

| klib 调用 | 用到的 TRM 功能 |
|---|---|
| `printf()` | 格式化后对每个字符调用 `putch()` |
| `malloc()` | 在 `heap` 中切出内存；最简单的实现是一个只增不减的指针 |
| `panic(s)`（klib-macros.h） | `putstr` → `putch` 输出信息，然后 `halt(1)` |
| `assert(cond)`（klib.h） | `printf` 输出文件名和行号，然后 `halt(1)` |

所以：

- **`putch` 不工作时，`panic` / `assert` 失败也看不到任何信息**，只会看到 BAD TRAP / FAIL。在 NPC 上就是这种情况（见第 6 节）。
- 如果 `printf` 本身还是 `panic("Not implemented")`，那么任何 `assert` 失败都会变成「`printf` 里 panic → 又调用 putch/halt」，结束码同样是 1。

## 5. NEMU 侧：TRM 在 NEMU 中怎么落地

### 5.1 halt：`ebreak` → `NEMUTRAP`

```c
// AM：platform/nemu/include/nemu.h（riscv）
#define nemu_trap(code) asm volatile("mv a0, %0; ebreak" : :"r"(code))

// NEMU：src/isa/riscv32/inst.c:115
INSTPAT("0000000 00001 00000 000 00000 11100 11", ebreak, N, NEMUTRAP(s->pc, R(10)));

// NEMU：include/cpu/cpu.h
#define NEMUTRAP(thispc, code) set_nemu_state(NEMU_END, thispc, code)
```

1. `set_nemu_state()`（`src/engine/interpreter/hostcall.c`）把状态设为 `NEMU_END`，记下 `halt_pc` 和 `halt_ret = a0`；
2. `cpu_exec()` 的循环发现状态不再是 `NEMU_RUNNING`，跳出循环；
3. `cpu_exec.c:135` 附近根据 `halt_ret` 打印 `HIT GOOD TRAP` 或 `HIT BAD TRAP`；
4. 批处理模式（`scripts/platform/nemu.mk` 中的 `NEMUFLAGS += -b`）下直接退出，不进入 sdb。

> 在真正的 RISC-V 上，`ebreak` 是「断点异常」，不会结束程序。
> 这里是 NEMU 和 AM **约定**把它当作结束程序的指令（讲义中叫 nemu_trap），这正是第 2 节讲的「约定」。

### 5.2 putch：一次 MMIO 写

```c
// AM：platform/nemu/trm.c
void putch(char ch) { outb(SERIAL_PORT, ch); }   // SERIAL_PORT = 0xa00003f8

// AM：riscv/riscv.h
static inline void outb(uintptr_t addr, uint8_t data) { *(volatile uint8_t *)addr = data; }
```

编译后就是一条 `sb` 指令。NEMU 执行它时：

1. `inst.c`：`sb` → `Mw(src1 + imm, 1, src2)` → `vaddr_write` → `paddr_write(0xa00003f8, 1, ch)`；
2. `memory/paddr.c`：`in_pmem()` 不成立 → 如果打开了 `CONFIG_DEVICE`，调用 `mmio_write()`；**否则 `out_of_bound()` 直接 panic**；
3. `device/io/mmio.c` → `map.c`：找到名为 `"serial"` 的映射，写入它的 `space`，然后调用回调；
4. `device/serial.c`：`serial_io_handler(offset = 0, ...)` → `putc(ch, stderr)`。

**当前状态**：`nemu/.config` 里 `# CONFIG_DEVICE is not set`，所以在 NEMU 上调用 `putch` 会报
`address = 0xa00003f8 is out of bound of pmem`。实现 `printf` 之前，要先在 `make menuconfig` 里打开
`Devices → Enable serial`。

## 6. NPC 侧：TRM 在 NPC 中怎么落地

### 6.1 halt：`ebreak` → DPI-C

```c
// AM：riscv/npc/trm.c
__attribute__((noinline)) void halt(int code) {
  register int a0 asm("a0") = code;      // 用寄存器变量保证 ebreak 时结束码就在 a0
  asm volatile("ebreak" : : "r"(a0) : "memory");
  while (1);
}
```

1. NPC 的 RTL（`ysyx_v3_TopProc_minirv.sv`）译码出 `ebreak`，调用 `import "DPI-C" function void sim_exit()`；
2. `npc/csrc/main_sim.cpp` 中的 `sim_exit()` 记下当时的 `debug_pc` 和 `debug_regs[10]`（a0），通知 Verilator 结束；
3. `scripts/run_am.py` 事先用 `nm` 从 ELF 里找到 `halt` 的地址，通过 `+halt=` 传给仿真程序；
4. 仿真结束后检查「停下的 PC 是否是 halt」且「a0 是否为 0」，输出 `[RESULT] PASS` / `FAIL`；超过 `+cycles` 还没停则 `TIMEOUT`。

`noinline` 的作用：保证 `halt` 是一个真实存在的函数，`nm` 才能找到它的地址。

### 6.2 putch：目前为空

```c
// AM：riscv/npc/trm.c
void putch(char ch) {
}
```

v3 NPC 的数据存储器（`lsu/ysyx_data_mem.sv`）只认 RAM 地址范围，越界访问直接 `$fatal`，还没有串口。
所以在 NPC 上 `printf`、`panic` 都不会有任何输出。这要等到 D5 给 NPC 加上设备后补齐，思路和 NEMU 一样：
`putch` 往约定好的串口地址写一个字节，LSU 根据地址把这次写操作交给串口（例如由 DPI-C 回调 `putchar`）。

### 6.3 minirv 的特殊之处

- `PMEM_SIZE` 是 512 KiB（`__ISA_MINIRV__` 时），因为 v3 NPC 的数据 RAM 只有这么大，堆也就只有几百 KiB；
- 程序经过 minirv-gcc 改写，指令数会膨胀很多，乘除法也是软件实现（`riscv/npc/libgcc/`），所以 `matrix-mul` 等测试需要 `CYCLES=100000000` 才能跑完。

## 7. 实现时的易错点

- **结束码必须在 `ebreak` 那一刻位于 `a0`**。用普通 C 写 `halt` 时，编译器可能把 `code` 放在别的寄存器里；NEMU 版用内联汇编 `mv a0, %0`，NPC 版用寄存器变量，都是为了这一点。
- `halt` 后面的 `while (1);` 不是多余的：`halt` 声明为 `noreturn`，如果平台没有正确停下来，至少不会跑飞到别的代码里。
- `_start` 中 `sp` 的初值来自链接脚本。如果改了 `linker.ld` 的栈大小，`heap.start` 会跟着变。
- `heap.end` 由 `PMEM_SIZE` 决定，**必须和平台真实的内存大小一致**，否则 `malloc` 会分配到不存在的内存上。这也是 minirv-npc 要单独定义 512 KiB 的原因。

## 8. 验证

```bash
cd am-kernels/tests/cpu-tests
make ARCH=riscv32-nemu run                     # NEMU：35 个测试应全部 PASS
make ARCH=minirv-npc run CYCLES=100000000      # NPC：同上
make ARCH=riscv32-nemu ALL=dummy run           # 只跑一个
```

打开 NEMU 串口之后（hello 只用 `putstr`，不需要 `printf`）：

```bash
cd am-kernels/tests/am-tests
make ARCH=riscv32-nemu run mainargs=h          # 应该打印 10 行 Hello, AM World @ riscv32
```
