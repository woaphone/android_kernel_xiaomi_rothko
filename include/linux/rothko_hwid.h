/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Author: woaphone (Redmi K70 Ultra / rothko Linux 6.18 adaptation)
 */
#ifndef _LINUX_ROTHKO_HWID_H
#define _LINUX_ROTHKO_HWID_H

#include <linux/printk.h>
#include <linux/types.h>

extern bool rothko_board_diag_flag;

int get_hw_country_version(void);
const char *product_name_get(void);

#endif
