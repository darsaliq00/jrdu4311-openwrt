# Kbuild file for the RTL8370B swconfig module. The Realtek RTL8367C SDK is
# copied into rtl8367c/ by the package Makefile (Build/Prepare).
obj-m := rtl8370b.o

RTK_SDK_OBJS := acl cpu dot1x eee igmp interrupt l2 leaky led mirror oam \
	port ptp qos rate rldp rtk_switch stat storm svlan trap trunk vlan \
	rtl8367c_asicdrv rtl8367c_asicdrv_acl rtl8367c_asicdrv_cputag \
	rtl8367c_asicdrv_dot1x rtl8367c_asicdrv_eav rtl8367c_asicdrv_eee \
	rtl8367c_asicdrv_fc rtl8367c_asicdrv_green rtl8367c_asicdrv_hsb \
	rtl8367c_asicdrv_igmp rtl8367c_asicdrv_inbwctrl \
	rtl8367c_asicdrv_interrupt rtl8367c_asicdrv_led rtl8367c_asicdrv_lut \
	rtl8367c_asicdrv_meter rtl8367c_asicdrv_mib rtl8367c_asicdrv_mirror \
	rtl8367c_asicdrv_misc rtl8367c_asicdrv_oam rtl8367c_asicdrv_phy \
	rtl8367c_asicdrv_port rtl8367c_asicdrv_portIsolation \
	rtl8367c_asicdrv_qos rtl8367c_asicdrv_rldp rtl8367c_asicdrv_rma \
	rtl8367c_asicdrv_scheduling rtl8367c_asicdrv_storm \
	rtl8367c_asicdrv_svlan rtl8367c_asicdrv_trunking \
	rtl8367c_asicdrv_unknownMulticast rtl8367c_asicdrv_vlan

# smi.c is left out on purpose: rtl8370b_main.c provides smi_read/smi_write.
rtl8370b-objs := rtl8370b_main.o $(addprefix rtl8367c/,$(addsuffix .o,$(RTK_SDK_OBJS)))

# The SDK includes <string.h>; the kernel provides it as include/linux/string.h.
ccflags-y += -D_LITTLE_ENDIAN -I$(src)/rtl8367c/include -I$(srctree)/include/linux -Wno-error
