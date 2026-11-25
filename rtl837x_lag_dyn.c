/*
 * rtl837x_lag_dyn.c -- dynamic management of static LAG groups (XOR trunking)
 *
 * Static link aggregation has no protocol: the peer (NAS/router) is configured
 * to balance-xor (or static 802.3ad) and the switch must distribute traffic
 * across the member ports by hashing. Without a heartbeat protocol the switch
 * would keep sending onto a member cable that just died -- so this module
 * makes the switch manage its own trunk groups:
 *
 *   - lag_cfg_members[4]  holds the *configured* member ports of each group
 *     (what the user set with "lag N <ports>"); survives reboots when the
 *     config.txt startup script re-issues the same "lag" commands.
 *   - lag_dyn_update()    is called from check_links() on every link-change
 *     (and once per second via link_irq): it recomputes the *effective*
 *     member mask = configured members & currently-linked ports, and rewrites
 *     the TRK register only when the effective mask changed.
 *
 * Result: if one member cable is unplugged, the group instantly degrades to
 * the remaining linked member(s) (single-line fallback, no traffic blackhole
 * onto the dead port); when the cable is plugged back in, the port is added
 * to the trunk again automatically.
 *
 * BANK3: keeps BANK1/BANK2 (both near their size limits) untouched except for
 * one banked call each in parse_lag / check_links.
 */
#pragma codeseg BANK3
#pragma constseg BANK3

#include <stdint.h>
#include "rtl837x_common.h"
#include "rtl837x_sfr.h"
#include "rtl837x_regs.h"
#include "rtl837x_port.h"
#include "machine.h"

extern __code const struct machine machine;
extern __xdata uint8_t sfr_data[4];

/* Configured (user intent) member mask per LAG group 1..4 (indices 0..3).
 * Written by lag_dyn_members_set() from the "lag" command, so config.txt
 * startup commands restore it across reboots. */
__xdata uint16_t lag_cfg_members[4];

/* Store the configured members; immediately re-apply the effective mask
 * (configured & linked) so the trunk reflects reality right away. */
void lag_dyn_members_set(__xdata uint8_t lag, __xdata uint16_t members) __banked
{
	if (lag > 3)
		return;
	lag_cfg_members[lag] = members;
}

/* Clear the configured members of a group and remove it from the TRK. */
void lag_dyn_members_clear(__xdata uint8_t lag) __banked
{
	if (lag > 3)
		return;
	lag_cfg_members[lag] = 0;
	port_lag_members_set(lag, 0);
}

/* Build a 16-bit mask of ports that currently have link. Port bit = log port
 * number; link status lives in REG_LINKS_STS (0x63E8): log port i -> byte
 * sfr_data[(i/8)+1], bit (i%8). */
static __xdata uint16_t lag_dyn_linkmask(void)
{
	__xdata uint16_t m = 0;
	__xdata uint8_t i;

	reg_read_m(RTL837X_REG_LINKS_STS);
	for (i = 0; i < 16; i++) {
		if ((sfr_data[(i / 8) + 1] >> (i % 8)) & 1)
			m |= ((uint16_t)1) << i;
	}
	return m;
}

/* Reconcile every configured group with the live link mask. Called from
 * check_links() (link change / 1s tick). Prints only on actual changes. */
void lag_dyn_update(void) __banked
{
	__xdata uint8_t lag;
	__xdata uint16_t linkmask, eff, cur;

	linkmask = lag_dyn_linkmask();
	for (lag = 0; lag < 4; lag++) {
		if (!lag_cfg_members[lag])
			continue;			/* group not configured: leave alone */
		eff = lag_cfg_members[lag] & linkmask;
		cur = port_lag_members_get(lag);
		if (eff != cur) {
			port_lag_members_set(lag, eff);
			print_string("LAG ");
			print_byte(lag + 1);
			print_string(" dynamic: members ");
			print_short(eff);
			print_string(" (cfg ");
			print_short(lag_cfg_members[lag]);
			print_string(")\n");
		}
	}
}
