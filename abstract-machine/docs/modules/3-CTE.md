# CTE（Context Extension）：上下文扩展

> rev 1 · 2026-12-06 · 返回 [模块总览](README.md)

![CTE 一次 yield 的往返](../images/am-cte-flow.svg)

## 1. CTE 解决什么问题

到 IOE 为止，程序始终在一条控制流里跑。操作系统还需要：

- **从程序「陷入」到操作系统**：系统调用、异常（非法指令、缺页）、中断（时钟、设备）；
- **保存和恢复程序的状态**：陷入时把所有寄存器存起来，处理完再原样恢复；
- **切换到另一个程序**：恢复的不是原来那个程序，而是另一个程序的状态，这就是上下文切换。

CTE 把这些抽象成两个概念：

- **Event（事件）**：发生了什么（yield、系统调用、缺页、时钟中断…）；
- **Context（上下文）**：被打断时程序的全部寄存器状态。

操作系统只需要注册一个函数 `Context *handler(Event ev, Context *c)`：输入「发生了什么」和「被打断时的状态」，返回「接下来要恢复哪个状态」。

## 2. API

```c
// am/include/am.h
bool     cte_init (Context *(*handler)(Event ev, Context *ctx));  // 注册事件处理函数
void     yield    (void);                                          // 主动触发一次 EVENT_YIELD
bool     ienabled (void);                                          // 中断是否打开
void     iset     (bool enable);                                   // 打开 / 关闭中断
Context *kcontext (Area kstack, void (*entry)(void *), void *arg);  // 在 kstack 上构造一个内核线程的初始上下文

typedef struct {
  enum { EVENT_NULL = 0, EVENT_YIELD, EVENT_SYSCALL, EVENT_PAGEFAULT, EVENT_ERROR,
         EVENT_IRQ_TIMER, EVENT_IRQ_IODEV } event;
  uintptr_t cause, ref;
  const char *msg;
} Event;
```

`Context` 的定义和架构有关，在 `am/include/arch/riscv.h`：

```c
struct Context {
  // TODO: fix the order of these members to match trap.S
  uintptr_t mepc, mcause, gpr[NR_REGS], mstatus;
  void *pdir;
};
#define GPR1 gpr[17] // a7（rv32e 下为 a5）：系统调用号
#define GPR2 gpr[0]  // 以下几个是系统调用参数和返回值，PA3 中要改成正确的寄存器
...
```

## 3. 代码结构（riscv32-nemu）

| 文件 | 作用 | 状态 |
|---|---|---|
| `am/src/riscv/nemu/cte.c` | `cte_init`、`__am_irq_handle`、`yield`、`kcontext`、`ienabled`、`iset` | 部分给出 |
| `am/src/riscv/nemu/trap.S` | `__am_asm_trap`：保存现场 → 调用 `__am_irq_handle` → 恢复现场 → `mret` | 已给出 |
| `am/include/arch/riscv.h` | `struct Context`、`GPR1..GPRx` | 成员顺序待修正 |

### 3.1 一次 `yield()` 的完整过程

| 步骤 | 由谁执行 | 做了什么 |
|---|---|---|
| 0 | AM（C） | `cte_init(handler)`：`csrw mtvec, __am_asm_trap`，告诉硬件「出异常时跳到这里」；记下 `user_handler` |
| 1 | AM（C） | `yield()`：`li a7, -1; ecall`（rv32e 用 a5）。`-1` 是 AM 自己约定的，用来和真正的系统调用区分 |
| 2 | **硬件** | `ecall`：`mepc ← pc`，`mcause ← 11`（M 模式下的环境调用），`pc ← mtvec` |
| 3 | AM（汇编） | `trap.S`：在栈上开 `CONTEXT_SIZE` 字节，存通用寄存器，再读出 `mcause`、`mstatus`、`mepc` 存进去 |
| 4 | AM（C） | `__am_irq_handle(c)`：参数 `c` 就是当前 `sp`，即栈上刚存好的那块内存。根据 `mcause` 等信息构造 `Event` |
| 5 | OS | `user_handler(ev, c)` 返回要恢复的 `Context *` |
| 6 | AM（汇编） | `trap.S`：把 `mstatus`、`mepc` 写回 CSR，弹出通用寄存器，`sp` 加回去 |
| 7 | **硬件** | `mret`：`pc ← mepc` |

### 3.2 trap.S 构造的 Context 布局

`trap.S` 中的宏把第 n 个通用寄存器存到 `sp + n * XLEN`，再把三个 CSR 存在后面：

```asm
#define PUSH(n) STORE concat(x, n), (n * XLEN)(sp);
#define CONTEXT_SIZE  ((NR_REGS + 3) * XLEN)
#define OFFSET_CAUSE  ((NR_REGS + 0) * XLEN)
#define OFFSET_STATUS ((NR_REGS + 1) * XLEN)
#define OFFSET_EPC    ((NR_REGS + 2) * XLEN)
```

| 偏移（rv32，NR_REGS = 32） | 内容 | 说明 |
|---|---|---|
| +0 | x0 | 不保存（恒为 0），只占位 |
| +4 | x1 (ra) | |
| +8 | x2 (sp) | 不保存（`REGS_LO16` 里跳过了 2），只占位 |
| +12 … +124 | x3 … x31 | |
| +128 | mcause | |
| +132 | mstatus | |
| +136 | mepc | |

`__am_irq_handle(Context *c)` 用 C 结构体去「解读」这块内存，**所以 `struct Context` 的成员顺序必须和这张表完全一致**。
当前 `arch/riscv.h` 中的顺序（`mepc, mcause, gpr[], mstatus`）和 trap.S 不一致，这是 PA3 的必做题之一。

