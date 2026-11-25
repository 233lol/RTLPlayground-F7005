/*
 * rtl837x_sec.c -- Security & management features for RTL8372 (FG-4GT-2SX)
 *
 * Three independent, switchable features.  Each one OFF costs zero chip
 * cycles (registers are zeroed / ports not enabled).
 *
 *   1. ACL access control  -- on-chip 96-entry TCAM, same ITA table
 *      mechanism as the existing L2 table code.  Two templates:
 *        tpl 0 (MAC):  DMAC0..2 SMAC0..2 EtherType
 *        tpl 1 (IPv4): SIP0..1 DIP0..1 IPTOSPROTO L4SPORT L4DPORT
 *      8 user rules (slots 0-7), action permit / drop, per-rule port mask.
 *
 *   2. Storm control -- hardware broadcast / multicast / unknown-unicast /
 *      unknown-multicast meters, per-class rate (kbps) via shared meters 0-3.
 *
 *   3. NTP client -- SNTP v3 over UDP/123 on the uIP stack.  Wall clock is
 *      RAM-only (this chip has no RTC): it advances locally after the first
 *      successful sync and is lost on power-off.
 *
 * Config is persisted by the normal mechanism: CLI commands (`storm`,
 * `acl`, `ntp`) executed through the web/console are saved into config.txt
 * and replayed at boot.
 *
 * BANK3: keeps BANK1 (httpd+pages, ~full) and BANK2 (CLI, ~full) down to a
 * single dispatch call each.
 */
#pragma codeseg BANK3
#pragma constseg BANK3

#include <stdint.h>
#include "rtl837x_common.h"
#include "rtl837x_regs.h"
#include "rtl837x_sfr.h"
#include "uip/uip.h"
#include "cmd_parser.h"

extern __code const struct machine machine;
extern __xdata uint8_t cmd_buffer[];
extern __xdata uint8_t sfr_data[4];

/* ------------------------------------------------------------------ */
/* Register map (addresses verified live on the RTL8372)              */
/* ------------------------------------------------------------------ */
#define SEC_ACL_CTRL		0x4810	/* bit0 = table reset        */
#define SEC_ACL_PORT_EN		0x4818	/* bit = port, TCAM consulted*/
#define SEC_ACL_UNMATCH		0x481C	/* bit = port, 1=permit miss */
#define SEC_ACL_TPL0		0x4820	/* template 0: FILED0..3     */
#define SEC_ACL_TPL0_H		0x4824	/* template 0: FILED4..7     */
#define SEC_ACL_TPL1		0x4828	/* template 1: FILED0..3     */
#define SEC_ACL_TPL1_H		0x482C	/* template 1: FILED4..7     */
#define SEC_ACL_ACT_CTRL		0x4848	/* + (rule<<2), FWD bit 5    */

#define SEC_ITA_CTRL		0x5CAC
#define SEC_ITA_WDATA		0x5CB8	/* + (i<<2), i=0..4         */
#define SEC_ITA_RDATA		0x5CCC	/* + (i<<2), i=0..2         */

#define SEC_TLB_TYPE_ACLRULE	1
#define SEC_TLB_TYPE_ACLACT	2
#define SEC_ACLRULE_CARE	0
#define SEC_ACLRULE_DATA	1
#define SEC_RULE_VALIDBIT	21

/* Field-type encodings for the template registers. */
#define SEC_FT_DMAC0		0x00
#define SEC_FT_DMAC1		0x01
#define SEC_FT_DMAC2		0x02
#define SEC_FT_SMAC0		0x03
#define SEC_FT_SMAC1		0x04
#define SEC_FT_SMAC2		0x05
#define SEC_FT_ETHERTYPE		0x06
#define SEC_FT_IP4SIP0		0x10
#define SEC_FT_IP4SIP1		0x11
#define SEC_FT_IP4DIP0		0x12
#define SEC_FT_IP4DIP1		0x13
#define SEC_FT_IPTOSPROTO		0x34
#define SEC_FT_L4SPORT		0x35
#define SEC_FT_L4DPORT		0x36
#define SEC_FT_SELECT00		0x40
#define SEC_FT_SELECT15		0x4F

