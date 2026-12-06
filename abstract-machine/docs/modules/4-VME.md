# VME（Virtual Memory Extension）：虚拟内存扩展

> rev 1 · 2026-12-06 · 返回 [模块总览](README.md)

![VME Sv32 页表](../images/am-vme-sv32.svg)

## 1. VME 解决什么问题

有了 CTE，操作系统可以在多个程序之间切换。但所有程序还共用同一片物理内存：

- 每个程序都被链接到固定地址，两个链接到同一地址的程序无法同时存在；
- 一个程序可以随意改写另一个程序或操作系统的内存。

虚拟内存让**每个进程看到一片独立的地址空间**：程序使用的是虚拟地址，由硬件（MMU）按照操作系统建好的页表翻译成物理地址。
VME 把「建页表、切换页表」抽象成与架构无关的接口。

## 2. API

```c
// am/include/am.h
typedef struct {
  int pgsize;      // 页大小
  Area area;       // 用户可用的虚拟地址范围
  void *ptr;       // 架构相关：在 riscv 上是页目录的地址
} AddrSpace;

bool     vme_init (void *(*pgalloc)(int), void (*pgfree)(void *));  // 由 OS 提供分配物理页的函数
void     protect  (AddrSpace *as);                                    // 创建一个新的地址空间
void     unprotect(AddrSpace *as);                                    // 销毁地址空间
void     map      (AddrSpace *as, void *va, void *pa, int prot);      // 建立一页映射 va → pa
Context *ucontext (AddrSpace *as, Area kstack, void *entry);          // 构造用户进程的初始上下文
```

注意分工：**AM 不管理物理内存**。哪些物理页空闲由 OS 决定，AM 需要新页（例如二级页表）时调用 OS 传进来的 `pgalloc`。

## 3. Sv32 两级页表（riscv32）

| 部分 | 位 | 作用 |
|---|---|---|
| VPN[1] | va[31:22] | 一级页表（页目录）的下标，1024 项 |
| VPN[0] | va[21:12] | 二级页表的下标，1024 项 |
| offset | va[11:0] | 页内偏移，原样保留 |

翻译过程（图上半部分）：

1. `satp` 的 PPN 字段给出页目录的物理页号，页目录地址 = `PPN << 12`；
2. 取 `页目录[VPN[1]]` 得到 PDE。PDE 的 R/W/X 全为 0，表示它指向下一级页表；
3. 取 `二级页表[VPN[0]]` 得到 PTE；
4. 物理地址 = `PTE.PPN << 12 | offset`。

PTE 格式：`PPN[31:10] | RSW[9:8] | D A G U X W R V`。`riscv.h` 里定义了 `PTE_V` `PTE_R` `PTE_W` `PTE_X` `PTE_U` `PTE_A` `PTE_D`。
`satp` 的最高位 MODE = 1 表示启用 Sv32，= 0 表示不翻译。

## 4. 代码结构（riscv32-nemu）：AM 负责「建表」

文件：`am/src/riscv/nemu/vme.c`

| 函数 | 做了什么 | 状态 |
|---|---|---|
| `vme_init` | 分配内核页目录 `kas.ptr`；对 `segments[]` 中的每一页调用 `map(&kas, va, va, 0)` 做**恒等映射**；`set_satp()` 打开分页 | 已给出 |
| `protect` | 分配新页目录，`memcpy` 复制内核页目录（让每个进程都能访问内核）；用户区为 `0x40000000 – 0x80000000` | 已给出 |
| `unprotect` | 空 | — |
| `map` | 根据 VPN[1] 找 PDE，没有就用 `pgalloc` 分配一张二级页表；再用 VPN[0] 填 PTE | ❌ 待实现 |
| `ucontext` | 为用户进程构造初始 `Context`，记录地址空间 | ❌ 待实现 |
| `__am_get_cur_as` / `__am_switch` | 陷入时把当前 `satp` 存进 `c->pdir`；恢复上下文前把 `c->pdir` 写回 `satp` | 已给出，PA4 中在 CTE 里调用 |

`segments[]` 来自 `nemu.h` 的 `NEMU_PADDR_SPACE`：物理内存 128 MiB、显存 2 MiB、设备寄存器 4 KiB。
恒等映射的意思是 va = pa，所以打开分页之后，内核代码和设备访问照常工作。

### 4.1 VME 依赖 CTE

切换进程时，不仅要恢复寄存器，还要切换页表。`Context` 里的 `pdir` 字段就是为此准备的：
`__am_irq_handle` 在调用 `user_handler` 前后分别调用 `__am_get_cur_as` 和 `__am_switch`，
这样返回哪个 `Context`，就自动切换到哪个进程的地址空间。所以 VME 要在 CTE 能正确切换上下文之后才能做。

## 5. NEMU 侧：负责「查表」

NEMU 目前所有访存都直接当作物理地址：

| 需要的东西 | 位置 | 当前状态 |
|---|---|---|
| `satp` CSR，并能被 `csrrw` 读写 | `isa-def.h`、`inst.c` | ❌ 没有 |
| `isa_mmu_check(vaddr, len, type)`：判断要不要翻译 | `src/isa/riscv32/include/isa-def.h` | ❌ 宏恒为 `MMU_DIRECT` |
| `isa_mmu_translate(vaddr, len, type)`：按两级页表查出物理地址 | `src/isa/riscv32/system/mmu.c` | ❌ 返回 `MEM_RET_FAIL` |
| `vaddr_ifetch` / `vaddr_read` / `vaddr_write`：需要时先翻译 | `src/memory/vaddr.c` | ❌ 直接调用 `paddr_*` |

AM 和 NEMU 的约定就是 **`satp` 的格式和页表项的格式**：AM 按 Sv32 格式把表写进内存，NEMU 按同样的格式从内存里读表。
任何一边理解错了一位，翻译出来的地址就是错的。

## 6. NPC 侧

`minirv-npc` 和 `riscv32e-npc` 链接的都是 `platform/dummy/vme.c`，所有函数为空，`vme_init` 返回 `false`。
`riscv/npc/vme.c` 虽然存在，但没有被 `scripts/platform/npc.mk` 选中。
NPC 实现 MMU 不在当前阶段；只要程序不调用 `vme_init`，就不受影响。

## 7. 实现时的易错点

- PDE / PTE 中存的是**物理页号**（地址右移 12 位后放在 [31:10]），不是地址本身。
- `map` 中新分配的二级页表要清零，否则里面的垃圾数据会被当作有效 PTE。
- 访问用户地址时，NEMU 要检查 `PTE_U` 等权限位（PA 中可以先简化）。
- 一次访存跨页（`len` 跨过 4 KiB 边界）时要分两次翻译；PA 中一般用断言保证不会发生。

## 8. 验证

am-tests 的 `mainargs=p`（vm_test）只支持 x86。riscv32 上 VME 的验证要等到 PA4，在 Nanos-lite 上运行多个用户进程。
