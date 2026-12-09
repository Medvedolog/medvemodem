include $(TOPDIR)/rules.mk

PKG_NAME:=luci-app-medvemodem
# the engine's version (the owner, 2026-10-17): one number for both packages, tests/test_bench_notes.py checks it
PKG_VERSION:=0.16.0_alpha1
PKG_RELEASE:=50
PKG_LICENSE:=GPL-3.0-only
PKG_MAINTAINER:=Medvedolog
# po2lmo from LuCI's host tools: the pages' Russian (po/ru) becomes the catalog LuCI reads (the owner, 2026-10-23)
PKG_BUILD_DEPENDS:=luci-base/host

include $(INCLUDE_DIR)/package.mk

define Package/luci-app-medvemodem
  SECTION:=luci
  CATEGORY:=LuCI
  SUBMENU:=3. Applications
  TITLE:=LuCI for the MedveModem modem manager
  PKGARCH:=all
  DEPENDS:=+luci-base +medvemodem
  # the engine of the same version only (the owner, 2026-10-17): the page and the ubus API it reads change together
  # luci-proto-*: the engine writes proto modemmanager, qmi and mbim, and without their LuCI protocols OpenWrt's
  # «Interfaces» page shows the mm* interfaces as an unknown protocol (the owner, 2026-12-07); from the feed, any version
  EXTRA_DEPENDS:=medvemodem (=$(PKG_VERSION)-r$(PKG_RELEASE)), luci-proto-modemmanager (>=0), luci-proto-qmi (>=0), luci-proto-mbim (>=0)
endef

define Package/luci-app-medvemodem/description
 LuCI pages for the MedveModem engine, in English and Russian (LuCI's
 language picks one): the modems with their
 state and signal, a page per modem (network and signal, SMS and USSD,
 settings, diagnostics and recovery), the router's modem settings, and a
 line per modem on Status -> Overview. Reads and changes everything through
 the engine of the same version; no modem access of its own.
endef

define Build/Compile
	mkdir -p $(PKG_BUILD_DIR)/i18n
	$(foreach po,$(wildcard $(CURDIR)/po/*/*.po), \
		$(STAGING_DIR_HOSTPKG)/bin/po2lmo $(po) \
			$(PKG_BUILD_DIR)/i18n/$(basename $(notdir $(po))).$(notdir $(patsubst %/,%,$(dir $(po)))).lmo;)
endef

define Package/luci-app-medvemodem/install
	$(INSTALL_DIR) $(1)/www
	$(CP) ./htdocs/* $(1)/www/
	$(CP) ./root/* $(1)/
	$(INSTALL_DIR) $(1)/usr/lib/lua/luci/i18n
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/i18n/*.lmo $(1)/usr/lib/lua/luci/i18n/
endef

# After an install or upgrade (the owner, 2026-10-25): rpcd is restarted rather
# than reloaded (its ACLs and rpcd plugins are read anew, and every LuCI session
# ends: the browser logs in again and loads the new pages), and LuCI's caches
# go. The engine is not restarted here: medvemodem's own postinst did it a moment
# before (this package needs that very version), and a second restart 5 s later
# found the new engine still starting and procd killed it (the owner's bench,
# r34, 2026-12-01: counted as a crash).
define Package/luci-app-medvemodem/postinst
#!/bin/sh
if [ -z "$$IPKG_INSTROOT" ]; then
	rm -f /tmp/luci-indexcache*
	rm -rf /tmp/luci-modulecache
	# rpcd restarted a moment after, in the background: a restart from inside the install cut the session of
	# whoever ran it through rpcd (LuCI's package page, the CI's test; r43-r45 lost the installer's result so)
	( sleep 3; /etc/init.d/rpcd restart >/dev/null 2>&1 ) </dev/null >/dev/null 2>&1 &
fi
exit 0
endef

$(eval $(call BuildPackage,luci-app-medvemodem))
