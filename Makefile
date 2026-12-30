# 기본 대상은 kilo 실행 파일이다. make만 실행해도 아래 빌드 규칙을 따른다.
.PHONY: all test clean
all: kilo

# 편집기와 검사 코드를 같은 C99 옵션으로 빌드한다.
KILO_CFLAGS = -Wall -W -pedantic -std=c99

kilo: kilo.c
	$(CC) $(CFLAGS) $(KILO_CFLAGS) -o $@ $< $(LDFLAGS)

# 편집기를 터미널에 띄우지 않고 줄별 강조 결과를 검사한다.
test: tests/highlight
	./tests/highlight

tests/highlight: tests/highlight.c kilo.c
	$(CC) $(CFLAGS) $(KILO_CFLAGS) -o $@ $< $(LDFLAGS)

# 편집한 문서를 보존하고 빌드한 실행 파일만 지운다.
clean:
	rm -f kilo tests/highlight
