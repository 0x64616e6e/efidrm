PROGS=	efidrm-test efidrm-fbtest efidrm-evtest efidrm-gemtest \
	efidrm-stress
MAN=
CFLAGS+= -I/usr/local/include -I/usr/local/include/libdrm
LDADD+= -L/usr/local/lib -ldrm
LDADD.efidrm-stress= -lpthread

.include <bsd.progs.mk>
