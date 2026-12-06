#
# Hardware watchdog of the RTL8197F SoC (Comtrend JRDU4311), as a module.
#
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=rtl819x-wdt
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define KernelPackage/rtl819x-wdt
  SUBMENU:=Other modules
  TITLE:=RTL8197F hardware watchdog (Comtrend JRDU4311)
  DEPENDS:=@TARGET_rtl819x
  FILES:=$(PKG_BUILD_DIR)/rtl819x-wdt.ko
  AUTOLOAD:=$(call AutoLoad,10,rtl819x-wdt,1)
endef

define KernelPackage/rtl819x-wdt/description
  Hardware watchdog of the RTL8197F SoC. The hardware is kicked from an
  hrtimer while user space keeps pinging /dev/watchdog. It is loaded early
  (modules-boot.d) so that procd finds /dev/watchdog and uses it.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
endef

$(eval $(call KernelPackage,rtl819x-wdt))
