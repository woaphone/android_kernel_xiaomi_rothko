/* SPDX-License-Identifier: GPL-2.0 */

#ifndef __CPUIDLE_PSCI_H
#define __CPUIDLE_PSCI_H

struct device_node;
struct generic_pm_domain;

void psci_set_domain_state(struct generic_pm_domain *pd, unsigned int state_idx,
			   u32 state);
int psci_dt_parse_state_node(struct device_node *np, u32 *state);

#ifdef CONFIG_MTK_ROTHKO_LPM
void mt6989_lpm_suspend_source(unsigned int cpu, bool enter);
void mt6989_lpm_s2idle_enter(unsigned int cpu);
void mt6989_lpm_s2idle_exit(unsigned int cpu, int ret);
unsigned int mt6989_lpm_s2idle_psci_mode(void);
bool mt6989_lpm_spm_suspend_ready(void);
#else
static inline void mt6989_lpm_suspend_source(unsigned int cpu, bool enter) { }
static inline void mt6989_lpm_s2idle_enter(unsigned int cpu) { }
static inline void mt6989_lpm_s2idle_exit(unsigned int cpu, int ret) { }
static inline unsigned int mt6989_lpm_s2idle_psci_mode(void) { return 2; }
static inline bool mt6989_lpm_spm_suspend_ready(void) { return true; }
#endif

#endif /* __CPUIDLE_PSCI_H */
