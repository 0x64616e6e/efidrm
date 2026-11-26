PROG=	modetest
MAN=
SRCS=	modetest.c buffers.c cursor.c \
	util/format.c util/kms.c util/pattern.c
CFLAGS+= -I. -I/usr/local/include -I/usr/local/include/libdrm
LDADD+= -L/usr/local/lib -ldrm -lm -lpthread

.include <bsd.prog.mk>
