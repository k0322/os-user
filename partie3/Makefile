CC      = gcc
AR      = ar
RANLIB  = ranlib
CFLAGS  = -Wall -Wextra -Werror -std=c11 -g
CPPFLAGS=
LDFLAGS =
LDLIBS  = -lreadline

OBJ_GESCOM = gescom.o
OBJ_CREME  = creme.o
LIB_GESCOM = libgescom.a
LIB_CREME  = libcreme.a

all: biceps

biceps: biceps.o $(LIB_GESCOM) $(LIB_CREME)
	$(CC) $(LDFLAGS) -o $@ biceps.o -L. -lgescom -lcreme $(LDLIBS)

$(LIB_GESCOM): $(OBJ_GESCOM)
	$(AR) rcs $@ $^
	$(RANLIB) $@

$(LIB_CREME): $(OBJ_CREME)
	$(AR) rcs $@ $^
	$(RANLIB) $@

biceps.o: biceps.c gescom.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $<

gescom.o: gescom.c gescom.h creme.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $<

creme.o: creme.c creme.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $<

trace: clean
	$(MAKE) CPPFLAGS="-DTRACE" all

nm-creme: creme.o
	nm -g --defined-only creme.o

objdump-creme: creme.o
	objdump -t creme.o | grep -E 'g\\s+F'

nm-gescom: gescom.o
	nm -g --defined-only gescom.o

objdump-gescom: gescom.o
	objdump -t gescom.o | grep -E 'g\\s+F'

clean:
	rm -f *.o *.a biceps

.PHONY: all clean trace nm-creme objdump-creme nm-gescom objdump-gescom
