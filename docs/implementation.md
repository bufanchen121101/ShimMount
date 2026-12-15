# Implementation details（实现细节）

本文件补充 README 里没有展开的细节：文件格式、状态文件、代码结构、坑点。

## 0. 文件布局（运行时）

```
$AXM_BASE/shimmount/
├── enabled                         # 开关标记（存在即开启）
├── libaxmmap.so                    # LD_PRELOAD 注入库
├── map.txt                         # 所有 rules/*.map 的合并（AXM_MAP 可指向它）
├── binder.txt                      # 所有 rules/*.binder 的合并
├── bin/cmd                         # PATH 包装器（sm_bin 生成）
├── rules/
│   ├── <id>.map                    # 路径前缀映射： "<目标前缀> <替换路径>"
│   ├── <id>.binder                 # 旧影子规则（settings/pm 兜底）： "<ns> <key> <值>" / "pm:disabled <pkg>"
│   └── <id>.keys                   # 已碰过的 key/pm 原状态记录
└── modules/<id>/...                # （旧版）模块独立目录
```

## 1. 引擎脚本 `shimmount`

主要函数（按出现顺序）：

| 函数 | 作用 |
|---|---|
| `sm_so` | 落地 `.so` 到 `$SM/libaxmmap.so` |
| `sm_bin` | 生成 `$SM/bin/cmd` 包装器（heredoc）、清理旧的 `settings`/`pm` 转接器 |
| `sm_on` / `sm_off` | 开关：落 `enabled`、生成 bin、重建合并表 / 反向清理 |
| `sm_merge` | 把 `rules/*.map` → `map.txt`，`rules/*.binder` → `binder.txt` |
| `sm_auto_rules` | 无 manifest 时，从模块脚本里 grep `/storage/emulated/0/...` 等路径，预建 `overlay/` 目录、写 `<id>.map` |
| `sm_add` | 生成 `<id>.map`（manifest 或自动规则）；写 `<id>.binder`（模块 binder.txt 或空；`keep` 模式不动） |
| `sm_del` | 卸载还原（settings default 写回 / pm 1bit 还原）→ 删 `.keys/.map/.binder` → `sm_merge` |
| `sm_install` / `sm_restore` / `sm_purge` | App 侧调用包装（install=sadd+merge；restore/purge=del） |

### 1.1 `cmd` 包装器（`sm_bin` heredoc 生成）逻辑

```
if $1 == settings:
    put    <ns> <key> <val> : secure|global → first_time(); cmd settings put; exit 0
                              else          → rule_set（影子）; exit 0
    delete <ns> <key>       : secure|global → first_time(); cmd settings put "__AXM_DEL__"; exit 0
                              else          → rule_del（影子）
    reset  <ns> <key>       : rule_del（仅影子语义，不是真 reset）
if $1 == package|pm:
    disable-user|disable|enable <pkg>:
        key 记录：若不是首次（grep "^pm $p " keys）→ 通过 pm list -d 判断原状态写入 keys
        真写：sub=enable ? cmd package enable --user 0 p : cmd package disable-user --user 0 p
        失败 → pm_rule（影子兜底）
读分支：
    settings get  → 先查 binder 影子（旧），命中输出；哨兵→null
    settings list → 合并影子（旧）
    pm list packages → 合并影子 disabled（旧）
最后： exec /system/bin/cmd "$@"
```

顺序注意：
- 写分支（`if [ -n "$ID" ]`）在**读分支之前**；
- `settings get` 的哨兵翻译在最后：
  ```
  if [ -n "$ID" ] && [ "$1" = "settings" ] && [ "$(norm "$2")" = "get" ]; then
      out=$(/system/bin/cmd "$@"); [ "$out" = "__AXM_DEL__" ] && out=null; echo "$out"; exit 0
  fi
  ```
- 包装器内一律用绝对路径 `/system/bin/cmd` 调真实命令，避免递归。

### 1.2 `rules/<id>.keys` 格式

```
<ns>/<key>                    # settings：本模块碰过的键（首写时记录，用于 sm_del 还原 + first_time 去重）
pm <pkg> enabled|disabled     # pm：本模块碰过的包 + 原始状态
```

`sm_del` 的解析：行以 `pm ` 开头 → 按记录 `enable`/`disable-user`；
否则按 `ns/key` → `defval()` 取 default → 写回或 `delete`（`__AXM_ABSENT__`）。