/* Storm control (verified live on RTL8372). */
#define SEC_ST_BCAST_CTRL	0x54E4
#define SEC_ST_MCAST_CTRL	0x54E8
#define SEC_ST_UNU_CTRL		0x54EC	/* unknown unicast */
#define SEC_ST_UNM_CTRL		0x54F0	/* unknown multicast */
#define SEC_ST_BCAST_MIDX	0x54F4
#define SEC_ST_MCAST_MIDX	0x54FC
#define SEC_ST_UNU_MIDX		0x5504
#define SEC_ST_UNM_MIDX		0x550C
#define SEC_METER_RATE		0x5CF0	/* + (idx<<2), 24-bit kbps  */
#define SEC_METER_BURST		0x5DF0	/* + (idx<<2)               */
#define SEC_METER_MODE		0x5EF0	/* bit per meter: 0=kbps    */

#define SEC_PORTS		0x3F	/* 6 copper ports 0..5      */

/* ------------------------------------------------------------------ */
/* Configuration (persisted by config.txt command replay)             */
/* ------------------------------------------------------------------ */
__xdata uint8_t storm_en;		/* 0/1                       */
__xdata uint8_t storm_ports;		/* bit0..5                   */
__xdata uint16_t storm_rate[4];		/* kbps: bcast, mcast, unu, unm */

__xdata uint8_t acl_en;			/* 0/1                       */
__xdata uint8_t acl_ports;		/* bit0..5                   */

struct sec_acl_rule {
	uint8_t en;		/* rule slot enabled           */
	uint8_t tpl;		/* 0=MAC, 1=IPv4              */
	uint8_t act;		/* 0=permit, 1=drop           */
	uint8_t care;		/* bit0..6: field participates */
	uint8_t ports;		/* bit0..5                    */
	uint16_t f[7];		/* field values               */
};
__xdata struct sec_acl_rule acl_rules[8];

__xdata uint8_t ntp_en;			/* 0/1                       */
__xdata uint8_t ntp_srv[4];		/* server IP                 */
__xdata uint32_t ntp_iv;		/* resync interval, seconds  */
__xdata uint8_t ntp_synced;		/* 1 after first good reply  */
__xdata uint32_t ntp_epoch;		/* UNIX seconds (RAM only)   */
__xdata uint32_t ntp_countdown;		/* seconds to next request   */
struct uip_udp_conn __xdata * __xdata ntp_conn;	/* 0 = no UDP socket      */
__xdata uint8_t ntp_pending;		/* request in flight         */

static __xdata uint8_t acl_tpl_done;	/* templates written once    */

/* uint32 decimal parse for `ntp interval` (supports up to 86400). */
__xdata uint32_t atoi_results_u32;
static __xdata uint8_t sec_ai_cnt;
static uint8_t __xdata * __xdata sec_ai_ptr;
uint32_t atoi_u32(__xdata uint8_t idx)
{
	sec_ai_cnt = 0;
	atoi_results_u32 = 0;
	sec_ai_ptr = &cmd_buffer[idx];
	while (1) {
		uint8_t val = *sec_ai_ptr++ - '0';
		if (val > 9)
			break;
		if (atoi_results_u32 > 99999 || sec_ai_cnt >= 6)
			return 0;
		atoi_results_u32 = (atoi_results_u32 * 10) + val;
		sec_ai_cnt++;
	}
	return sec_ai_cnt;
}

/* Working scratch for the rule writer (16-bit fields). */
static __xdata uint16_t acl_care_f[8];
static __xdata uint16_t acl_data_f[8];
static __xdata uint32_t acl_cw[5];
static __xdata uint32_t acl_dw[5];
static __xdata uint32_t acl_tmp_cs, acl_tmp_ds;
static __xdata uint8_t sec_tmp_buf[10];
static __xdata uint8_t sec_tmp_i;
static __xdata uint8_t sec_a_idx, sec_a_tpl, sec_a_act, sec_a_ports, sec_a_care;
static __xdata uint16_t sec_a_f0, sec_a_f1, sec_a_f2, sec_a_f3, sec_a_f4, sec_a_f5, sec_a_f6;
static __xdata uint8_t sec_i, sec_j;
static __xdata uint32_t sec_ri;
static struct sec_acl_rule __xdata * __xdata sec_rp;
static __xdata uint8_t sec_cls, sec_port, sec_en;
static __xdata uint8_t ntp_i;
static uint8_t __xdata * __xdata ntp_p;
static __xdata uint32_t ntp_sec;
static uint8_t __xdata * __xdata ntp_rx;

/* ------------------------------------------------------------------ */
/* Tiny JSON writers (BANK3-local, so page_impl.c stays untouched).   */
/* ------------------------------------------------------------------ */
extern __xdata uint8_t outbuf[TCP_OUTBUF_SIZE];
extern __xdata uint16_t slen;

