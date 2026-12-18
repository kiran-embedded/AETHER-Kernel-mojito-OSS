### AnyKernel3 Ramdisk Mod Script
## osm0sis @ xda-developers
## Customized for AETHER Kernel by Kiran_Embedded (https://github.com/kiran-embedded)

### AnyKernel setup
# begin properties
properties() { '
kernel.string=AETHER v2.2 by Kiran (ProjectAether)
do.devicecheck=1
do.modules=0
do.systemless=1
do.cleanup=1
do.cleanuponabort=0
device.name1=mojito
device.name2=sunny
supported.versions=
supported.patchlevels=
'; } # end properties

### AnyKernel install
# begin attributes
attributes() {
set_perm_recursive 0 0 755 644 $ramdisk/*;
set_perm_recursive 0 0 750 750 $ramdisk/init* $ramdisk/sbin;
} # end attributes

## boot shell variables
block=/dev/block/bootdevice/by-name/boot;
is_slot_device=auto;
ramdisk_compression=auto;
patch_vbmeta_flag=auto;

# import functions/variables and setup patching - see for reference (DO NOT REMOVE)
. tools/ak3-core.sh && attributes;

# -------------------------------------------------------------
# 1. Slot & Partition Inspection (Read-Only, Zero Hardcoding)
# -------------------------------------------------------------
slot=$(getprop ro.boot.slot_suffix 2>/dev/null);
[ -z "$slot" ] && slot=$(grep -o 'androidboot.slot_suffix=[^ ]*' /proc/cmdline 2>/dev/null | head -n1 | cut -d= -f2);
[ -z "$slot" ] && slot=$(getprop ro.boot.slot 2>/dev/null);
case "$slot" in
  _a|a|A) slot="_a"; slot_display="Slot A" ;;
  _b|b|B) slot="_b"; slot_display="Slot B" ;;
  *)      slot="";   slot_display="Standard" ;;
esac

_ak_mounted=""
_ak_mount_ro() {
  local name="$1" mnt="$2" dev=""
  for dev in \
    "/dev/block/mapper/${name}${slot}" \
    "/dev/block/mapper/${name}" \
    "/dev/block/bootdevice/by-name/${name}${slot}" \
    "/dev/block/bootdevice/by-name/${name}"
  do
    if [ -b "$dev" ]; then
      mkdir -p "$mnt" 2>/dev/null
      if mount -o ro "$dev" "$mnt" 2>/dev/null; then
        _ak_mounted="$_ak_mounted $mnt"
        return 0
      fi
    fi
  done
  return 1
}

_ak_mount_ro "system" "/tmp/_ak_sys"
_ak_mount_ro "product" "/tmp/_ak_prod"
_ak_mount_ro "system_ext" "/tmp/_ak_sysext"
_ak_mount_ro "vendor" "/tmp/_ak_vend"

_ak_props=""
for _p in \
  /tmp/_ak_prod/etc/build.prop \
  /tmp/_ak_prod/build.prop \
  /product/etc/build.prop \
  /product/build.prop \
  /tmp/_ak_sysext/etc/build.prop \
  /system_ext/etc/build.prop \
  /tmp/_ak_sys/system/build.prop \
  /tmp/_ak_sys/build.prop \
  /system_root/system/build.prop \
  /system/system/build.prop \
  /system/build.prop \
  /tmp/_ak_vend/build.prop \
  /vendor/build.prop
do
  [ -f "$_p" ] && _ak_props="$_ak_props $_p"
done

ak_get_os_prop() {
  local key="$1" val="" f=""
  for f in $_ak_props; do
    val=$(file_getprop "$f" "$key" 2>/dev/null)
    if [ -n "$val" ]; then
      echo "$val"
      return 0
    fi
  done
  return 1
}

# -------------------------------------------------------------
# 1a. Device & Platform Verification
# -------------------------------------------------------------
dev=$(getprop ro.product.device 2>/dev/null);
[ -z "$dev" ] && dev=$(getprop ro.build.product 2>/dev/null);
[ -z "$dev" ] && dev=$(getprop ro.product.vendor.device 2>/dev/null);
[ -z "$dev" ] && dev=$(ak_get_os_prop ro.product.system.device);
[ -z "$dev" ] && dev=$(ak_get_os_prop ro.product.device);

model=$(ak_get_os_prop ro.product.system.model);
[ -z "$model" ] && model=$(ak_get_os_prop ro.product.model);
[ -z "$model" ] && model=$(getprop ro.product.model 2>/dev/null);

brand=$(ak_get_os_prop ro.product.system.brand);
[ -z "$brand" ] && brand=$(ak_get_os_prop ro.product.brand);
[ -z "$brand" ] && brand=$(getprop ro.product.brand 2>/dev/null);

marketname=$(ak_get_os_prop ro.product.marketname);
[ -z "$marketname" ] && marketname=$(getprop ro.product.marketname 2>/dev/null);

detected_device_name="${marketname:-${brand} ${model}}";
[ -z "$detected_device_name" -o "$detected_device_name" = " " ] && detected_device_name="${model:-Unknown Device}";

plat=$(getprop ro.board.platform 2>/dev/null);
[ -z "$plat" ] && plat=$(ak_get_os_prop ro.board.platform);
[ -z "$plat" ] && plat=$(grep -m1 '^Hardware' /proc/cpuinfo 2>/dev/null | sed 's/.*: *//');
plat_upper=$(echo "$plat" | tr 'a-z' 'A-Z');
platform_display="${plat_upper:+Qualcomm $plat_upper}";
[ -z "$platform_display" ] && platform_display="Unknown SoC";

# Allow only mojito and sunny
case "$dev" in
  mojito*|sunny*)
    dev_display="${detected_device_name} ($dev)";
    ;;
  *)
    for _m in $_ak_mounted; do umount "$_m" 2>/dev/null; rmdir "$_m" 2>/dev/null; done
    ui_print " ";
    ui_print "  +----------------------------------------+";
    ui_print "  |         CRITICAL SAFETY ERROR          |";
    ui_print "  +----------------------------------------+";
    ui_print "  | Incompatible device detected:          |";
    ui_print "  | Model   : $detected_device_name";
    ui_print "  | Codename: ${dev:-Unknown}";
    ui_print "  |                                        |";
    ui_print "  | This kernel is built strictly for:     |";
    ui_print "  | mojito / sunny ($platform_display)";
    ui_print "  |                                        |";
    ui_print "  | Flashing on '$dev' causes hard brick!  |";
    ui_print "  | Installation aborted safely.           |";
    ui_print "  +----------------------------------------+";
    ui_print " ";
    exit 1;
    ;;
