# SPDX-License-Identifier: MIT
xiaotai_host_test(cloud SOURCES cloud_test.c LINK xiaotai_cloud)
# A blank board's binding end to end: code, grant, the identity stored and
# loaded again after a restart, the signed login.
xiaotai_host_require(xiaotai_identity xiaotai_framework)
xiaotai_host_test(cloud_onboard SOURCES onboard_chain_test.c LINK xiaotai_cloud xiaotai_identity xiaotai_framework)
