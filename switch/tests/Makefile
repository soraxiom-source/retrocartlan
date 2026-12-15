# Mac で通信部品を試す (Switch 用ビルドとは別)
SRC = host_test.c ../source/common/http.c ../source/common/rclan.c ../source/common/sha256.c \
      ../source/common/fsutil.c ../source/common/settings.c ../../third_party/cjson/cJSON.c
host_test: $(SRC)
	cc -O1 -Wall -Wno-unused-function -o $@ $(SRC)
clean:
	rm -f host_test