### 1.3 settings 的 `first_time` 与 `defval`

```sh
dline()  # dumpsys settings，按 GLOBAL/SECURE/SYSTEM SETTINGS (user 0) 分节，找 " name:<key> "
defval() # 从该行提 default:...（sed 's/.* default:\(.*\) defaultSystemSet:.*/\1/p'）
first_time() # keys 里没有 "$1/$2" 时：get 当前值 → put <原值> default（null 用 __AXM_ABSENT__）→ 记 keys
```

**为什么用 keys 判断首次**：`put <val> default` 会把 value 也写成 val；若每次 put 都做，第二次会把 default 覆盖成
新的 value。用 `keys` 里是否已有该 key 判断本次安装是否已记录过。

### 1.4 `sm_auto_rules` 自动映射

无 `manifest` 的模块：从 `customize.sh` / `action.sh` / `service.sh` / `post-fs-data.sh` 里 grep 绝对路径
（`/storage/emulated/0/...`、`/sdcard/...`、`/data/media/0/...`），过滤含 `$ \` * ? { } %` 的片段；
- 名字带扩展名 → 建父目录 `overlay/<dirname>`；否则建目录本身；
- 写 `<target>|<overlay路径>` 到缓存，`sm_add` 转成 `<target> <module>/<overlay路径>` 行写 `.map`。

## 2. `libaxmmap.so`（`src/axm_map.c`）

- `load_map()`：从 `/proc/self/environ` 读 `AXM_MAP`（bionic 里 `environ` 在 preload .so 内可能为 NULL，用
  `syscall(SYS_openat/read/close)` 避开自身 hook）；规则最多 128 条，每串 512 字节；`#` 注释忽略。
- `mp(path)`：前缀匹配并要求边界（`/` 或 `\0`）；支持多条规则；尾斜杠归一化；返回替换后的路径。
- `rmp(path)`：反向映射（用于 `readlink` 输出、`getcwd` 等）。
- 多槽缓冲（8 个）解决同一调用两参数共用静态缓冲的别名问题（如 `rename(a,b)`）。
- hook 列表（节选，见源码）：`open/open64/openat/creat/stat/lstat/fstatat/statx/access/faccessat/fopen/opendir/
  realpath/execve/chdir/mkdir/mkdirat/rmdir/unlink/unlinkat/rename/renameat/chmod/fchmodat/chown/truncate/link/
  symlink/readlink/statfs/chroot/readdir/readdir64/__openat_2/__open_2/...`
  —— 带 `__openat_2`/`__open_2`/`__readlink_chk`/`__readlinkat_chk` 等 fortify 变体。
- 已知拦不住的：被 `-O2` 内联成直接 `syscall(SYS_openat)` 的调用、静态链接、不经过 PLT 的函数。

## 3. 还原流程（卸载）

```
ShimMount.beforeUninstall / Igniter restoreMountState
   → ShimMountEngine.run("del", id)
   → sh shimmount.sh del <id>
        1) while read keys: settings default 写回 / pm 1bit 还原
        2) rm rules/<id>.keys .map .binder
        3) sm_merge  → 重写 map.txt / binder.txt（空表也写）
```

`sm_merge` 必须做，否则注入端读到的还是旧合并表（"规则文件删了映射还在"的经典问题）。

## 4. 实测记录（设备）

- settings：`put ... default` → `dumpsys` 行 `value:0 default:1 defaultSystemSet:false`；`put 0` 后 `value:0 default:1`；
  读 default 写回 → `get=1`。
- pm：`pm disable-user --user 0 com.android.egg` → `disabled-user`；`pm enable` → `enabled`；
  `pm list packages -d` 能观察到。
- 文件：`file_in_tools` 写 `/storage/emulated/0/项目1/tools/axter_module_created.txt` → 落在
  `plugins/file_in_tools/overlay/...`，真文件 mtime 不变。
- 集成测试：`tests/13-test-integration.sh` PASS=14/0。

## 5. TODO（已知 bug）

- [ ] `--user`/多用户 & `settings` 参数形态（TAG、default）
- [ ] `dumpsys settings` 解析鲁棒性（值含空格/子串）
- [ ] `default` 列占用后恢复系统默认语义
- [ ] 清理旧遗留 `pm:disabled` 影子行
- [ ] `pm suspend/hide/grant` 等
- [ ] 文件"全局真写 + 备份"模式（`docs/file-snapshot.md`）
