# SPDX-License-Identifier: GPL-2.0
#
# AETHER Kernel Sandwiched Control Subsystem Makefile
# Author: Kiran_Embedded
#

ccflags-y += -O2

obj-y += aether_core.o \
         aether_snapshot.o \
         aether_battery.o \
         aether_batt_sensor_body.o \
         aether_audio.o \
         aether_display.o \
         aether_perf.o \
         aether_perf_maint.o \
         aether_cpu_engine.o \
         aether_gpu_engine.o \
         aether_thermal.o \
         aether_thermal_budget.o \
         aether_thermal_aptc.o \
         aether_powerhint.o \
         powerhint_blob.o

$(obj)/powerhint_scrambled.bin $(obj)/powerhint_meta.h: $(srctree)/packaging/aether_kernel_control/powerhint.json $(srctree)/kernel/aether/gen_powerhint.py
	$(Q)python3 $(srctree)/kernel/aether/gen_powerhint.py $< $(obj)/powerhint_scrambled.bin $(obj)/powerhint_meta.h

$(obj)/aether_powerhint.o: $(obj)/powerhint_meta.h
$(obj)/powerhint_blob.o: $(obj)/powerhint_scrambled.bin

clean-files += powerhint_scrambled.bin powerhint_meta.h
