#!/system/bin/sh
# 12 · 测试：用 settings 自带的 default 列保存原值 → 真写 → 卸载时读回写回
# 用法：sh 12-test-default-layer.sh
NS=secure
K=axm_dlayer_test
PASS=0; FAIL=0
ok()   { PASS=$((PASS+1)); echo "  PASS  $1"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL  $1"; }

gv()  { /system/bin/cmd settings get "$1" "$2"; }
pv()  { /system/bin/cmd settings put "$@"; }
getdef() {
  /system/bin/dumpsys settings 2>/dev/null | grep "name:$K " \
    | sed -n 's/.* default:\(.*\) defaultSystemSet:.*/\1/p' | head -1
}

echo "== 0. 准备基线 =="
/system/bin/cmd settings delete $NS $K >/dev/null 2>&1
pv $NS $K 1
[ "$(gv $NS $K)" = "1" ] && ok "baseline=1" || bad "baseline ($(gv $NS $K))"

echo "== 1. 安装（模拟 .so/命令层拦截 settings put）=="
OLD=$(gv $NS $K)                 # 先读原值
pv $NS $K "$OLD" default         # 原值 → 系统 default 列
pv $NS $K 0                      # 模块真写新值
echo "  value=$(gv $NS $K)  default=$(getdef)"
[ "$(gv $NS $K)" = "0" ] && ok "全局真写=0" || bad "真写 ($(gv $NS $K))"
[ "$(getdef)" = "1" ] && ok "default 列保存了原值 1" || bad "default 列 ($(getdef))"

echo "== 2. 卸载：读 default 写回 =="
D=$(getdef)
[ -n "$D" ] && pv $NS $K "$D"
[ "$(gv $NS $K)" = "1" ] && ok "卸载后回 1" || bad "卸载后 ($(gv $NS $K))"

echo "== 3. 原本不存在的键（default 用哨兵值）=="
K2=axm_dlayer_absent
/system/bin/cmd settings delete $NS $K2 >/dev/null 2>&1
pv $NS $K2 "__AXM_ABSENT__" default
pv $NS $K2 0
echo "  value=$(gv $NS $K2)"
# 卸载：读到哨兵 → delete
D2=$(/system/bin/dumpsys settings 2>/dev/null | grep "name:$K2 " | sed -n 's/.* default:\(.*\) defaultSystemSet:.*/\1/p' | head -1)
[ "$D2" = "__AXM_ABSENT__" ] && /system/bin/cmd settings delete $NS $K2 >/dev/null 2>&1
[ "$(gv $NS $K2)" = "null" ] && ok "原本不存在 → 卸载后仍为 null" || bad "absent 还原 ($(gv $NS $K2))"

echo "== 4. global 命名空间 =="
K3=axm_dlayer_global
/system/bin/cmd settings delete global $K3 >/dev/null 2>&1
pv global $K3 base_g; pv global $K3 base_g default; pv global $K3 new_g
[ "$(gv global $K3)" = "new_g" ] && ok "global 真写" || bad "global 真写"
D3=$(/system/bin/dumpsys settings 2>/dev/null | grep "name:$K3 " | sed -n 's/.* default:\(.*\) defaultSystemSet:.*/\1/p' | head -1)
[ "$D3" = "base_g" ] && pv global $K3 "$D3"
[ "$(gv global $K3)" = "base_g" ] && ok "global 卸载还原" || bad "global 还原 ($(gv global $K3))"

echo "== 5. system 命名空间（预期不支持 default）=="
out=$(/system/bin/cmd settings put system axm_dlayer_sys 1 default 2>&1)
echo "  $out"

echo "== 6. 清理测试键 =="
/system/bin/cmd settings delete $NS $K >/dev/null 2>&1
/system/bin/cmd settings delete $NS $K2 >/dev/null 2>&1
/system/bin/cmd settings delete global $K3 >/dev/null 2>&1
/system/bin/cmd settings delete system axm_dlayer_sys >/dev/null 2>&1
echo "  value(clean)=$(gv $NS $K)"

echo "== RESULT: PASS=$PASS FAIL=$FAIL =="
[ "$FAIL" = "0" ]