> rv32e 的 `NR_REGS` 是 16，三个 CSR 的偏移随之变成 +64 / +68 / +72，但同样的结构体定义两边都适用。
> NPC 版的 `trap.S` 把 `CONTEXT_SIZE` 定义为 `(NR_REGS + 3 + 1) * XLEN`，多留了一格，正好放 `pdir`（VME 用）。

### 3.3 `__am_irq_handle` 要做的事

```c
Context* __am_irq_handle(Context *c) {
  if (user_handler) {
    Event ev = {0};
    switch (c->mcause) {
      default: ev.event = EVENT_ERROR; break;   // 目前所有事件都被当成 ERROR
    }
    c = user_handler(ev, c);
    assert(c != NULL);
  }
  return c;
}
```

要补的是 `switch`：根据 `mcause`（以及 `a7` 的值）识别出 `EVENT_YIELD`、`EVENT_SYSCALL`，之后还有时钟中断。

### 3.4 两个容易忽略的细节

- **mepc 要 +4**。`ecall` 是同步异常，硬件存进 mepc 的是 `ecall` **自己**的地址。如果原样 `mret` 回去，会再执行一次 `ecall`，陷入死循环。
  RISC-V 规定由软件负责跳过这条指令。至于在 AM 里加还是在 OS 里加，是一个值得思考的设计问题（讲义有讨论）。
- **返回的 Context 不一定是传进来的那个**。上下文切换就是 `user_handler` 返回另一个线程的 `Context *`，然后 `trap.S` 从**那块内存**恢复寄存器。
  目前的 `trap.S` 在 `jal __am_irq_handle` 之后直接用原来的 `sp` 恢复，没有使用返回值 `a0`，所以还不能切换上下文。这是 PA3 后半部分要处理的问题。

### 3.5 kcontext

`kcontext(kstack, entry, arg)` 要在 `kstack` 的**顶部**放一个 `Context`，使得 `trap.S` 从它恢复并 `mret` 之后，
CPU 就像「刚刚调用了 `entry(arg)`」一样开始执行：`mepc` 是入口，参数寄存器里是 `arg`。目前返回 `NULL`，待实现。

## 4. NEMU 侧：要实现哪些硬件

CTE 是第一个**要求 NEMU 增加新硬件状态**的模块。当前 NEMU 的情况：

| 需要的东西 | 位置 | 当前状态 |
|---|---|---|
| CSR 寄存器 `mtvec` `mepc` `mstatus` `mcause` | `src/isa/riscv32/include/isa-def.h` 的 `riscv32_CPU_state` | ❌ 只有 `gpr[]` 和 `pc` |
| `csrrw` `csrrs`（`csrw` / `csrr` 是它们的伪指令） | `src/isa/riscv32/inst.c` | ❌ 没有 |
| `ecall` | `inst.c`，调用 `isa_raise_intr()` | ❌ 没有（会被当作非法指令） |
| `mret` | `inst.c` | ❌ 没有 |
| `isa_raise_intr(NO, epc)` | `src/isa/riscv32/system/intr.c` | ❌ `return 0` |
| `mstatus` 初值 | `src/isa/riscv32/init.c` | 讲义要求为 DiffTest 设为 `0x1800` |
| 时钟中断：`isa_query_intr()`、`dev_raise_intr()` | `system/intr.c`、`device/intr.c` | PA4 再做 |

`isa_raise_intr()` 就是「图中第 2 步」的软件模拟：把 `epc` 写进 `mepc`、把 `NO` 写进 `mcause`，然后返回 `mtvec`，`ecall` 的执行函数把它作为下一条指令的地址。

AM 和 NEMU 在这里的「约定」是：
- `mtvec` 存的是 trap 入口的地址（AM 写，NEMU 读）；
- `mcause = 11` 表示 M 模式环境调用（RISC-V 手册规定，两边都要遵守）；
- `a7 = -1` 表示 yield（AM 内部约定，NEMU 不关心）。

## 5. NPC 侧

- `minirv-npc`：只有 8 条指令，**没有 CSR、`ecall`、`mret`**。`riscv/npc/cte.c` 和 `trap.S` 虽然被编译进来，但一旦调用就会出错。D 阶段的程序不会调用 CTE。
- `riscv32e-npc`（之后的阶段）：NPC 需要实现 Zicsr 扩展和 `ecall` / `mret`，硬件行为与上面表格第 2、7 步完全一致。AM 代码几乎不用改：`riscv/npc/cte.c` 与 NEMU 版相同。
- NPC 实现 CSR 之后，可以用 NEMU 作为参考模型做 DiffTest，这也是为什么 NEMU 的 CSR 行为要严格按手册实现。

## 6. 实现时的易错点

- `struct Context` 的顺序与 `trap.S` 不一致：表现为 handler 里读到的 `mcause` 是乱的，或者返回后寄存器全错。
- 忘了 mepc + 4：程序卡在 yield 里不停陷入。
- `csrrw` 读旧值和写新值的顺序：先读出旧值，再写入，最后才写 `rd`（`rd` 可能和 `rs1` 是同一个寄存器）。
- `mstatus` 初值不是 `0x1800` 时，DiffTest 会在第一次 `csrr mstatus` 处报错。
- rv32e 下系统调用号在 a5，`GPR1` 已经用 `#ifdef __riscv_e` 区分，自己写代码时也要注意。

## 7. 验证

```bash
cd am-kernels/tests/am-tests
make ARCH=riscv32-nemu run mainargs=i       # hello_intr：需要 IOE + CTE，会不断 yield 并打印

cd am-kernels/kernels/yield-os
make ARCH=riscv32-nemu run                  # 两个内核线程交替打印，需要 kcontext + 上下文切换
```
