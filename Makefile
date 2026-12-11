CC := gcc
CFLAGS := -Wall -Wextra

download: download.c
	$(CC) $(CFLAGS) -o $@ $<

.PHONY: clean
clean:
	rm -f download
