CC = cc
CFLAGS = -Wall -Werror
TRACEFLAGS = -DTRACE

all: servbeuip clibeuip

servbeuip: servbeuip.c
	$(CC) $(CFLAGS) -o servbeuip servbeuip.c

clibeuip: clibeuip.c
	$(CC) $(CFLAGS) -o clibeuip clibeuip.c

trace: servbeuip.c clibeuip.c
	$(CC) $(CFLAGS) $(TRACEFLAGS) -o servbeuip servbeuip.c
	$(CC) $(CFLAGS) -o clibeuip clibeuip.c

clean:
	rm -f servbeuip clibeuip
