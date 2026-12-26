CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -g -O1 \
	-fsanitize=address,undefined -fno-omit-frame-pointer
CPPFLAGS += -I../source
SOURCES := ../source/manifest.c ../source/json_util.c ../source/path_safe.c ../source/catalog.c
HEADERS := ../source/manifest.h ../source/json_util.h ../source/path_safe.h ../source/catalog.h ../source/jsmn.h

.PHONY: test clean

test: test_catalog
	./test_catalog

test_catalog: test_catalog.c $(SOURCES) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test_catalog.c $(SOURCES)

clean:
	rm -f test_catalog

MTP_SOURCES := ../source/usbmtp/mtp.c ../source/usbmtp/objdb.c ../source/usbmtp/dataset.c ../source/usbmtp/status.c ../source/usbmtp/shared_file.c mtp_host_transport.c mtp_host_main.c
.PHONY: mtp mtp-large
mtp_host: $(MTP_SOURCES) $(wildcard ../source/usbmtp/*.h)
	$(CC) -D_FILE_OFFSET_BITS=64 -std=gnu11 -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie -o $@ $(MTP_SOURCES) -lpthread
mtp: mtp_host
	python3 mtp_test.py ./mtp_host 512
	python3 mtp_test.py ./mtp_host 1024
mtp-large: mtp_host
	python3 mtp_large_test.py ./mtp_host 1024
