
#include "uip/uip.h"
#include "udp_apps.h"
#include "rtl837x_sec.h"

void udp_callbacks(void)
{
	dhcp_callback(uip_udp_conn->lport); 	// let the application decide if this is for it or not
	syslog_callback(uip_udp_conn->lport);	// let the application decide if this is for it or not
	ntp_callback(uip_udp_conn->lport);
}