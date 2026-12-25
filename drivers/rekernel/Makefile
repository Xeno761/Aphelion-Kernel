# SPDX-License-Identifier: GPL-2.0
# In-kernel Re:Kernel (GPL-2.0, https://github.com/Sakion-Team/Re-Kernel)
obj-$(CONFIG_REKERNEL) += rekernel.o
rekernel-y := rekernel_main.o rekernel_netlink.o rekernel_binder.o \
	      rekernel_signal.o rekernel_netfilter.o
ccflags-$(CONFIG_REKERNEL_LEGACY_NETLINK) += -DLEGACY_NETLINK
