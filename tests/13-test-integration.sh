#!/system/bin/sh
# 13 · 集成测试：settings + pm + 文件写入 三合一（沙箱 AXM_BASE，不碰正式引擎）
IT=/data/local/tmp/axm_it
BASE=$IT/base
MOD=$IT/plugins/axm_it_mod
SM=$BASE/shimmount
ENG_SRC=/sdcard/项目1/axter_work2/manager/src/main/assets/scripts/shimmount
SO_SRC=/data/user_de/0/com.android.shell/axeron/linkmount/shimmount/libaxmmap.so
KEY=axm_it_key
PKG=com.android.egg
TARGET=/storage/emulated/0/项目1/tools/axm_it_created.txt
OVL=$MOD/overlay/storage/emulated/0/项目1/tools/axm_it_created.txt
PASS=0; FAIL=0
ok(){ PASS=$((PASS+1)); echo "  PASS  $1"; }
bad(){ FAIL=$((FAIL+1)); echo "  FAIL  $1"; }
inj() { LD_PRELOAD=$SM/libaxmmap.so AXM_MAP=$SM/rules/axm_it_mod.map \
        AXM_BINDER_MAP=$SM/rules/axm_it_mod.binder AXM_ID=axm_it_mod \
        AXM_RULES=$SM/rules AXM_ENGINE=$BASE/shimmount.sh PATH=$SM/bin:$PATH "$@"; }

echo "== 0. 准备 =="
rm -rf $IT; mkdir -p "$SM" "$MOD"
cp "$ENG_SRC" "$BASE/shimmount.sh"; cp "$SO_SRC" "$SM/libaxmmap.so"
/system/bin/cmd settings put secure $KEY 1
/system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$PKG" \
  && /system/bin/cmd package enable --user 0 $PKG >/dev/null 2>&1
rm -f "$TARGET"
echo "  baseline: $KEY=$(/system/bin/cmd settings get secure $KEY)  egg_disabled=$(/system/bin/cmd package list packages -d 2>/dev/null | grep -c $PKG)"

cat > "$MOD/module.prop" <<'MODEOF'
id=axm_it_mod
name=IntegrationTest
version=v1
author=test
description=test
MODEOF
cat > "$MOD/customize.sh" <<'CUSTEOF'
#!/system/bin/sh
echo "created-by-integration-test" > /storage/emulated/0/项目1/tools/axm_it_created.txt
settings put secure axm_it_key 0
pm disable-user --user 0 com.android.egg
CUSTEOF

echo "== 1. 引擎 on / add / merge =="
AXM_BASE=$BASE sh "$BASE/shimmount.sh" on >/dev/null 2>&1
AXM_BASE=$BASE sh "$BASE/shimmount.sh" add axm_it_mod "$MOD" >/dev/null 2>&1
AXM_BASE=$BASE sh "$BASE/shimmount.sh" merge >/dev/null 2>&1
ls "$SM/rules" 2>/dev/null | tr '\n' ' '; echo

echo "== 2. 注入运行 customize.sh =="
inj /system/bin/sh "$MOD/customize.sh" 2>&1 | head -5

echo "== 3. 安装后断言 =="
v=$(/system/bin/cmd settings get secure $KEY)
[ "$v" = "0" ] && ok "settings: 全局真写=0（普通 shell 可见）" || bad "settings: get=$v"
ln=$(/system/bin/dumpsys settings 2>/dev/null | grep "name:$KEY " | head -1)
case "$ln" in *"default:1"*) ok "settings: default 列=原值 1" ;; *) bad "settings: default 列 ($ln)" ;; esac
if [ -f "$OVL" ] && grep -q created-by-integration-test "$OVL"; then ok "文件: 写进 overlay"; else bad "文件: overlay 未写"; fi
if [ -e "$TARGET" ]; then bad "文件: 真路径被创建了"; else ok "文件: 真路径未创建（映射生效）"; fi
if /system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$PKG"; then
  ok "pm: 真 disabled（普通 shell 可见）"
else
  bad "pm: 真 disable 未生效"
fi
if grep -qx "pm $PKG enabled" "$SM/rules/axm_it_mod.keys" 2>/dev/null; then
  ok "pm: 原状态已记录（pm $PKG enabled）"
else
  bad "pm: keys 未记录原状态"
fi
inj sh -c 'pm list packages -d' 2>/dev/null | grep -q "$PKG" && ok "pm: 注入进程视图里 $PKG 是 disabled" || bad "pm: 注入视图看不到"

echo "== 4. 卸载：shimmount.sh del axm_it_mod =="
AXM_BASE=$BASE sh "$BASE/shimmount.sh" del axm_it_mod >/dev/null 2>&1
v2=$(/system/bin/cmd settings get secure $KEY)
[ "$v2" = "1" ] && ok "settings: 卸载还原=1" || bad "settings: 卸载还原=$v2"
[ ! -e "$SM/rules/axm_it_mod.keys" ] && ok "settings: keys 文件已清" || bad "settings: keys 仍存在"
[ ! -e "$SM/rules/axm_it_mod.map" ] && ok "文件: map 规则已删" || bad "文件: map 仍存在"
grep -q axm_it_mod "$SM/map.txt" 2>/dev/null && bad "文件: 合并表仍有规则" || ok "文件: 合并表已清"
if inj sh -c 'pm list packages -d' 2>/dev/null | grep -q "$PKG"; then bad "pm: 卸载后注入视图仍 disabled"; else ok "pm: 卸载后注入视图已恢复"; fi
if /system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$PKG"; then bad "pm: 卸载后普通 shell 仍 disabled"; else ok "pm: 卸载后普通 shell 恢复 enabled"; fi
if inj sh -c 'cat /storage/emulated/0/项目1/tools/axm_it_created.txt' 2>/dev/null | grep -q created-by-integration-test; then bad "文件: 卸载后注入视图仍可读"; else ok "文件: 卸载后注入视图已恢复"; fi

echo "== 5. 清理 =="
rm -rf $IT
/system/bin/cmd settings delete secure $KEY >/dev/null 2>&1
/system/bin/cmd package enable --user 0 $PKG >/dev/null 2>&1
echo "  key=$(/system/bin/cmd settings get secure $KEY) egg_disabled=$(/system/bin/cmd package list packages -d 2>/dev/null | grep -c $PKG)"
echo "== RESULT: PASS=$PASS FAIL=$FAIL =="
[ "$FAIL" = "0" ]
