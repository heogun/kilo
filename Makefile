# 기본 대상은 kilo 실행 파일이다. make만 실행해도 아래 빌드 규칙을 따른다.
.PHONY: all test test-tty clean
all: kilo

# 편집기와 검사 코드를 같은 C99 옵션으로 빌드한다.
KILO_CFLAGS = -Wall -W -pedantic -std=c99

kilo: kilo.c
	$(CC) $(CFLAGS) $(KILO_CFLAGS) -o $@ $< $(LDFLAGS)

# 터미널 없이 구문 강조, UTF-8 편집과 화면 너비를 검사한다.
test: tests/highlight tests/utf8
	./tests/highlight
	./tests/utf8

tests/%: tests/%.c kilo.c
	$(CC) $(CFLAGS) $(KILO_CFLAGS) -o $@ $< $(LDFLAGS)

# 가상 터미널에서 실제 편집기를 실행한다. Python 3 표준 라이브러리를 쓴다.
test-tty: kilo
	python3 tests/tty_utf8.py

# 편집한 문서를 보존하고 빌드한 실행 파일만 지운다.
clean:
	rm -f kilo tests/highlight tests/utf8