__code const char SEC_JSON_HDR[] =
	"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/json\r\n\r\n";

static void sec_ch(char c)
{
	outbuf[slen++] = c;
}

static void sec_str(__code const char *s)
{
	while (*s)
		outbuf[slen++] = *s++;
}

static void sec_bool(__xdata uint8_t b)
{
	sec_ch(b ? '1' : '0');
}

static void sec_u16(__xdata uint16_t v)
{
	sec_tmp_i = 0;
	do {
		sec_tmp_buf[sec_tmp_i++] = (uint8_t)('0' + v % 10);
		v /= 10;
	} while (v);
	while (sec_tmp_i)
		sec_ch(sec_tmp_buf[--sec_tmp_i]);
}

static void sec_u32(__xdata uint32_t v)
{
	sec_tmp_i = 0;
	do {
		sec_tmp_buf[sec_tmp_i++] = (uint8_t)('0' + v % 10);
		v /= 10;
	} while (v);
	while (sec_tmp_i)
		sec_ch(sec_tmp_buf[--sec_tmp_i]);
}

static void sec_hex8(uint8_t v)
{
	__code const char *h = "0123456789ABCDEF";
	sec_ch(h[v >> 4]);
	sec_ch(h[v & 0xF]);
}

static void sec_hex16(uint16_t v)
{
	__code const char *h = "0123456789ABCDEF";
	sec_ch(h[(v >> 12) & 0xF]);
	sec_ch(h[(v >> 8) & 0xF]);
	sec_ch(h[(v >> 4) & 0xF]);
	sec_ch(h[v & 0xF]);
}

/* ------------------------------------------------------------------ */
/* ITA table engine (same mechanism as the L2 table code)             */
/* ------------------------------------------------------------------ */
static void sec_acl_wait(void)
{
	reg_read_m(SEC_ITA_CTRL);
	while (sfr_data[0] & 1)
		reg_read_m(SEC_ITA_CTRL);
}

static __xdata uint32_t sec_exec_val;
static void sec_acl_exec(__xdata uint16_t addr, __xdata uint8_t type,
			 __xdata uint8_t act)
{
	sec_exec_val = (((uint32_t)addr) << 16) |
		(((uint32_t)type) << 8) | (((uint32_t)act) << 1) | 1;
	REG_SET(SEC_ITA_CTRL, sec_exec_val);
	sec_acl_wait();
}

/* ------------------------------------------------------------------ */
/* ACL                                                               */
/* ------------------------------------------------------------------ */
static void sec_acl_templates(void)
{
	REG_SET(SEC_ACL_TPL0,
		(uint32_t)SEC_FT_DMAC0 | ((uint32_t)SEC_FT_DMAC1 << 8) |
		((uint32_t)SEC_FT_DMAC2 << 16) | ((uint32_t)SEC_FT_SMAC0 << 24));
	REG_SET(SEC_ACL_TPL0_H,
		(uint32_t)SEC_FT_SMAC1 | ((uint32_t)SEC_FT_SMAC2 << 8) |
		((uint32_t)SEC_FT_ETHERTYPE << 16) | ((uint32_t)SEC_FT_SELECT15 << 24));
	REG_SET(SEC_ACL_TPL1,
		(uint32_t)SEC_FT_IP4SIP0 | ((uint32_t)SEC_FT_IP4SIP1 << 8) |
		((uint32_t)SEC_FT_IP4DIP0 << 16) | ((uint32_t)SEC_FT_IP4DIP1 << 24));
	REG_SET(SEC_ACL_TPL1_H,
		(uint32_t)SEC_FT_IPTOSPROTO | ((uint32_t)SEC_FT_L4SPORT << 8) |
		((uint32_t)SEC_FT_L4DPORT << 16) | ((uint32_t)SEC_FT_SELECT00 << 24));
	/* Default: packets that match no rule are forwarded. */
	REG_SET(SEC_ACL_UNMATCH, SEC_PORTS);
	acl_tpl_done = 1;
}

/* Invalidate a rule slot (valid bit cleared, action zeroed). */
static void sec_acl_clear(__xdata uint8_t idx)
{
	REG_SET(SEC_ITA_WDATA + 16, 0);		/* WDATA4: rule_info, valid=0 */
	sec_acl_exec((SEC_ACLRULE_DATA << 7) | idx, SEC_TLB_TYPE_ACLRULE, 1);
	REG_SET(SEC_ITA_WDATA, 0);			/* action words 0..2 */
	REG_SET(SEC_ITA_WDATA + 4, 0);
	REG_SET(SEC_ITA_WDATA + 8, 0);
	sec_acl_exec(idx, SEC_TLB_TYPE_ACLACT, 1);
	REG_SET(SEC_ACL_ACT_CTRL + (idx << 2), 0);
}

