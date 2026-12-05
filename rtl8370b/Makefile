#
# swconfig driver for the RTL8370B switch of the Comtrend JRDU4311.
# Built on the Realtek RTL8367C-family SDK that the mediatek target ships.
#
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=rtl8370b
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

RTK_SDK:=$(TOPDIR)/target/linux/mediatek/files/drivers/net/phy/rtk/rtl8367c

define KernelPackage/switch-rtl8370b
  SUBMENU:=Network Devices
  TITLE:=Realtek RTL8370B swconfig driver (Comtrend JRDU4311)
  DEPENDS:=@TARGET_rtl819x
  FILES:=$(PKG_BUILD_DIR)/rtl8370b.ko
  AUTOLOAD:=$(call AutoLoad,30,rtl8370b,1)
endef

define KernelPackage/switch-rtl8370b/description
  swconfig driver for the RTL8370B switch of the Comtrend JRDU4311. It uses
  the Realtek RTL8367C-family SDK on a GPIO bit-banged SMI bus, initialises
  the switch at load time and exposes ports, VLANs, link state and MIB
  counters to swconfig and LuCI.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
	$(CP) $(RTK_SDK) $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
endef

$(eval $(call KernelPackage,switch-rtl8370b))
