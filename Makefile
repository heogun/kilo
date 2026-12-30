# 기본 대상은 kilo 실행 파일이다. make만 실행해도 아래 빌드 규칙을 따른다.
all: kilo

# 소스 하나를 C99로 컴파일한다. CC로 컴파일러를 선택하고 추가 경고를 켠다.
kilo: kilo.c
	$(CC) -o kilo kilo.c -Wall -W -pedantic -std=c99

# 편집한 문서는 그대로 두고 빌드한 실행 파일만 지운다.
clean:
	rm kilo
