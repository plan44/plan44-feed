# Copyright (c) 2020 plan44.ch / Lukas Zeller, Zurich, Switzerland
#
# Author: Lukas Zeller <luz@plan44.ch>

include $(TOPDIR)/rules.mk

# name
PKG_NAME:=p44ledchaintest
# version of what we are downloading
PKG_VERSION:=2.1
# version of this makefile
PKG_RELEASE:=8

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)
PKG_CONFIG_DEPENDS:=CONFIG_PACKAGE_kmod-p44-ws232
PKG_BUILD_DEPENDS:=PACKAGE_kmod-p44-ws232:p44-ws232
PKG_CHECK_FORMAT_SECURITY:=0

# MIPS16 support leads to strange "{standard input}: Assembler messages:", so we turn it off (not needed anyway)
PKG_USE_MIPS16:=0

include $(INCLUDE_DIR)/package.mk

TARGET_CPPFLAGS += -DENABLE_P44_WS232=$(if $(filter y m,$(CONFIG_PACKAGE_kmod-p44-ws232)),1,0)

define Package/$(PKG_NAME)
  DEPENDS:=$(C_DEPENDS)
	SECTION:=plan44
	CATEGORY:=plan44
	SUBMENU:=Utilities
	TITLE:=p44ledchaintest utility
	MAINTAINER:=luz@plan44.ch
endef

define Package/$(PKG_NAME)/description
  tool to (stress) test p44-ledchain and UART/WS232 LED outputs
endef


define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef


define Package/$(PKG_NAME)/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/$(PKG_NAME) $(1)/usr/bin/
endef

$(eval $(call BuildPackage,$(PKG_NAME)))
