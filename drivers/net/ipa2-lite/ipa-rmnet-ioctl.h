/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Private ioctl interface of the downstream Qualcomm rmnet_ipa driver.
 *
 * The vendor data daemon (netmgrd) configures the IPA modem endpoints
 * through these SIOCDEVPRIVATE ioctls on the rmnet_ipa0 interface before
 * it creates rmnet links on top of it. The numbers and layouts below are
 * fixed by that userspace and must not change.
 */

#ifndef _IPA2_LITE_RMNET_IOCTL_H_
#define _IPA2_LITE_RMNET_IOCTL_H_

#include <linux/if.h>
#include <linux/sockios.h>
#include <linux/types.h>

#define RMNET_MODE_NONE				0x00
#define RMNET_MODE_LLP_IP			0x02

#define RMNET_IOCTL_SET_LLP_ETHERNET		(SIOCDEVPRIVATE + 1)
#define RMNET_IOCTL_SET_LLP_IP			(SIOCDEVPRIVATE + 2)
#define RMNET_IOCTL_GET_LLP			(SIOCDEVPRIVATE + 3)
#define RMNET_IOCTL_SET_QOS_ENABLE		(SIOCDEVPRIVATE + 4)
#define RMNET_IOCTL_SET_QOS_DISABLE		(SIOCDEVPRIVATE + 5)
#define RMNET_IOCTL_GET_QOS			(SIOCDEVPRIVATE + 6)
#define RMNET_IOCTL_GET_OPMODE			(SIOCDEVPRIVATE + 7)
#define RMNET_IOCTL_OPEN			(SIOCDEVPRIVATE + 8)
#define RMNET_IOCTL_CLOSE			(SIOCDEVPRIVATE + 9)
#define RMNET_IOCTL_FLOW_ENABLE			(SIOCDEVPRIVATE + 10)
#define RMNET_IOCTL_FLOW_DISABLE		(SIOCDEVPRIVATE + 11)
#define RMNET_IOCTL_FLOW_SET_HNDL		(SIOCDEVPRIVATE + 12)
#define RMNET_IOCTL_EXTENDED			(SIOCDEVPRIVATE + 13)

/* Sub-commands of RMNET_IOCTL_EXTENDED */
#define RMNET_IOCTL_GET_SUPPORTED_FEATURES	0x0000
#define RMNET_IOCTL_SET_MRU			0x0001
#define RMNET_IOCTL_GET_MRU			0x0002
#define RMNET_IOCTL_GET_EPID			0x0003
#define RMNET_IOCTL_GET_DRIVER_NAME		0x0004
#define RMNET_IOCTL_ADD_MUX_CHANNEL		0x0005
#define RMNET_IOCTL_SET_EGRESS_DATA_FORMAT	0x0006
#define RMNET_IOCTL_SET_INGRESS_DATA_FORMAT	0x0007
#define RMNET_IOCTL_SET_AGGREGATION_COUNT	0x0008
#define RMNET_IOCTL_GET_AGGREGATION_COUNT	0x0009
#define RMNET_IOCTL_SET_AGGREGATION_SIZE	0x000a
#define RMNET_IOCTL_GET_AGGREGATION_SIZE	0x000b
#define RMNET_IOCTL_FLOW_CONTROL		0x000c
#define RMNET_IOCTL_GET_DFLT_CONTROL_CHANNEL	0x000d
#define RMNET_IOCTL_GET_HWSW_MAP		0x000e
#define RMNET_IOCTL_SET_RX_HEADROOM		0x000f
#define RMNET_IOCTL_GET_EP_PAIR			0x0010
#define RMNET_IOCTL_GET_SG_SUPPORT		0x0017

#define RMNET_IOCTL_FEAT_NOTIFY_MUX_CHANNEL	BIT(0)
#define RMNET_IOCTL_FEAT_SET_EGRESS_DATA_FORMAT	BIT(1)
#define RMNET_IOCTL_FEAT_SET_INGRESS_DATA_FORMAT BIT(2)

#define RMNET_IOCTL_EGRESS_FORMAT_AGGREGATION	BIT(2)
#define RMNET_IOCTL_EGRESS_FORMAT_CHECKSUM	BIT(4)

#define RMNET_IOCTL_INGRESS_FORMAT_CHECKSUM	BIT(4)
#define RMNET_IOCTL_INGRESS_FORMAT_AGG_DATA	BIT(5)

struct rmnet_ioctl_extended_s {
	__u32 extended_ioctl;
	union {
		__u32 data;
		__s8 if_name[IFNAMSIZ];
		struct {
			__u32 mux_id;
			__s8 vchannel_name[IFNAMSIZ];
		} rmnet_mux_val;
		struct {
			__u8 flow_mode;
			__u8 mux_id;
		} flow_control_prop;
		struct {
			__u32 consumer_pipe_num;
			__u32 producer_pipe_num;
		} ipa_ep_pair;
		struct {
			__u32 __data;
			__u32 agg_size;
			__u32 agg_count;
		} ingress_format;
	} u;
};

struct rmnet_ioctl_data_s {
	union {
		__u32 operation_mode;
		__u32 tcm_handle;
	} u;
};

#endif /* _IPA2_LITE_RMNET_IOCTL_H_ */
