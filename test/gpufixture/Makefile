KMOD=	gpufixture
SRCS=	gpufixture.c efidrm_ioctl.c efidrm_kms.c efidrm_gem.c efidrm_event.c \
	device_if.h bus_if.h pci_if.h
.PATH: ${.CURDIR}/../../kmod

CFLAGS+= -I../../kmod
CFLAGS+= -Defidrm_auth_close=gpufixture_auth_close
CFLAGS+= -Defidrm_auth_open=gpufixture_auth_open
CFLAGS+= -Defidrm_ioctl=gpufixture_ioctl
CFLAGS+= -Defidrm_kms_file_close=gpufixture_kms_file_close
CFLAGS+= -Defidrm_kms_init=gpufixture_kms_init
CFLAGS+= -Defidrm_kms_ioctl=gpufixture_kms_ioctl
CFLAGS+= -Defidrm_scanout=gpufixture_scanout
CFLAGS+= -Defidrm_gem_file_close=gpufixture_gem_file_close
CFLAGS+= -Defidrm_gem_get=gpufixture_gem_get
CFLAGS+= -Defidrm_gem_handle_locked=gpufixture_gem_handle_locked
CFLAGS+= -Defidrm_gem_ioctl=gpufixture_gem_ioctl
CFLAGS+= -Defidrm_gem_mmap_single=gpufixture_gem_mmap_single
CFLAGS+= -Defidrm_gem_ref=gpufixture_gem_ref
CFLAGS+= -Defidrm_gem_unref=gpufixture_gem_unref
CFLAGS+= -Defidrm_event_cancel=gpufixture_event_cancel
CFLAGS+= -Defidrm_event_file_close=gpufixture_event_file_close
CFLAGS+= -Defidrm_event_poll=gpufixture_event_poll
CFLAGS+= -Defidrm_event_read=gpufixture_event_read
CFLAGS+= -Defidrm_event_reserve=gpufixture_event_reserve
CFLAGS+= -Defidrm_event_send=gpufixture_event_send
CFLAGS+= -DEFIDRM_NAME='"gpufixture"'
CFLAGS+= -DEFIDRM_DESC='"native GPU hand-off fixture"'

.include <bsd.kmod.mk>
