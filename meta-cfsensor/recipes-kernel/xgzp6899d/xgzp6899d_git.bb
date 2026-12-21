SUMMARY = "Linux IIO driver for the CFSensor XGZP6899D pressure sensor"
LICENSE = "GPL-2.0-only"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-only;md5=801f80980d171dd6425610833a22dbe6"

inherit module

SRC_URI = "git://github.com/muneeb523/xgzp6899d-linux.git;protocol=https;branch=main"
# Pinned for reproducible images. Use "${AUTOREV}" to follow the branch head.
SRCREV = "69a108a5d43a254affaf85ccf1deb18bf138cffd"
PV = "0.1+git"

S = "${WORKDIR}/git"

RPROVIDES:${PN} += "kernel-module-xgzp6899d"