/* Write one rule slot from acl_rules[sec_a_idx]. */
static void sec_acl_write(void)
{
	__xdata struct sec_acl_rule *r = &acl_rules[sec_a_idx];

	for (sec_i = 0; sec_i < 7; sec_i++) {
		acl_care_f[sec_i] = (r->care & (1 << sec_i)) ? 0xFFFF : 0;
		acl_data_f[sec_i] = r->f[sec_i];
	}
	acl_care_f[7] = 0;
	acl_data_f[7] = 0;

	/* rule_info: templateIdx (0..2), activePmsk (11..20). */
	sec_ri = (uint32_t)(r->tpl & 7) | ((uint32_t)(r->ports & 0x3F) << 11);

	/* Pack the 8x16-bit fields + rule_info into 5x32-bit words. */
	acl_dw[0] = acl_data_f[0] | ((uint32_t)acl_data_f[1] << 16);
	acl_dw[1] = acl_data_f[2] | ((uint32_t)acl_data_f[3] << 16);
	acl_dw[2] = acl_data_f[4] | ((uint32_t)acl_data_f[5] << 16);
	acl_dw[3] = acl_data_f[6] | ((uint32_t)acl_data_f[7] << 16);
	acl_dw[4] = sec_ri;
	acl_cw[0] = acl_care_f[0] | ((uint32_t)acl_care_f[1] << 16);
	acl_cw[1] = acl_care_f[2] | ((uint32_t)acl_care_f[3] << 16);
	acl_cw[2] = acl_care_f[4] | ((uint32_t)acl_care_f[5] << 16);
	acl_cw[3] = acl_care_f[6] | ((uint32_t)acl_care_f[7] << 16);
	acl_cw[4] = 0x07 | ((uint32_t)0x3F << 11);	/* care: tpl + pmsk */

	/* Realtek SMI care/data encoding: per byte,
	 * care_smi = ~care | ~data, data_smi = ~care | data. */
	for (sec_i = 0; sec_i < 5; sec_i++) {
		acl_tmp_cs = 0;
		acl_tmp_ds = 0;
		for (sec_j = 0; sec_j < 4; sec_j++) {
			__xdata uint8_t cb = (acl_cw[sec_i] >> (sec_j * 8)) & 0xFF;
			__xdata uint8_t db = (acl_dw[sec_i] >> (sec_j * 8)) & 0xFF;
			acl_tmp_cs |= ((uint32_t)(uint8_t)(~(cb) | ~(db))) << (sec_j * 8);
			acl_tmp_ds |= ((uint32_t)(uint8_t)(~(cb) | (db))) << (sec_j * 8);
		}
		acl_cw[sec_i] = acl_tmp_cs;
		acl_dw[sec_i] = acl_tmp_ds;
	}

	/* 1) invalidate slot first. */
	sec_acl_clear(sec_a_idx);

	/* 2) write care bits (5 words). */
	for (sec_i = 0; sec_i < 5; sec_i++)
		REG_SET(SEC_ITA_WDATA + (sec_i << 2), acl_cw[sec_i]);
	sec_acl_exec((SEC_ACLRULE_CARE << 7) | sec_a_idx, SEC_TLB_TYPE_ACLRULE, 1);

	/* 3) write data bits + valid. */
	for (sec_i = 0; sec_i < 5; sec_i++)
		REG_SET(SEC_ITA_WDATA + (sec_i << 2), acl_dw[sec_i]);
	REG_SET(SEC_ITA_WDATA + 16, acl_dw[4] | (1UL << SEC_RULE_VALIDBIT));
	sec_acl_exec((SEC_ACLRULE_DATA << 7) | sec_a_idx, SEC_TLB_TYPE_ACLRULE, 1);

	/* 4) action: permit = forward (FWD ctrl + copy); drop = nothing. */
	if (r->act == 0) {
		REG_SET(SEC_ITA_WDATA, 0);
		REG_SET(SEC_ITA_WDATA + 4, (uint32_t)0x3F << 21); /* fwdPmsk */
		REG_SET(SEC_ITA_WDATA + 8, 0);
		REG_SET(SEC_ACL_ACT_CTRL + (sec_a_idx << 2), 0x20);	/* FWD bit5 */
	} else {
		REG_SET(SEC_ITA_WDATA, 0);
		REG_SET(SEC_ITA_WDATA + 4, 0);
		REG_SET(SEC_ITA_WDATA + 8, 0);
		REG_SET(SEC_ACL_ACT_CTRL + (sec_a_idx << 2), 0);	/* drop */
	}
	sec_acl_exec(sec_a_idx, SEC_TLB_TYPE_ACLACT, 1);
}

