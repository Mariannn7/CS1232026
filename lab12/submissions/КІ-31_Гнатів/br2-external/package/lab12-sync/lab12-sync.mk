################################################################################
#
# lab12-sync
#
################################################################################

LAB12_SYNC_VERSION = 1.0
LAB12_SYNC_SITE = $(BR2_EXTERNAL_LAB12_PATH)/package/lab12-sync/src
LAB12_SYNC_SITE_METHOD = local
LAB12_SYNC_LICENSE = GPL-2.0
LAB12_SYNC_LICENSE_FILES = COPYING

$(eval $(kernel-module))
$(eval $(generic-package))