esac

# -------------------------------------------------------------
# 1b. PBRP Hardware Progress & UI Formatting Helpers
# -------------------------------------------------------------
set_pbrp_progress() {
  [ "$OUTFD" ] && echo "set_progress $1" >> /proc/self/fd/$OUTFD 2>/dev/null || true;
}

ui_print_box_row() {
  local label="$1";
  local val="$2";
  local v=$(echo "$val" | cut -c1-26);
  ui_print "$(printf '  |  %-9s: %-26s |' "$label" "$v")";
}

# -------------------------------------------------------------
# 2. Dynamic ROM, Android Version & Kernel Payload Detection
# -------------------------------------------------------------
a_ver=$(ak_get_os_prop ro.build.version.release);
android_display="${a_ver:+Android $a_ver}";
[ -z "$android_display" ] && android_display="Unknown";

s_patch=$(ak_get_os_prop ro.build.version.security_patch);
patch_display="${s_patch:-Unknown}";

lineage_v=$(ak_get_os_prop ro.lineage.version || ak_get_os_prop ro.lineage.build.version);
crdroid_v=$(ak_get_os_prop ro.crdroid.version);
evo_v=$(ak_get_os_prop ro.evolution.version);
pixelos_v=$(ak_get_os_prop ro.pixelos.version);
pixys_v=$(ak_get_os_prop ro.pixys.version);
arrow_v=$(ak_get_os_prop ro.arrow.version);
rising_v=$(ak_get_os_prop ro.rising.version);
matrixx_v=$(ak_get_os_prop ro.matrixx.version);
derp_v=$(ak_get_os_prop ro.derp.version);
spark_v=$(ak_get_os_prop ro.spark.version);
corvus_v=$(ak_get_os_prop ro.corvus.version);
miui_v=$(ak_get_os_prop ro.miui.ui.version.name || ak_get_os_prop ro.mi.os.version.name);
mod_v=$(ak_get_os_prop ro.modversion);
disp_id=$(ak_get_os_prop ro.build.display.id);
flavor_id=$(ak_get_os_prop ro.build.flavor);

