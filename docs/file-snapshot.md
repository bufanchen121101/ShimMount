# 06 · 文件操作（创建 / 修改 / 删除）怎么走同一套「真写 + 卸载还原」

## 先说结论

Settings 有系统自带的 `default` 列可以存「原值」；**文件系统没有这样的原值列**。
所以文件走的对等方案是：**原状快照（备份）**——

| 操作 | 原状 | 处理 | 需要备份？ |
|---|---|---|---|
| 创建（原来没有） | 不存在 | 真写，只记下路径；卸载 `rm` | 不需要 |
| 修改（原来有） | 旧内容 | 写前先把原文件拷到备份；真写；卸载拷回 | 需要 |
| 删除（原来有） | 文件本身 | 不真删，`rename` 进备份（全局效果=文件没了）；卸载 `mv` 回 | 需要 |
| 建/删目录 | 有/无 | 同创建/删除；`rmdir` 前检查是否空 | 视情况 |
| rename/move | 旧址 | 原文件先备份，卸载搬回 | 需要 |

记录文件（很小，只记路径和动作，不记内容）：

```
$SM/files/<id>.list
A /path/new.txt          # created   → 卸载 rm
M /path/mod.txt          # modified  → 卸载用备份还原
D /path/del.txt          # deleted   → 卸载把备份 mv 回
```

备份放 `$SM/backup/<id>/`（按路径编码命名）。

## 在哪拦

现有的 `libaxmmap.so` 已经有 51 个 hook（open/openat/creat/creat64/write/
rename/renameat2/unlink/remove/mkdir/truncate/truncate64/lchown/utimensat…），
在 hook 里把「写进模块 overlay」改成「真写 + 快照 + 追加 list」即可：

```
open(path, O_WRONLY|O_CREAT|O_TRUNC…)
   ├─ 原路径存在?  是 → cp 到 backup/<id>/<encoded> ；list 记 M
   │                否 → list 记 A
   └─ 执行真实 open → 真实写（全局生效）
unlink(path)
   ├─ 存在 → mv 到 backup/<id>/<encoded>，list 记 D
unlink/rmdir 等其它 → 同类处理（rmdir 仅当空目录）
```

**卸载**（`sm_del <id>` 里加一段，逆序做）：

```
读 $SM/files/<id>.list，逐行：
  A → rm -f <path>
  M → cp backup → <path>
  D → mv backup → <path>
处理完 rm -f <id>.list; rm -rf $SM/backup/<id>
```

## 与 settings 方案对照

| | settings | 文件 |
|---|---|---|
| 原值放哪 | 系统自带 `default` 列 | 我们自己的备份目录 |
| 还原命令 | `settings put <原值>`（逐 key） | `cp/mv` 备份回原位（逐 path） |
| 卸载触发 | `sm_del` | `sm_del` |
| 是否记录 | `rules/<id>.keys`（只记 key 名） | `$SM/files/<id>.list`（只记 path+动作） |

## 边界

- 只能对 shell（uid 2000）有写权限的路径真写；`/system`、`/vendor` 等本来就写不了。
- 大文件备份代价高；修改前若文件极大要谨慎（可考虑只备份前 N 字节不可靠，实际还是拷）。
- 目录递归、符号链接、硬链接、跨设备 rename、owner/chmod/xattr 等要按需补。
- `/storage`（FUSE）上 rename/copy 语义正常（实测见 05 脚本）。
- 全局“真效果”= 别的进程能看到文件被真实创建/修改/删除；`overlay` 方案仍是进程内影子（旧方案）。

## 实测

`05-test-file-ops.sh`（设备实跑）：

```
== A. 创建新文件（原本不存在）==  PASS ×2
== B. 修改已有文件（先备份）==    PASS ×2
== C. 删除已有文件（挪进备份）==  PASS ×2
== RESULT: PASS=6 FAIL=0 ==
```
