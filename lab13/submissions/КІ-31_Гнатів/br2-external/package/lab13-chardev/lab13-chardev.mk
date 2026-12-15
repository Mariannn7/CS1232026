################################################################################
#
# lab13-chardev
#
################################################################################

LAB13_CHARDEV_VERSION = 1.0
LAB13_CHARDEV_SITE = $(BR2_EXTERNAL_LAB13_PATH)/package/lab13-chardev/src
LAB13_CHARDEV_SITE_METHOD = local
LAB13_CHARDEV_LICENSE = GPL-2.0
LAB13_CHARDEV_LICENSE_FILES = COPYING

# User-space test program, built with the target toolchain.
define LAB13_CHARDEV_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) $(TARGET_CONFIGURE_OPTS) -C $(@D) lab13ctl
endef

define LAB13_CHARDEV_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/lab13ctl $(TARGET_DIR)/usr/bin/lab13ctl
endef

# The kernel-module infrastructure builds lab13_ring.ko after BUILD_CMDS
# and installs it into /lib/modules/<release>/updates/
$(eval $(kernel-module))
$(eval $(generic-package))
