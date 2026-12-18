/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2018-2019 Sultan Alsawaf <sultan@kerneltoast.com>.
 * Copyright (C) 2026 Kiran_Embedded (AETHER Kernel Project).
 */

#ifndef _DEVFREQ_BOOST_H_
#define _DEVFREQ_BOOST_H_

#include <linux/types.h>

struct devfreq;

enum df_device {
	DEVFREQ_MSM_CPUBW,
	DEVFREQ_MAX
};

#ifdef CONFIG_DEVFREQ_BOOST
extern bool devfreq_boost_enabled;
extern unsigned int devfreq_boost_duration;
extern unsigned int devfreq_wake_boost_duration;
extern unsigned long devfreq_boost_freq;

void devfreq_boost_kick(enum df_device device);
void devfreq_boost_kick_max(enum df_device device, unsigned int duration_ms);
void devfreq_register_boost_device(enum df_device device, struct devfreq *df);
bool devfreq_boost_within_input(unsigned int window_ms);
#else
static inline void devfreq_boost_kick(enum df_device device)
{
}
static inline void devfreq_boost_kick_max(enum df_device device, unsigned int duration_ms)
{
}
static inline void devfreq_register_boost_device(enum df_device device, struct devfreq *df)
{
}
static inline bool devfreq_boost_within_input(unsigned int window_ms)
{
	return false;
}
#endif

#endif /* _DEVFREQ_BOOST_H_ */
