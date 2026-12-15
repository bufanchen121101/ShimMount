# 01 · 机制：Settings 表的 `default` 列（untrusted default）

## 表结构（dumpsys settings 的每一行）

```
GLOBAL SETTINGS (user 0)
_id:493 name:elapsed_time pkg:com.vivo.daemonService value:7200000 default:7200000 defaultSystemSet:true
...
SECURE SETTINGS (user 0)
...
SYSTEM SETTINGS (user 0)
```

字段含义：

| 字段 | 含义 |
|---|---|
| `value:` | 当前生效值（`settings get` 读的就是它） |
| `default:` | 默认值列（存在就是“有个缺省”） |
| `defaultSystemSet:true/false` | true = 系统/trusted 设的默认；**false = 我们通过 `settings put ... default` 设的**（untrusted） |
| `pkg:` | 最后写它的调用者（shell = com.android.shell） |

## `settings put ... default` 的语义（实测）

```
settings put secure K 1 default
  → value=1  default=1  defaultSystemSet:false  pkg:com.android.shell
settings put secure K 0
  → value=0  default=1
```

即：`put <v> default` 会**同时**把 value 和 default 写成 v；
之后再 `put <new>` 只改 value，default 保持。

## 还原

- **逐 key**（推荐）：解析 `dumpsys settings` 对应节的 `default:<v>` → `settings put ns key <v>`。
- **系统自带 reset**（实测但危险）：
  `settings reset secure com.android.shell` 会把该 pkg 下（shell 写过的）所有键都按 default 重置。
  实测它把 `user_setup_complete` 也重置成了 null（后来手工写回 1）。**不要用。**

## 边界

- 支持：`secure` / `global`
- 不支持：`system`（`settings put system K 1 default` → `Ignored makeDefault - doesn't apply to system settings`）
- `settings delete` 会把整行删掉（default 一起没）→ 被 delete 的键要还原，得用哨兵值（见修改方案）
- `dumpsys settings` 分节：`CONFIG / GLOBAL / SECURE / SYSTEM SETTINGS (user 0)`，解析时要先定位到节

## 实测记录（设备 vivo V2272A / Android 13 / uid 2000）

```
settings put secure axm_dlayer_test 1 default
settings put secure axm_dlayer_test 0
dumpsys 行：
  _id:17379 name:axm_dlayer_test pkg:com.android.shell value:0 default:1 defaultSystemSet:false

# 还原：读 default=1 → settings put secure axm_dlayer_test 1 → get=1
```

`03-test-default-layer.sh` 的断言结果：**PASS=7 FAIL=0**
（基线、真写、default 存原值、逐 key 还原、不存在键哨兵、global 两断言）