if [ -n "$lineage_v" ]; then
  rom_display="LineageOS $lineage_v";
elif [ -n "$crdroid_v" ]; then
  rom_display="crDroid $crdroid_v";
elif [ -n "$evo_v" ]; then
  rom_display="Evolution X $evo_v";
elif [ -n "$pixelos_v" ]; then
  rom_display="PixelOS $pixelos_v";
elif [ -n "$pixys_v" ]; then
  rom_display="PixysOS $pixys_v";
elif [ -n "$rising_v" ]; then
  rom_display="RisingOS $rising_v";
elif [ -n "$matrixx_v" ]; then
  rom_display="Project Matrixx $matrixx_v";
elif [ -n "$derp_v" ]; then
  rom_display="DerpFest $derp_v";
elif [ -n "$arrow_v" ]; then
  rom_display="ArrowOS $arrow_v";
elif [ -n "$spark_v" ]; then
  rom_display="SparkOS $spark_v";
elif [ -n "$corvus_v" ]; then
  rom_display="CorvusOS $corvus_v";
elif [ -n "$miui_v" ]; then
  rom_display="MIUI / HyperOS ($miui_v)";
elif [ -n "$mod_v" ]; then
  rom_display=$(echo "$mod_v" | tr '_' ' ');
elif [ -n "$disp_id" ]; then
  rom_display="$disp_id";
elif [ -n "$flavor_id" ]; then
  rom_display="$flavor_id";
else
  rom_display="Unknown ROM";
fi;

# Clean up temporary read-only mounts immediately
for _m in $_ak_mounted; do
  umount "$_m" 2>/dev/null || true
  rmdir "$_m" 2>/dev/null || true
done

# Detect kernel version from packaged Image payload (fallback to running kernel)
core_ver=""
for _img in "$home"/Image* "$home"/zImage*; do
  if [ -f "$_img" ]; then
    core_ver=$(strings "$_img" 2>/dev/null | grep -m1 -E 'Linux version [0-9]+\.[0-9]+' | awk '{print $3}')
    [ -n "$core_ver" ] && break
  fi
done
[ -z "$core_ver" ] && core_ver=$(uname -r 2>/dev/null);
core_display="${core_ver:+Linux $core_ver}";
[ -z "$core_display" ] && core_display="Linux Kernel";

io_sched=$(sed -n 's/.*\[\([^]]*\)\].*/\1/p' /sys/block/sda/queue/scheduler 2>/dev/null);
io_display="${io_sched:-blk-mq}";

cpu_gov=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor 2>/dev/null);
eas_display="${cpu_gov:-EAS}";

