/*
 * rtl837x_lacp.c -- IEEE 802.3ad LACP support (receive probe, phase 2)
 *
 * Phase 1 (previous build) proved the RMA action register alone cannot
 * deliver LACPDUs to the 8051: with RMA index 0x02 set to trap-to-CPU the
 * LACP frame counter stayed at 0x00000000 (NAS transmitting 802.3ad PDUs).
 *
 * Phase 2 (this build) adds a second, independent delivery path: the L2
 * multicast table. The firmware's STP module already programs the BPDU
 * address 01:80:C2:00:00:00 into the L2MC table (rtl837x_stp.c,
 * stp_fdb_update -> port_l2mc_set) and receives BPDUs that way; its comment
 * explicitly notes LACPDUs are "always untagged, so per-PVID entries
 * suffice".  We mirror that exact mechanism for the LACP address
 * 01:80:C2:00:00:02: one L2MC entry per port PVID, steering the frames to
 * the CPU port only.
 *
 * If the L2MC entries make the counter rise, the full 802.3ad state machine
 * (Actor/Partner negotiation, Collecting/Distributing) becomes possible and
 * will be built on top of this file.
 *
 * Register map reference (RMA index i -> reg 0x4ECC + 4*i):
 *   index 0x02 (LACP) -> 0x4ED4, action in bits[5:4] (kept for A/B compare)
 *
 * BANK2: needs cmd_compare/atoi_* which live in BANK2 (cmd_parser.c).
 */
#pragma codeseg BANK2
#pragma constseg BANK2

#include <stdint.h>
#include "rtl837x_common.h"
#include "rtl837x_sfr.h"
#include "rtl837x_regs.h"
#include "rtl837x_port.h"
#include "machine.h"
#include "cmd_parser.h"

extern __code const struct machine machine;
extern __xdata uint8_t sfr_data[4];

/* cmd_parser.c exports these only as file-scope symbols; mirror the
 * declaration style used by rtl837x_stp.c (same bank, direct calls). */
extern __xdata uint8_t cmd_words_len;
extern __xdata uint8_t cmd_words_b[15];
extern __xdata uint16_t atoi_results_short;
extern __xdata uint8_t atoi_results_u8;
uint8_t cmd_compare(uint8_t start, __code const uint8_t * cmd);
uint8_t atoi_byte(uint8_t idx);

#define RTL837X_RMA02_CONF	0x4ed4	/* RMA index 0x02 (LACP) config reg */
#define RMA02_OP_SHIFT		4	/* action in bits[5:4] */
#define RMA_OP_FORWARD		0
#define RMA_OP_DROP		1
#define RMA_OP_TRAP		2

#define LACP_GROUP_MAC_LAST	0x02	/* 01:80:c2:00:00:02 */

__xdata uint32_t lacp_rx_cnt;
__xdata uint32_t lacp_cpu_cnt;	/* total frames that reached the CPU */
__xdata uint8_t  lacp_op;	/* action currently programmed into RMA02 */
__xdata uint8_t  lacp_l2mc;	/* L2MC steering entries active? */

/* Program the LACP RMA action. op: 0=forward, 1=drop, 2=trap-to-CPU. */
void lacp_set_op(uint8_t op)
{
	if (op > 3)
		return;
	lacp_op = op;
	REG_SET(RTL837X_RMA02_CONF, ((uint32_t)op) << RMA02_OP_SHIFT);
}

/* Program (on) or clear (off) the L2MC entries that steer the LACP group
 * MAC to the CPU port. on=1: pmask=CPU only; on=0: pmask=0 (no delivery). */
void lacp_l2mc_set(uint8_t on)
{
	uint16_t pmask = on ? PMASK_CPU : 0;
	uint8_t i;

	for (i = machine.min_port; i <= machine.max_port; i++)
		port_l2mc_set(LACP_GROUP_MAC_LAST, port_pvid_get(i), pmask);
	lacp_l2mc = on;
}

/* Called once at boot: trap LACP frames to the CPU and zero the counter. */
void lacp_setup(void) __banked
{
	lacp_rx_cnt = 0;
	lacp_cpu_cnt = 0;
	lacp_set_op(RMA_OP_TRAP);
	lacp_l2mc_set(1);
}

/* Called from handle_rx() whenever a frame addressed to the LACP group MAC
 * arrives at the CPU. Stage 2 still only counts; the state machine hooks here. */
void lacp_rx(void) __banked
{
	lacp_rx_cnt++;
}

/* Called from handle_rx() for every frame that reaches the CPU: proves the
 * CPU RX path is alive independently of LACP steering. */
void lacp_cpu_rx(void) __banked
{
	lacp_cpu_cnt++;
}

