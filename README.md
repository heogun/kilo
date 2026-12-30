# Kilo 한글 주석판

Kilo는 터미널에서 파일 하나를 편집하는 작은 텍스트 편집기다. [원본](https://github.com/antirez/kilo)은 `cloc`으로 센 코드가 1,000줄 미만이다. 화면을 그릴 때 VT100 호환 제어 문자를 직접 출력하므로 curses 같은 별도 터미널 라이브러리가 필요 없다.

이 저장소의 `ko-comments` 브랜치에는 [kilo.c](kilo.c) 전체에 한글 주석이 달려 있다. 먼저 짧은 파일을 만들어 저장해 보고, 입력한 글자 하나가 화면과 디스크에 각각 어떻게 나타나는지 따라가 보자.

[원본 시연 영상 보기](https://asciinema.org/a/90r2i9bq8po03nazhqtsifksb)

## 빌드와 실행

Ubuntu나 Windows의 WSL Ubuntu 터미널에서 다음 명령을 실행한다. C99 컴파일러와 Make, Git이 이미 있다면 설치 단계는 건너뛴다.

```sh
sudo apt update
sudo apt install git build-essential
```

```sh
git clone -b ko-comments https://github.com/heogun/kilo.git
cd kilo
make
./kilo hello.c
```

이미 소스를 받았다면 저장소 최상위에서 `make`부터 실행한다. [Makefile](Makefile)은 `kilo.c`를 컴파일해 같은 디렉터리에 `kilo`를 만든다. 다른 컴파일러를 쓰려면 `make CC=clang`처럼 지정한다. `make clean`은 실행 파일을 지운다.

## 처음 편집해 보기

1. `./kilo hello.c`로 파일을 연다. 파일이 없으면 빈 편집 화면이 열리고 처음 저장할 때 파일이 생긴다.
2. `int main(void) { return 0; }`를 입력한다. 화면 아래의 상태 표시줄에서 파일 이름과 변경 표시를 확인한다.
3. **Ctrl+F**를 누르고 `return`을 입력한다. 일치하는 부분이 강조되면 **Enter**로 그 위치에 커서를 놓는다.
4. **Ctrl+S**로 저장한 뒤 화면 아래에 기록한 바이트 수가 표시되면 **Ctrl+Q**로 종료한다.
5. 터미널에서 `cat hello.c`를 실행해 저장한 내용을 확인한다.

| 키 | 동작 |
| --- | --- |
| 방향키, Page Up, Page Down | 글자 단위로 커서를 옮기거나 한 화면씩 이동한다. |
| Home, End | 현재 줄의 처음이나 끝으로 이동한다. |
| Enter | 현재 위치에서 줄을 나눈다. |
| Backspace / Delete | 커서 앞 / 커서 위치의 글자를 지운다. 줄 경계에서는 이웃한 줄과 합친다. |
| Ctrl+S | 현재 파일에 저장한다. |
| Ctrl+Q | 종료한다. 저장하지 않은 변경이 있으면 경고가 나온다. 변경을 버리려면 처음 누른 것까지 합쳐 네 번 연속으로 누른다. |
| Ctrl+F | 파일에서 문자열을 찾는다. 입력할 때마다 검색 결과가 갱신된다. |
| 검색 중 ↓ 또는 → / ↑ 또는 ← | 같은 줄의 결과를 포함해 다음 또는 이전 일치 위치로 이동한다. |
| 검색 중 Enter / Esc | 현재 결과를 선택하거나 검색 전 위치로 돌아간다. |

## 한글 주석 읽기와 편집

UTF-8을 지원하는 터미널에서 한글 글꼴과 운영체제의 한글 입력기를 사용한다. 입력기가 조합을 마치고 전달한 글자를 Kilo가 받는다. 한글 입력기와 글꼴 설정은 터미널 쪽에서 한다.

```sh
./kilo kilo.c
```

**Ctrl+F**를 누르고 `주석`을 입력한다. 방향키로 결과를 옮기고 **Enter**로 그 위치에 커서를 놓는다. **Esc**를 누르면 검색 전의 커서와 화면 위치로 돌아간다. 실제로 편집해 보려면 `./kilo 연습.c`로 새 파일을 열어 `// 한글 주석`을 입력하고, 한 글자를 바꾼 뒤 저장하고 다시 열어 본다.

- `한`은 UTF-8에서 3바이트이고 화면에서 두 칸을 차지한다. 좌우 이동과 삭제는 한 번에 한 글자씩 동작한다. 위아래 이동은 화면상의 열을 유지하며, 한글이나 탭 한가운데에 걸리면 그 앞에 커서를 둔다.
- 탭은 다음 8칸 경계까지 공백으로 표시하고 파일에는 탭으로 저장한다. 기존 UTF-8 BOM과 줄바꿈 방식(LF, CRLF), 마지막 줄의 줄바꿈 유무도 보존한다.
- 검색은 원문의 UTF-8 바이트를 그대로 비교한다. 모양이 같아도 완성형 음절과 분해된 자모는 서로 다른 검색어다. 잘못된 UTF-8 바이트는 화면에서 `�`로 표시하고 파일에는 원래 값을 유지한다.
- 터미널 너비 계산에는 운영체제의 `wcwidth`를 사용한다. 폭이 0인 결합 문자는 앞 글자에 붙여 처리한다. 여러 이모지를 이어 만든 복잡한 조합은 터미널과 칸 수가 다를 수 있다.

시작할 때 UTF-8 로캘 오류가 나오면 `locale -a`로 사용 가능한 로캘을 확인한다. Ubuntu에서 `C.UTF-8`을 사용할 수 있다면 `LC_ALL=C.UTF-8 ./kilo 연습.c`로 실행한다.

## 구문 강조

파일을 열 때 이름을 보고 규칙을 고른다. 예를 들어 `./kilo Makefile`로 빌드 규칙을, `./kilo README.md`로 이 문서의 제목과 코드 블록을 확인할 수 있다.

| 파일 형식 | 파일 이름 예시 | 강조하는 요소 |
| --- | --- | --- |
| C99와 GNU C | `.c`, `.h` | `restrict`, `inline`, `_Bool`, 전처리 지시문, 주석, 문자열, 수 리터럴, `typeof`, `__attribute__`, `__asm__`, `__builtin_*`, `__atomic_*` |
| RISC-V 어셈블리 | `.S`, `.s`, `.asm`, `.riscv` | 레이블, 명령과 의사 명령, `.section` 같은 지시어, 레지스터, 즉시값, `#` 주석 |
| Makefile | `Makefile`, `GNUmakefile`, `makefile`, `Makefile.*`, `.mk`, `.mak`, `.make` | 빌드 대상, 변수 대입과 참조, `$(CC)`, `$@`, `$<`, 조건문과 레시피 |
| 셸 | `.sh`, `.bash`, `.zsh`, `.ksh`, `.bashrc`, `.profile` | 제어문, 내장 명령, 변수, 따옴표, 주석 |
| Markdown | `.md`, `.MD`, `.markdown`, `.mdown`, `.mkd` | 제목, 목록, 인용문, 링크, 강조, 인라인 코드와 코드 블록 |

파일 이름으로 형식을 알 수 없으면 첫 줄의 `#!/bin/sh`나 `#!/usr/bin/env bash` 같은 실행 지시문도 확인한다. 인식한 형식이 없으면 일반 텍스트로 표시한다. `.h`에는 C 규칙을 적용한다.

강조기는 줄 단위로 문자를 읽는다. 예를 들어 어셈블리에서는 레이블 뒤 첫 단어를 명령으로 간주한다. 명령의 유효성이나 C의 타입은 검사하지 않는다. Markdown 코드 블록 안에서는 내용 전체를 코드 색으로 표시한다.

## 테스트

저장소 최상위에서 다음 명령을 실행한다. 가상 터미널 검사에는 Python 3의 표준 라이브러리를 사용한다.

```sh
make test
make test-tty
```

- `make test`는 [구문 강조](tests/highlight.c)와 [UTF-8 편집, 열 계산, 검색, 화면 잘림](tests/utf8.c)을 검사한다.
- `make test-tty`는 [가상 터미널](tests/tty_utf8.py)에서 실제 편집기를 열어 입력 바이트가 나뉘어 도착할 때의 동작과 한글 검색, 창 크기 조절, 저장된 파일의 바이트를 확인한다.

## 소스 코드 읽는 순서

한 파일에 구현이 모여 있다. 먼저 [`main`](kilo.c#L1584)에서 `editorRefreshScreen`과 `editorProcessKeypress`가 반복되는 부분을 찾는다. 한 번의 입력이 다음 화면을 어떻게 바꾸는지 단계별로 읽는다.

1. **편집 상태를 어디에 보관할까?** [`erow`와 `editorConfig`](kilo.c#L87)를 살펴본다. `E`는 편집기 전체 상태이고 `E.row`의 각 원소는 한 줄이다. 원문은 `chars`, 탭을 공백으로 펼친 표시용 문자열은 `render`, 표시할 바이트별 강조 정보는 `hl`에 담긴다.
2. **파일을 열면 어떤 일이 일어날까?** [`editorOpen`](kilo.c#L1080)에서 한 줄을 읽은 뒤 [`editorInsertRow`](kilo.c#L922)를 거쳐 [`editorUpdateRow`](kilo.c#L892)로 들어간다. 탭이 있는 줄에서 `size`와 `rsize`가 달라지는 지점을 찾는다.
3. **방향키와 글자는 어떻게 구분할까?** [`enableRawMode`](kilo.c#L326)가 터미널의 줄 단위 입력과 입력 문자 표시를 끈다. [`editorReadKey`](kilo.c#L414)는 한글 입력을 유니코드 값으로 조립하고 방향키를 별도 키 번호로 바꾼다. 이어서 [`editorProcessKeypress`](kilo.c#L1472)가 실행할 동작을 고른다.
4. **글자 하나를 입력하면 무엇이 바뀔까?** [`editorInsertChar`](kilo.c#L1026)가 원문에 글자를 추가한다. `editorRowInsertChar`가 UTF-8 바이트를 한 번에 끼워 넣으면 `editorUpdateRow`가 표시용 문자열을 만들고 [`editorUpdateSyntax`](kilo.c#L863)가 강조 정보를 채운다.
5. **언제 화면에 보일까?** 다음 반복의 [`editorRefreshScreen`](kilo.c#L1286)에서 `render`와 `hl`을 함께 읽는다. 글자와 색상 제어 문자를 `abuf`에 모아 출력하는 지점을 확인한다.
6. **검색과 저장은 어느 문자열을 쓸까?** [`editorFind`](kilo.c#L1386)는 `chars`에서 검색하고 [`columnAt`](kilo.c#L269)으로 일치 구간을 `render`상의 위치로 바꿔 강조한다. [`editorSave`](kilo.c#L1149)는 [`editorRowsToString`](kilo.c#L969)이 `chars`를 이어 붙인 결과를 파일에 쓴다. 탭이 화면에서는 여러 칸이어도 저장할 때 한 바이트로 남는 이유다.

### 한글 한 글자를 따라가려면

[`glyphAt`](kilo.c#L245)에서 글자의 바이트 수와 화면 너비를 구분한다. [`editorMoveCursor`](kilo.c#L1432)가 가로로 이동할 때는 글자 경계를, 세로로 이동할 때는 [`byteAtColumn`](kilo.c#L282)이 구한 원문 위치를 사용한다. [`editorScroll`](kilo.c#L1251)이 화면의 왼쪽 시작 열을 정하면 [`drawText`](kilo.c#L1203)가 화면에 들어오는 글자를 그린다.

### 구문 강조를 더 읽으려면

[`editorSelectSyntaxHighlight`](kilo.c#L172)가 파일 형식을 정한다. [`highlightLine`](kilo.c#L848)에서 C와 어셈블리는 [`highlightCode`](kilo.c#L602), 셸과 Makefile은 [`highlightScript`](kilo.c#L734), Markdown은 [`highlightMarkdown`](kilo.c#L784)으로 갈라진다.

예를 들어 `/*`가 있는 줄을 지우면 다음 줄의 첫 단어가 다시 C 키워드가 될 수 있다. `editorUpdateSyntax`가 줄 끝의 `hl_state`를 비교해 어느 줄까지 다시 칠할지 정하는 과정을 살펴보자. 마지막으로 [`editorSyntaxToColor`](kilo.c#L875)가 강조 종류를 터미널의 색상 번호로 바꾼다.

## 프로젝트 배경과 라이선스

Salvatore Sanfilippo(antirez)는 자신이 만든 load81과 linenoise의 코드를 활용해 몇 시간 만에 Kilo의 초기 버전을 작성했다. 원본은 알파 단계의 프로젝트다. 다른 편집기를 만들거나, 명령 한 줄을 읽고 결과를 출력하는 일반적인 REPL보다 풍부한 터미널 인터페이스를 만들 때 출발점으로 사용할 수 있다.

Kilo는 [BSD 2-Clause 라이선스](LICENSE)로 배포된다.