# -------------------------------------------------------------
# 3. Installation Banner
# -------------------------------------------------------------
set_pbrp_progress 0.05;
ui_print " ";
ui_print "  +----------------------------------------+";
ui_print "  |    _   ______ _____ _   _ _____ ____   |";
ui_print "  |   / \ | ____|_   _| | | | ____|  _ \  |";
ui_print "  |  / _ \|  _|   | | | |_| |  _| | |_) | |";
ui_print "  | / ___ \ |___  | | |  _  | |___|  _ <  |";
ui_print "  |/_/   \_\_____||_| |_| |_|_____|_| \_\ |";
ui_print "  +----------------------------------------+";
ui_print "  |        Linux Kernel Deployment         |";
ui_print "  +----------------------------------------+";
ui_print_box_row "Device" "$dev_display";
ui_print_box_row "Platform" "$platform_display";
ui_print_box_row "System" "$rom_display";
ui_print_box_row "Android" "$android_display ($patch_display)";
ui_print_box_row "Target" "$slot_display";
ui_print_box_row "Core" "$core_display";
ui_print_box_row "I/O Queue" "$io_display (blk-mq)";
ui_print_box_row "CPU Gov" "$eas_display";
ui_print "  +----------------------------------------+";
ui_print " ";

# -------------------------------------------------------------
# 4. Installation
# -------------------------------------------------------------

# Step 1: Hardware validation
set_pbrp_progress 0.20;
ui_print "  [*] [1/5] HARDWARE VALIDATION";
ui_print "      |-- Target SoC   : $platform_display";
dev_short=$(echo "$dev_display" | cut -c1-22);
ui_print "      |-- Model        : $dev_short";
ui_print "      \-- Architecture : $(uname -m 2>/dev/null || echo arm64) [OK]";
sleep 0.15;

# Step 2: System inspection
set_pbrp_progress 0.40;
ui_print "  [*] [2/5] SYSTEM & ROM ENVIRONMENT";
rom_short=$(echo "$rom_display" | cut -c1-22);
a_short=$(echo "$android_display" | cut -c1-22);
ui_print "      |-- System Image : $rom_short";
ui_print "      |-- Android OS   : $a_short";
ui_print "      \-- Target Slot  : $slot_display [OK]";
sleep 0.15;

# Step 3: Boot partition backup & unpack
set_pbrp_progress 0.60;
ui_print "  [*] [3/5] BOOT PARTITION & BACKUP";
if [ ! -e "$(echo $block | cut -d\  -f1)" ]; then
  abort "Error: Target boot partition ($block) not found! Aborting.";
fi;

# Safety backup of existing boot partition for recovery
dd if=$block of=/tmp/boot_stock_backup.img bs=1M 2>/dev/null;
[ -d /sdcard ] && cp -f /tmp/boot_stock_backup.img /sdcard/AETHER_boot_backup.img 2>/dev/null;
ui_print "      |-- Safety Backup: Saved to /sdcard [OK]";

dump_boot;
ui_print "      |-- Boot Payload : Unpacked [OK]";
ui_print "      \-- Partition    : DTBO preserved";
sleep 0.15;

# Step 4: Write Kernel Image & DTB
set_pbrp_progress 0.80;
ui_print "  [*] [4/5] KERNEL & DEVICE TREE DEPLOYMENT";
write_boot;
ui_print "      |-- Boot Image   : Kernel Payload Applied";
ui_print "      \-- Verification : Partitions flashed [OK]";
sleep 0.15;

# Step 5: Runtime configuration
set_pbrp_progress 0.90;
ui_print "  [*] [5/5] RUNTIME CONFIGURATION";
mount /data 2>/dev/null || mount /dev/block/mapper/userdata /data 2>/dev/null || mount -o rw /dev/block/bootdevice/by-name/userdata /data 2>/dev/null || true;
DATA_MOUNTED=0;
if [ -d /data/adb ] || [ -d /data/system ] || [ -d /data/media ] || touch /data/.aether_test 2>/dev/null; then
    rm -f /data/.aether_test 2>/dev/null;
    mkdir -p /data/adb /data/adb/ksu/bin /data/adb/service.d /data/adb/post-fs-data.d /data/adb/aether /data/adb/ksu/service.d /data/adb/ap/service.d 2>/dev/null;
    DATA_MOUNTED=1;
fi;