/* Read back the L2MC table via MAC lookup (same method the IGMP module
 * uses): search 01:80:c2:00:00:02 for each port PVID and print FOUND + index
 * + portmask, or NOT FOUND. This is the decisive check whether the entries
 * written by lacp_l2mc_set() actually exist in silicon. */
void lacp_l2mc_dump(void) __banked
{
	__xdata uint8_t i;
	__xdata uint16_t vid, idx, pmask;

	print_string("L2MC lookup 01:80:c2:00:00:02\n");
	for (i = machine.min_port; i <= machine.max_port; i++) {
		vid = port_pvid_get(i);
		do { reg_read_m(RTL837X_TBL_CTRL); } while (sfr_data[3] & 1);
		REG_WRITE(RTL837x_TBL_DATA_IN_A, 0xc2, 0x00, 0x00, LACP_GROUP_MAC_LAST);
		REG_WRITE(RTL837x_TBL_DATA_IN_B, 0x20 | (vid >> 8), vid, 0x01, 0x80);
		REG_WRITE(RTL837x_TBL_DATA_IN_C, 0, 0, 0, 0);
		REG_WRITE(RTL837X_TBL_CTRL, 0, 0, TBL_L2_UNICAST, TBL_EXECUTE);
		do { reg_read_m(RTL837X_TBL_CTRL); } while (sfr_data[3] & 1);
		reg_read_m(RTL837x_TBL_DATA_0);
		if (sfr_data[2] & 0x10) {
			idx = ((sfr_data[2] & 0xf) << 8) | sfr_data[3];
			reg_read_m(RTL837x_L2_DATA_OUT_B);
			pmask = sfr_data[0] >> 6;
			reg_read_m(RTL837x_L2_DATA_OUT_C);
			pmask |= ((uint16_t)sfr_data[3]) << 2;
			print_string("  port ");
			print_byte(i);
			print_string(" vid ");
			print_short(vid);
			print_string(" FOUND idx ");
			print_short(idx);
			print_string(" pmask ");
			print_short(pmask);
			write_char('\n');
		} else {
			print_string("  port ");
			print_byte(i);
			print_string(" vid ");
			print_short(vid);
			print_string(" NOT FOUND\n");
		}
	}
}

/* Console command: lacp count | lacp rx | lacp op | lacp reg |
 *                  lacp l2mcdump | lacp l2mc <0|1> | lacp mode <0|1|2|3>   */
void cmd_lacp(void) __banked
{
	if (cmd_words_len == 2 && cmd_compare(1, "count")) {
		print_string("LACP frames received: ");
		print_long(lacp_rx_cnt);
		write_char('\n');
	} else if (cmd_words_len == 2 && cmd_compare(1, "rx")) {
		print_string("CPU total frames received: ");
		print_long(lacp_cpu_cnt);
		write_char('\n');
	} else if (cmd_words_len == 2 && cmd_compare(1, "l2mcdump")) {
		lacp_l2mc_dump();
	} else if (cmd_words_len == 2 && cmd_compare(1, "op")) {
		print_string("RMA02 action: ");
		print_byte(lacp_op);
		print_string(" (0=fwd 1=drop 2=trap)\n");
	} else if (cmd_words_len == 2 && cmd_compare(1, "l2mc")) {
		print_string("L2MC steering: ");
		print_byte(lacp_l2mc);
		print_string(" (0=off 1=CPU)\n");
	} else if (cmd_words_len == 3 && cmd_compare(1, "l2mc")) {
		atoi_byte(cmd_words_b[2]);
		if (atoi_results_u8 > 1) {
			print_string("lacp l2mc <0|1>\n");
			return;
		}
		lacp_l2mc_set(atoi_results_u8);
		print_string("L2MC steering set to ");
		print_byte(lacp_l2mc);
		write_char('\n');
	} else if (cmd_words_len == 3 && cmd_compare(1, "mode")) {
		atoi_byte(cmd_words_b[2]);
		if (atoi_results_u8 > 3) {
			print_string("lacp mode <0|1|2|3>\n");
			return;
		}
		lacp_set_op(atoi_results_u8);
		print_string("RMA02 action set to ");
		print_byte(lacp_op);
		print_string(" (0=fwd 1=drop 2=trap)\n");
	} else if (cmd_words_len == 2 && cmd_compare(1, "reg")) {
		print_string("RMA02 0x4ed4: ");
		print_reg(0x4ed4);
		print_string("  RMA trap prio 0x4f1c: ");
		print_reg(0x4f1c);
		write_char('\n');
	} else {
		print_string("lacp count | lacp rx | lacp op | lacp reg | lacp l2mcdump | lacp l2mc <0|1> | lacp mode <0|1|2|3>\n");
	}
}
