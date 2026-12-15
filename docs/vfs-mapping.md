# 07 · 文件类操作可以用最初的 VFS 映射（libaxmmap.so）吗？——可以，而且这是它的本职

## 怎么映射

`rules/<id>.map` 里放路径前缀规则，注入进程打开路径时 `.so` 把路径换成 overlay 路径：

```
规则：  /storage/emulated/0/项目1/tools
实际  → $SM/modules/<id>/overlay/storage/emulated/0/项目1/tools
```

注入环境（模块子进程）：

```sh
LD_PRELOAD=$SM/libaxmmap.so
AXM_MAP=$SM/rules/<id>.map
PATH=$SM/bin:$PATH   # cmd 包装
AXM_ID=<id> AXM_RULES=$SM/rules AXM_ENGINE=.../shimmount.sh
```

## 对文件操作的结果

| 操作 | 在注入进程里 | 真实文件 |
|---|---|---|
| 创建 | 建在 overlay | 不变 |
| 写/修改 | 写到 overlay 副本 | 不变 |
| 删除 | 从视图里删（或删 overlay） | 不变 |
| 读 | 有 overlay 读 overlay，没有读真实 | — |
| 卸载 | 删规则/删模块目录 → overlay 消失 | 自动回到原状 |

**不需要备份、不需要记账**：原文件根本没被碰过，规则在就“挂载”着，规则删就恢复。
`libaxmmap.so` 的 51 个 hook（open/openat/creat/stat/rename/unlink/mkdir/truncate/readlink…）
覆盖这些操作。

之前实测：装 `file_in_tools` 后
`plugins/file_in_tools/overlay/storage/emulated/0/项目1/tools/axter_module_created.txt`
被创建，而真实文件 `.../tools/axter_module_created.txt` 的 mtime 还是 **2026-12-14 01:29** ——
VFS 映射确实在工作，且真文件没动。

## 限制（和 settings 影子写同一个边界）

- **只有加载了 `.so` 的进程**（模块脚本、它派生的子进程、我们注入的 shell）看到映射视图；
- `system_server` / 普通 App / 未注入的 `adb shell` 看到的是**真实文件**（未变化）；
- 所以：
  - 「模块视角的类挂载视图」→ **VFS 映射**：无账本、删规则即恢复 ✅（就是这个方案）
  - 「全局真生效 + 卸载恢复」→ 只能真写 + 备份原文件（见 06）

## 与 06（备份方案）的关系

两条可以并存：
- 默认走 VFS 映射（进程内影子，零成本、可逆）；
- 需要“全局真生效”的模块才真写 + 快照备份、卸载还原。