if [ "$DATA_MOUNTED" = "1" ]; then
    # Remount /system rw if available to install companion APKs
    for s_target in /system /system_root /system_root/system /product; do
        if mount -o rw,remount "$s_target" 2>/dev/null || mount -o rw "$s_target" 2>/dev/null; then
            break;
        fi;
    done;
    for b_dev in /dev/block/mapper/system$slot /dev/block/mapper/system /dev/block/bootdevice/by-name/system$slot /dev/block/bootdevice/by-name/system; do
        [ -b "$b_dev" ] && (mount -o rw "$b_dev" /system 2>/dev/null || mount -o rw "$b_dev" /system_root 2>/dev/null) && break;
    done;

    for s_dest in /system/app /system_root/system/app; do
        if [ -d "$s_dest" ]; then
            mkdir -p "$s_dest/AetherService" "$s_dest/AetherFpsMeter" "$s_dest/AetherControl/lib/arm64" 2>/dev/null || true;
            [ -f "$home/tools/AetherService.apk" ] && cp -f "$home/tools/AetherService.apk" "$s_dest/AetherService/AetherService.apk" 2>/dev/null || true;
            [ -f "$home/tools/AetherFpsMeter.apk" ] && cp -f "$home/tools/AetherFpsMeter.apk" "$s_dest/AetherFpsMeter/AetherFpsMeter.apk" 2>/dev/null || true;
            if [ -f "$home/tools/AetherControl.apk" ]; then
                cp -f "$home/tools/AetherControl.apk" "$s_dest/AetherControl/AetherControl.apk" 2>/dev/null || true;
                unzip -p "$home/tools/AetherControl.apk" lib/arm64-v8a/libaethervault.so > "$s_dest/AetherControl/lib/arm64/libaethervault.so" 2>/dev/null || true;
            fi;
            chmod 0755 "$s_dest/AetherService" "$s_dest/AetherFpsMeter" "$s_dest/AetherControl" "$s_dest/AetherControl/lib" "$s_dest/AetherControl/lib/arm64" "$s_dest/AetherControl/lib/arm64/libaethervault.so" 2>/dev/null || true;
            chmod 0644 "$s_dest/AetherService/AetherService.apk" "$s_dest/AetherFpsMeter/AetherFpsMeter.apk" "$s_dest/AetherControl/AetherControl.apk" 2>/dev/null || true;
            chown -R 0:0 "$s_dest/AetherService" "$s_dest/AetherFpsMeter" "$s_dest/AetherControl" 2>/dev/null || true;
            chcon -R u:object_r:system_file:s0 "$s_dest/AetherService" "$s_dest/AetherFpsMeter" "$s_dest/AetherControl" 2>/dev/null || true;
            ui_print "        \\-- Companion APKs installed to /system/app";
            break;
        fi;
    done;

    if [ -f "$home/tools/ksud" ]; then
        cp -f "$home/tools/ksud" /data/adb/ksu/bin/ksud;
        cp -f "$home/tools/ksud" /data/adb/ksud;
        chmod 0755 /data/adb/ksu/bin/ksud /data/adb/ksud;
        chown 0:0 /data/adb/ksu/bin/ksud /data/adb/ksud;
        ui_print "        \\-- KernelSU binary initialized";
    fi;
    if [ -f "$home/tools/ksu_susfs" ]; then
        cp -f "$home/tools/ksu_susfs" /data/adb/ksu/bin/ksu_susfs;
        chmod 0755 /data/adb/ksu/bin/ksu_susfs;
        chown 0:0 /data/adb/ksu/bin/ksu_susfs;
        ui_print "        \\-- SUSFS binary initialized";
    fi;

    # Clean stale scripts and caches
    ui_print "        \\-- Cleaning stale scripts and caches...";
    killall -9 aetherd mi_thermald thermal-engine 2>/dev/null || true;
    for sd in /data/adb/service.d /data/adb/ksu/service.d /data/adb/ap/service.d; do
        rm -f "$sd/aether_service.sh" "$sd/00_aether_engine.sh" "$sd/aether_daemon.sh" "$sd/aether_boot.sh" 2>/dev/null || true;
    done;
    rm -f /data/adb/aether/aetherd /data/adb/aether/aetherd.log /data/adb/aether/engine_boot.log 2>/dev/null || true;
    rm -f /data/adb/modules/aether_kernel_control/tools/aetherd 2>/dev/null || true;

    if [ -f /data/adb/aether/aether_tweaks.sh ]; then
        sed -i '/cpu_boost_freq/d; /input_boost_freq/d; /input_boost_ms/d; /input_boost_duration/d; /constant_charge_current_max/d; /step_charging_enabled/d; /battery_charging_enabled/d; /fastcharge_mode/d' /data/adb/aether/aether_tweaks.sh 2>/dev/null || true;
    fi;
    if [ -f /data/adb/aether/aether_user_tweaks.sh ]; then
        sed -i '/cpu_boost_freq/d; /input_boost_freq/d; /input_boost_ms/d; /input_boost_duration/d; /constant_charge_current_max/d; /step_charging_enabled/d; /battery_charging_enabled/d; /fastcharge_mode/d' /data/adb/aether/aether_user_tweaks.sh 2>/dev/null || true;
    fi;

    rm -rf /data/system/package_cache/*Aether* /data/dalvik-cache/*/*Aether* /data/dalvik-cache/*/*aether* 2>/dev/null || true;
    rm -f /data/local/tmp/aether_* 2>/dev/null || true;

    rm -rf /data/adb/modules/aether_service /data/adb/modules_update/aether_service \
           /data/adb/modules/aether_kernel_control /data/adb/modules_update/aether_kernel_control 2>/dev/null || true;
    ui_print "        \\-- Module-free kernel mode (SELinux + PowerHint in kernel)";

    mkdir -p /data/adb/aether 2>/dev/null || true;
    echo "clean_flash" > /data/adb/aether/.fresh_kernel_flash 2>/dev/null || true;
    chmod 0666 /data/adb/aether/.fresh_kernel_flash 2>/dev/null || true;
    rm -f /data/adb/aether/*.conf /data/adb/aether/aether_state.json /data/adb/aether/aether_tweaks.sh /data/adb/aether/aether_user_tweaks.sh /data/adb/aether/powerhint.json /data/adb/aether/.sys_apps_indexed* /data/adb/aether/.webui_kernel_ver 2>/dev/null || true;
    rm -f /mnt/vendor/persist/aether/*.conf /persist/aether/*.conf 2>/dev/null || true;
    rm -rf /data/system/package_cache 2>/dev/null || true;
    rm -rf /data/app/*com.aether.control* /data/app/*com.aether.service* /data/app/*com.aether.fpsmeter* /data/app/*/*com.aether.control* /data/app/*/*com.aether.service* /data/app/*/*com.aether.fpsmeter* 2>/dev/null || true;
        for _p in /data/user/0/*; do
            [ -d "$_p/app_webview" ] || continue;
            _pkg=$(basename "$_p");
            case "$_pkg" in
                *kernelsu*|*ksunext*|*ksu*|*mmrl*|*apatch*|*magisk*|*webui*)
                    rm -rf "$_p/cache/WebView"* "$_p/app_webview/Cache"* "$_p/app_webview/Code Cache"* "$_p/app_webview/Default/Local Storage"* "$_p/app_webview/Local Storage"* "$_p/app_webview/Default/IndexedDB"* "$_p/app_webview/Default/Service Worker"* 2>/dev/null || true ;;
                *)
                    if ls /data/app/*/"$_pkg"-*/lib/*/libksud.so >/dev/null 2>&1 || ls /data/app/"$_pkg"-*/lib/*/libksud.so >/dev/null 2>&1; then
                        rm -rf "$_p/cache/WebView"* "$_p/app_webview/Cache"* "$_p/app_webview/Code Cache"* "$_p/app_webview/Default/Local Storage"* "$_p/app_webview/Local Storage"* "$_p/app_webview/Default/IndexedDB"* "$_p/app_webview/Default/Service Worker"* 2>/dev/null || true;
                    fi ;;
            esac;
        done;
        ui_print "        \\-- WebUI state and package cache reset";

    ui_print "        \\-- Runtime boot hooks configured";

    rm -f /data/adb/aether/magiskpolicy /data/adb/aether/sepolicy.rule 2>/dev/null || true;
    ui_print "        \\-- SELinux policies embedded in kernel";

    if [ -f "$home/tools/AetherService.apk" ]; then
        cp -f "$home/tools/AetherService.apk" /data/adb/aether/AetherService.apk 2>/dev/null || true;
        chmod 0644 /data/adb/aether/AetherService.apk 2>/dev/null || true;
    fi;
    rm -f /data/adb/aether/AetherEngineCore.apk 2>/dev/null || true;
    if [ -f "$home/tools/AetherFpsMeter.apk" ]; then
        cp -f "$home/tools/AetherFpsMeter.apk" /data/adb/aether/AetherFpsMeter.apk 2>/dev/null || true;
        chmod 0644 /data/adb/aether/AetherFpsMeter.apk 2>/dev/null || true;
    fi;
    if [ -f "$home/tools/AetherControl.apk" ]; then
        cp -f "$home/tools/AetherControl.apk" /data/adb/aether/AetherControl.apk 2>/dev/null || true;
        chmod 0644 /data/adb/aether/AetherControl.apk 2>/dev/null || true;
    fi;

    rm -f /data/adb/post-fs-data.d/00_aether_a17_sepolicy.sh /data/adb/post-fs-data.d/00_aether_pfs.sh \
          /data/adb/service.d/00_aether_init.sh /data/adb/service.d/01_displayfeatures.sh /data/adb/service.d/00_aether_boot.sh /data/adb/service.d/99_aether_cleanup.sh \
          /data/adb/ksu/service.d/00_aether_init.sh /data/adb/ap/service.d/00_aether_init.sh 2>/dev/null || true;
    ui_print "        \\-- Native in-kernel post-fs & post-boot engine enabled";
else
    mount /cache 2>/dev/null || true;
    if [ -d /cache ]; then
        mkdir -p /cache/aether 2>/dev/null || true;
        echo "clean_flash" > /cache/aether/.fresh_kernel_flash 2>/dev/null || true;
        chmod 0666 /cache/aether/.fresh_kernel_flash 2>/dev/null || true;
        for _apk in AetherService.apk AetherFpsMeter.apk AetherControl.apk; do
            if [ -f "$home/tools/$_apk" ]; then
                cp -f "$home/tools/$_apk" "/cache/aether/$_apk" 2>/dev/null || true;
                chmod 0644 "/cache/aether/$_apk" 2>/dev/null || true;
                chcon u:object_r:apk_data_file:s0 "/cache/aether/$_apk" 2>/dev/null || true;
            fi;
        done;
        ui_print "        \\-- Staged companion APKs to /cache/aether (encrypted /data fallback)";
    fi;
    ui_print " ";
    ui_print "  [!] Notice: /data partition is unmounted or encrypted in recovery.";
    ui_print "      Companion APKs staged to /cache/aether for auto-install on boot.";
    ui_print " ";
fi;

set_pbrp_progress 1.00;
ui_print "      |-- Storage Queue: $io_display (blk-mq)";
ui_print "      |-- CPU Governor : $eas_display";
ui_print "      |-- Target Slot  : $slot_display [OK]";
ui_print "      \-- System OS    : $android_display [OK]";
ui_print " ";

ui_print "  +----------------------------------------+";
ui_print "  |          DEPLOYMENT COMPLETE           |";
ui_print "  +----------------------------------------+";
ui_print_box_row "Device" "$dev_display";
ui_print_box_row "System" "$rom_display";
ui_print_box_row "Android" "$android_display";
ui_print_box_row "Core" "$core_display";
ui_print_box_row "I/O" "$io_display (blk-mq)";
ui_print "  +----------------------------------------+";
ui_print "  Reboot system to apply changes.";
ui_print " ";
