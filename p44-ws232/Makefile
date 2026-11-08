# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=p44-ws232
PKG_VERSION:=1
PKG_RELEASE:=6
PKG_LICENSE:=GPL-2.0-only
PKG_BUILD_DIR:=$(KERNEL_BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define KernelPackage/p44-ws232
  SUBMENU:=Other modules
  TITLE:=RV1103B framed WS232 UART TX DMA
  DEPENDS:=@TARGET_rockchip_cortexa7 +libc +libgcc
  FILES:=$(PKG_BUILD_DIR)/p44-ws232.ko
endef

define KernelPackage/p44-ws232/description
  Exclusive RV1103B/DesignWare UART transmitter for complete pre-encoded
  WS232 frames, using one DMAengine transaction per frame. No tty interface
  or PIO fallback. Requires an opt-in DT node or an enabled unbound UART.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	+$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) \
		-Wall -Wextra -o $(PKG_BUILD_DIR)/p44ws232-send $(PKG_BUILD_DIR)/p44ws232-send.c
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) \
		-Wall -Wextra -o $(PKG_BUILD_DIR)/p44ws232-config $(PKG_BUILD_DIR)/p44ws232-config.c
endef

define Build/InstallDev
	$(INSTALL_DIR) $(1)/usr/include/linux
	$(INSTALL_DATA) ./src/p44ws232.h $(1)/usr/include/linux/
endef

define KernelPackage/p44-ws232/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/p44ws232-send $(1)/usr/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/p44ws232-config $(1)/usr/bin/
endef

$(eval $(call KernelPackage,p44-ws232))
