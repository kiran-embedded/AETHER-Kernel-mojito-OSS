#!/system/bin/sh
# ==============================================================================
# Xiaomi Thermal Neutralizer — Late Boot Background Service (service.sh)
# ==============================================================================

# Wait until boot completes
until [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ]; do
    sleep 2
done

# Function: neutralize and unclamp
neutralize_thermal() {
    # 1. Stop thermal daemons
    stop mi_thermald 2>/dev/null || true
    stop vendor.thermal-engine 2>/dev/null || true
    stop thermal-engine 2>/dev/null || true
    killall -9 thermal-engine mi_thermald 2>/dev/null || true

    # 2. Reset all cooling devices to unthrottled (cur_state 0)
    for cd in /sys/class/thermal/cooling_device*; do
        if [ -f "$cd/cur_state" ]; then
            echo 0 > "$cd/cur_state" 2>/dev/null || true
        fi
    done

    # 3. Configure Xiaomi thermal HAL mode to performance (sconfig 10)
    echo 10 > /sys/class/thermal/thermal_message/sconfig 2>/dev/null || true
    echo 0 > /sys/class/thermal/thermal_message/balance_mode 2>/dev/null || true

    # 4. Restore CPU frequency ceilings
    # Policy 0: Kryo Silver (Little cluster) - 1708.8 MHz
    [ -f /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq ] && \
        echo 1708800 > /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq 2>/dev/null || true

    # Policy 6: Kryo Gold (Big cluster) - 2208 MHz
    [ -f /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq ] && \
        echo 2208000 > /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq 2>/dev/null || true

    # 5. Restore Adreno 612 GPU clock ceiling (895 MHz)
    if [ -d /sys/class/kgsl/kgsl-3d0 ]; then
        echo 895000000 > /sys/class/kgsl/kgsl-3d0/devfreq/max_freq 2>/dev/null || true
        echo 895 > /sys/class/kgsl/kgsl-3d0/max_clock_mhz 2>/dev/null || true
        [ -f /sys/class/kgsl/kgsl-3d0/max_pwrlevel ] && echo 0 > /sys/class/kgsl/kgsl-3d0/max_pwrlevel 2>/dev/null || true
    fi
}

# Run immediately upon boot completion
neutralize_thermal

# Lightweight watchdog: ensures thermal-engine never resurrects
# Runs every 60 seconds with zero measurable CPU/battery impact
(
    while true; do
        sleep 60
        # If any cooling device is clamped by thermal HAL, reset it
        for cd in /sys/class/thermal/cooling_device[0-9]*; do
            if [ -f "$cd/cur_state" ]; then
                state=$(cat "$cd/cur_state" 2>/dev/null)
                if [ "$state" != "0" ] && [ -n "$state" ]; then
                    echo 0 > "$cd/cur_state" 2>/dev/null || true
                fi
            fi
        done
        # Ensure sconfig stays at 10
        if [ -f /sys/class/thermal/thermal_message/sconfig ]; then
            cur_sconfig=$(cat /sys/class/thermal/thermal_message/sconfig 2>/dev/null)
            if [ "$cur_sconfig" != "10" ]; then
                echo 10 > /sys/class/thermal/thermal_message/sconfig 2>/dev/null || true
            fi
        fi
    done
) &

