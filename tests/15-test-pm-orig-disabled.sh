#!/system/bin/sh
# 15 · pm 原状态=disabled 的还原测试（沙箱引擎）
IT=/data/local/tmp/axm_it2; BASE=$IT/base; MOD=$IT/plugins/m; SM=$BASE/shimmount
ENG=/sdcard/项目1/axter_work2/manager/src/main/assets/scripts/shimmount
SO=/data/user_de/0/com.android.shell/axeron/linkmount/shimmount/libaxmmap.so
PKG=com.android.egg; PASS=0; FAIL=0
ok(){ PASS=$((PASS+1)); echo "  PASS  $1"; }; bad(){ FAIL=$((FAIL+1)); echo "  FAIL  $1"; }
dis(){ /system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$PKG"; }
isdis(){ /system/bin/cmd package list packages -d 2>/dev/null | grep -qx "package:$PKG"; }
echo "== 0. 准备：先把 egg 置为原本 disabled =="
/system/bin/cmd package disable-user --user 0 $PKG >/dev/null 2>&1
isdis && ok "原本 disabled" || bad "准备失败"
rm -rf $IT; mkdir -p "$SM" "$MOD"; cp "$ENG" "$BASE/shimmount.sh"; cp "$SO" "$SM/libaxmmap.so"
printf 'id=m\nname=m\nversion=v1\nauthor=t\ndescription=t\n' > "$MOD/module.prop"
printf '#!/system/bin/sh\npm disable-user --user 0 com.android.egg\n' > "$MOD/customize.sh"
AXM_BASE=$BASE sh "$BASE/shimmount.sh" on >/dev/null 2>&1
AXM_BASE=$BASE sh "$BASE/shimmount.sh" add m "$MOD" >/dev/null 2>&1
AXM_BASE=$BASE sh "$BASE/shimmount.sh" merge >/dev/null 2>&1
LD_PRELOAD=$SM/libaxmmap.so AXM_MAP=$SM/rules/m.map AXM_BINDER_MAP=$SM/rules/m.binder AXM_ID=m \
  AXM_RULES=$SM/rules AXM_ENGINE=$BASE/shimmount.sh PATH=$SM/bin:$PATH /system/bin/sh "$MOD/customize.sh" >/dev/null 2>&1
grep -qx "pm $PKG disabled" "$SM/rules/m.keys" 2>/dev/null && ok "记录到原状态 disabled" || bad "keys: $(cat "$SM/rules/m.keys" 2>/dev/null)"
AXM_BASE=$BASE sh "$BASE/shimmount.sh" del m >/dev/null 2>&1
isdis && ok "卸载后保持 disabled（按原状态还原）" || bad "卸载后变 enabled 了"
echo "== 收尾 =="; /system/bin/cmd package enable --user 0 $PKG >/dev/null 2>&1; rm -rf $IT
isdis && bad "收尾失败" || ok "egg 已恢复 enabled"
echo "== RESULT: PASS=$PASS FAIL=$FAIL =="
[ "$FAIL" = "0" ]
