# MPE（Multi-Processor Extension）：多处理器扩展

> rev 1 · 2026-12-06 · 返回 [模块总览](README.md)
>
> PA 和当前 ysyx 阶段都**不需要实现** MPE，这里只说明它的含义，帮助理解 AM 的完整设计。

![MPE](../images/am-mpe.svg)

## 1. MPE 解决什么问题

前四个模块都假设只有一个 CPU。多核机器上还需要：

- 让每个 CPU 都开始执行代码；
- 让代码知道自己运行在哪个 CPU 上；
- 一种多个 CPU 之间不会互相打断的内存操作，用来实现锁。

## 2. API

```c
// am/include/am.h
bool mpe_init   (void (*entry)());     // 让所有 CPU 都开始执行 entry，不返回
int  cpu_count  (void);                // CPU 个数
int  cpu_current(void);                // 当前 CPU 的编号 0 … n-1
int  atomic_xchg(int *addr, int newval);  // 原子地把 *addr 换成 newval，返回旧值
```

`atomic_xchg` 是实现自旋锁的基础：

```c
void lock(int *lk)   { while (atomic_xchg(lk, 1)) ; }   // 换出来的旧值为 0，说明抢到了锁
void unlock(int *lk) { atomic_xchg(lk, 0); }
```

在 RISC-V 上，原子交换对应 A 扩展的 `amoswap.w` 指令。

## 3. 各平台的实现

| ARCH | 文件 | 行为 |
|---|---|---|
| `riscv32-nemu` | `platform/nemu/mpe.c` | 单核：`mpe_init` 直接调用 `entry()`，返回就 `panic`；`cpu_count() = 1`；`atomic_xchg` 用 C11 的 `atomic_exchange` |
| `minirv-npc` / `riscv32e-npc` | `platform/dummy/mpe.c` | `mpe_init` **直接返回 false，不调用 entry**；`atomic_xchg` 返回 0，也不写内存 |
| `native` | `native/mpe.c` | 用 `fork()` 出多个进程模拟多个 CPU |
| `x86-qemu` | `x86/qemu/mpe.c` | 真正启动 QEMU 模拟的多个 CPU |

## 4. 与 klib、NEMU、NPC 的关系

- klib 不使用 MPE。
- NEMU 是单核模拟器，不需要为 MPE 做任何事。
- NPC 在 ysyx 中也是单核，dummy 实现只是为了让程序能链接通过。
- 多核操作系统需要 MPE + CTE + VME 同时可用，这是操作系统课（OSlab）的内容。

## 5. 验证

```bash
cd am-kernels/tests/am-tests
make ARCH=native run mainargs=m     # mp_print：每个 CPU 不停打印自己的编号
```
