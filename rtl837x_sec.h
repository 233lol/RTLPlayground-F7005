#ifndef _RTL837X_SEC_H_
#define _RTL837X_SEC_H_

/* Feature state (read-only from other banks). */
extern __xdata uint8_t storm_en;
extern __xdata uint8_t storm_ports;
extern __xdata uint16_t storm_rate[4];
extern __xdata uint8_t acl_en;
extern __xdata uint8_t acl_ports;
extern __xdata uint8_t ntp_en;
extern __xdata uint8_t ntp_srv[4];
extern __xdata uint16_t ntp_iv;
extern __xdata uint8_t ntp_synced;
extern __xdata uint32_t ntp_epoch;
extern __xdata uint8_t ntp_pending;
extern __xdata uint16_t ntp_countdown;

struct sec_acl_rule {
	uint8_t en;
	uint8_t tpl;
	uint8_t act;
	uint8_t care;
	uint8_t ports;
	uint16_t f[7];
};
extern __xdata struct sec_acl_rule acl_rules[8];

/* BANK3 entry points. */
void acl_apply(void) __banked;
void storm_apply(void) __banked;
void ntp_tick(void) __banked;
void ntp_callback(__xdata uint16_t lport) __banked;
void send_sec(void) __banked;

#endif
uint32_t atoi_u32(__xdata uint8_t idx) __banked;
extern __xdata uint32_t atoi_results_u32;