/* Re-apply the whole ACL configuration.  Called by the CLI and at boot
 * through the config replay.  OFF => PORT_EN=0, TCAM never consulted. */
void acl_apply(void) __banked
{
	if (!acl_tpl_done)
		sec_acl_templates();

	if (!acl_en) {
		REG_SET(SEC_ACL_PORT_EN, 0);
		REG_SET(SEC_ACL_UNMATCH, 0);
		return;
	}

	for (sec_i = 0; sec_i < 8; sec_i++) {
		if (acl_rules[sec_i].en) {
			sec_a_idx = sec_i;
			sec_acl_write();
		} else
			sec_acl_clear(sec_i);
	}
	REG_SET(SEC_ACL_UNMATCH, SEC_PORTS);
	REG_SET(SEC_ACL_PORT_EN, acl_ports & SEC_PORTS);
}

/* ------------------------------------------------------------------ */
/* Storm control                                                      */
/* ------------------------------------------------------------------ */
static void sec_storm_midx(__xdata uint16_t addr, __xdata uint8_t port,
			   __xdata uint8_t idx)
{
	__xdata uint8_t grp = port / 5;		/* port 5 lives in reg +4 */
	__xdata uint8_t off = (port % 5) * 6;

	__xdata uint8_t v;

	reg_read_m(addr + (grp << 2));
	v = (uint8_t)(sfr_data[off / 8] & ~(uint8_t)(0x3F << (off % 8)));
	v |= (uint8_t)(idx << (off % 8));
	sfr_data[off / 8] = v;
	reg_write_m(addr + (grp << 2));
}

static void sec_storm_enbit(__xdata uint16_t addr, __xdata uint8_t port,
			    __xdata uint8_t en)
{
	reg_read_m(addr);
	if (en)
		sfr_data[port / 8] |= (uint8_t)(1 << (port % 8));
	else
		sfr_data[port / 8] &= (uint8_t)~(1 << (port % 8));
	reg_write_m(addr);
}

/* Re-apply storm control.  OFF => all enable bits cleared, meters zeroed. */
void storm_apply(void) __banked
{
	for (sec_cls = 0; sec_cls < 4; sec_cls++) {
		REG_SET(SEC_METER_RATE + (sec_cls << 2),
			storm_en ? storm_rate[sec_cls] : (uint32_t)0);
		REG_SET(SEC_METER_BURST + (sec_cls << 2), 0x2000);
		/* mode bit = 0 (kbps). */
		reg_read_m(SEC_METER_MODE + ((sec_cls >> 5) << 2));
		sfr_data[(sec_cls % 32) / 8] &= (uint8_t)~(1 << ((sec_cls % 32) % 8));
		reg_write_m(SEC_METER_MODE + ((sec_cls >> 5) << 2));
	}

	for (sec_port = 0; sec_port < 6; sec_port++) {
		sec_en = storm_en &&
			(storm_ports & ((uint8_t)1 << sec_port));
		sec_storm_midx(SEC_ST_BCAST_MIDX, sec_port, 0);
		sec_storm_midx(SEC_ST_MCAST_MIDX, sec_port, 1);
		sec_storm_midx(SEC_ST_UNU_MIDX, sec_port, 2);
		sec_storm_midx(SEC_ST_UNM_MIDX, sec_port, 3);
		sec_storm_enbit(SEC_ST_BCAST_CTRL, sec_port, sec_en);
		sec_storm_enbit(SEC_ST_MCAST_CTRL, sec_port, sec_en);
		sec_storm_enbit(SEC_ST_UNU_CTRL, sec_port, sec_en);
		sec_storm_enbit(SEC_ST_UNM_CTRL, sec_port, sec_en);
	}
}

/* ------------------------------------------------------------------ */
/* NTP client (SNTP v3, UDP/123)                                      */
/* ------------------------------------------------------------------ */
__xdata uip_ipaddr_t ntp_server_ip;

static void ntp_open(void)
{
	uip_ipaddr(ntp_server_ip, ntp_srv[0], ntp_srv[1], ntp_srv[2],
		   ntp_srv[3]);
	ntp_conn = uip_udp_new(&ntp_server_ip, HTONS(123));
}

static void ntp_send_request(void)
{
	if (!ntp_conn)
		ntp_open();
	if (!ntp_conn)
		return;

	ntp_p = (__xdata uint8_t *)uip_appdata;
	for (ntp_i = 0; ntp_i < 48; ntp_i++)
		ntp_p[ntp_i] = 0;
	ntp_p[0] = 0x1B;		/* LI=0 VN=3 Mode=3 */
	ntp_p[1] = 0;		/* stratum: 0 in request */
	/* Leave the transmit timestamp zeroed: most servers still reply. */
	uip_udp_send(48);
	ntp_pending = 1;
}

/* Called once per second from check_links(). */
void ntp_tick(void) __banked
{
	if (!ntp_en)
		return;

	if (ntp_synced)
		ntp_epoch++;

	if (ntp_countdown) {
		ntp_countdown--;
		if (ntp_countdown == 0 && !ntp_pending)
			ntp_send_request();
	}
}

/* Called from udp_callbacks() on every received UDP datagram. */
void ntp_callback(__xdata uint16_t lport) __banked
{
	if (!ntp_conn || !ntp_en || !ntp_pending)
		return;
	if (lport != ntp_conn->lport)
		return;
	if (!uip_newdata())
		return;

	ntp_rx = (__xdata uint8_t *)uip_appdata;
	/* Transmit timestamp, bytes 40..43 = seconds (NTP era 0). */
	if (ntp_rx[40] & 0x80) {			/* LI != 0: clock unsync */
		ntp_pending = 0;
		ntp_countdown = ntp_iv ? ntp_iv : 3600;
		return;
	}
	ntp_sec = ((uint32_t)ntp_rx[40] << 24) | ((uint32_t)ntp_rx[41] << 16) |
	      ((uint32_t)ntp_rx[42] << 8) | ntp_rx[43];
	if (ntp_sec > 2208988800UL)			/* NTP -> UNIX */
		ntp_epoch = ntp_sec - 2208988800UL;
	ntp_synced = 1;
	ntp_pending = 0;
	ntp_countdown = ntp_iv ? ntp_iv : 3600;
}

/* ------------------------------------------------------------------ */
/* JSON endpoint /sec.json                                            */
/* ------------------------------------------------------------------ */
void send_sec(void) __banked
{
	slen = strtox(outbuf, (__code const char *)SEC_JSON_HDR);
	sec_str("{\"storm\":{\"en\":");
	sec_bool(storm_en);
	sec_str(",\"ports\":\"");
	sec_hex8(storm_ports);
	sec_str("\",\"rate\":\"");
	for (sec_i = 0; sec_i < 4; sec_i++) {
		if (sec_i)
			sec_ch(',');
		sec_u16(storm_rate[sec_i]);
	}
	sec_str("\"},\"acl\":{\"en\":");
	sec_bool(acl_en);
	sec_str(",\"ports\":\"");
	sec_hex8(acl_ports);
	sec_str("\",\"rules\":[");
	for (sec_i = 0; sec_i < 8; sec_i++) {
		sec_rp = &acl_rules[sec_i];
		sec_ch('{');
		sec_str("\"en\":");
		sec_bool(sec_rp->en);
		sec_str(",\"tp\":");
		sec_bool(sec_rp->tpl);
		sec_str(",\"ac\":");
		sec_bool(sec_rp->act);
		sec_str(",\"cr\":\"");
		sec_hex8(sec_rp->care);
		sec_str("\",\"po\":\"");
		sec_hex8(sec_rp->ports);
		sec_str("\",\"f\":\"");
		for (sec_j = 0; sec_j < 7; sec_j++) {
			sec_hex16(sec_rp->f[sec_j]);
		}
		sec_str("\"}");
		if (sec_i != 7)
			sec_ch(',');
	}
	sec_str("]},\"ntp\":{\"en\":");
	sec_bool(ntp_en);
	sec_str(",\"ip\":\"");
	for (sec_i = 0; sec_i < 4; sec_i++) {
		if (sec_i)
			sec_ch('.');
		sec_u16(ntp_srv[sec_i]);
	}
	sec_str("\",\"iv\":");
	sec_u16(ntp_iv);
	sec_str(",\"sy\":");
	sec_bool(ntp_synced);
	sec_str(",\"now\":");
	sec_u32(ntp_epoch);
	sec_ch('}');
	sec_ch('}');
}
