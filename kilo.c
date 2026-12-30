/* Kilo -- A very simple editor in less than 1-kilo lines of code (as counted
 *         by "cloc"). Does not depend on libcurses, directly emits VT100
 *         escapes on the terminal.
 *
 * -----------------------------------------------------------------------
 *
 * Copyright (C) 2016 Salvatore Sanfilippo <antirez at gmail dot com>
 *
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *  *  Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *
 *  *  Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

// Kilo는 한 파일을 편집하는 터미널 편집기다.
// curses 없이 VT100 제어 문자를 직접 보낸다.
// 흐름을 따라가려면 main에서 시작해 화면 갱신과 키 입력 처리를 번갈아 살펴본다.
// 파일의 원문, 탭을 펼친 표시용 문자열, 구문 강조 정보는 줄마다 따로 보관한다.

#define KILO_VERSION "0.0.1"

#ifdef __linux__
#define _POSIX_C_SOURCE 200809L
#endif

#include <termios.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>

// 표시할 바이트마다 강조 종류 하나를 기록한다.
// 실제 색상은 editorSyntaxToColor에서 정한다.
#define HL_NORMAL 0
#define HL_NONPRINT 1
#define HL_COMMENT 2   /* 한 줄 주석 */
#define HL_MLCOMMENT 3 /* 여러 줄 주석 */
#define HL_KEYWORD1 4
#define HL_KEYWORD2 5
#define HL_STRING 6
#define HL_NUMBER 7
#define HL_MATCH 8      /* 검색 결과 */

// 파일 이름으로 고른 구문 규칙은 한 문서 안에서 공유한다.
enum syntax { SYNTAX_NONE, SYNTAX_C, SYNTAX_RISCV, SYNTAX_MAKE,
              SYNTAX_SHELL, SYNTAX_MARKDOWN };

// 편집 중인 한 줄이다. 저장할 때는 chars를, 화면을 그리거나
// 검색할 때는 render를 쓴다.
typedef struct erow {
    int idx;            /* 파일 안의 줄 번호(0부터 시작) */
    int size;           /* 널 문자를 제외한 원문의 바이트 수 */
    int rsize;          /* 탭을 펼친 뒤의 바이트 수 */
    char *chars;        /* 탭을 보존한 원문 */
    char *render;       /* 화면에 표시할 문자열 */
    unsigned char *hl;  /* render의 각 바이트에 대응하는 강조 종류 */
    int hl_state;       /* 다음 줄로 넘길 주석, 따옴표 또는 코드 블록의 상태 */
} erow;

typedef struct hlcolor {
    int r,g,b;
} hlcolor;

// 파일 좌표는 화면 안의 커서 위치에 스크롤한 양을 더해 구한다.
// 예를 들어 첫 표시 줄이 rowoff라면 커서가 있는 줄은 rowoff + cy다.
struct editorConfig {
    int cx,cy;  /* 화면 기준 커서 위치 */
    int rowoff;     /* 화면 첫 줄에 해당하는 파일의 줄 번호 */
    int coloff;     /* 왼쪽으로 숨긴 열 수 */
    int screenrows; /* 상태 표시 영역을 제외한 줄 수 */
    int screencols; /* 한 줄에 표시할 수 있는 열 수 */
    int numrows;    /* 파일 전체의 줄 수 */
    int rawmode;    /* 터미널을 직접 제어하는 모드인지 표시 */
    erow *row;      /* 파일의 모든 줄을 담은 동적 배열 */
    int dirty;      /* 0이 아니면 저장하지 않은 변경이 있음 */
    char *filename; /* 편집 중인 파일의 경로 */
    char statusmsg[80];
    time_t statusmsg_time;
    enum syntax syntax; /* 파일 이름이나 첫 줄로 고른 강조 규칙 */
};

static struct editorConfig E;

// 제어 키는 입력 바이트 값을 그대로 쓴다.
// 여러 바이트가 필요한 특수 키만 별도 번호로 바꾼다.
enum KEY_ACTION{
        KEY_NULL = 0,       /* NULL */
        CTRL_C = 3,         /* Ctrl-c */
        CTRL_D = 4,         /* Ctrl-d */
        CTRL_F = 6,         /* Ctrl-f */
        CTRL_H = 8,         /* Ctrl-h */
        TAB = 9,            /* Tab */
        CTRL_L = 12,        /* Ctrl+l */
        ENTER = 13,         /* Enter */
        CTRL_Q = 17,        /* Ctrl-q */
        CTRL_S = 19,        /* Ctrl-s */
        CTRL_U = 21,        /* Ctrl-u */
        ESC = 27,           /* Escape */
        BACKSPACE =  127,   /* Backspace */
        // 아래 값은 editorReadKey가 이스케이프 시퀀스를
        // 해석해 돌려주는 내부 번호다.
        ARROW_LEFT = 1000,
        ARROW_RIGHT,
        ARROW_UP,
        ARROW_DOWN,
        DEL_KEY,
        HOME_KEY,
        END_KEY,
        PAGE_UP,
        PAGE_DOWN
};

void editorSetStatusMessage(const char *fmt, ...);

// 공백으로 구분한 목록에서 길이와 내용이 모두 같은 단어만 찾는다.
// 문자열 전체를 복사하지 않고 줄 안의 한 구간을 그대로 비교한다.
static int wordIn(const char *s, int len, const char *words) {
    if (len <= 0) return 0;
    while (*words) {
        const char *end = strchr(words,' ');
        int n = end ? (int)(end-words) : (int)strlen(words);
        if (len == n && !memcmp(s,words,n)) return 1;
        if (!end) break;
        words = end+1;
    }
    return 0;
}

// 디렉터리 이름과 중간 확장자는 무시한다. .S와 .s는 모두 RISC-V로 읽는다.
void editorSelectSyntaxHighlight(const char *filename) {
    const char *name = strrchr(filename,'/');
    name = name ? name+1 : filename;
    const char *ext = strrchr(name,'.');
    int len = ext ? (int)strlen(ext) : 0;
    if (wordIn(ext,len,".c .h"))
        E.syntax = SYNTAX_C;
    else if (wordIn(ext,len,".s .S .asm .riscv"))
        E.syntax = SYNTAX_RISCV;
    else if (wordIn(name,strlen(name),"Makefile makefile GNUmakefile MAKEFILE") ||
             wordIn(ext,len,".mk .mak .make") || !strncmp(name,"Makefile.",9))
        E.syntax = SYNTAX_MAKE;
    else if (wordIn(ext,len,".sh .bash .zsh .ksh .bashrc .bash_profile .zshrc .profile"))
        E.syntax = SYNTAX_SHELL;
    else if (wordIn(ext,len,".md .MD .markdown .mdown .mkd"))
        E.syntax = SYNTAX_MARKDOWN;
    else
        E.syntax = SYNTAX_NONE;
}

// 파일 이름만으로 형식을 고를 수 없을 때는 첫 줄에서 셸 이름을 확인한다.
// /bin/sh와 /usr/bin/env bash 형태를 모두 처리한다.
static int shellShebang(const char *line) {
    if (strncmp(line,"#!",2)) return 0;
    const char *p = line+2;
    while (*p) {
        p += strspn(p," \t");
        const char *end = p+strcspn(p," \t\r\n");
        if (end == p) break;
        const char *name = end;
        while (name > p && name[-1] != '/') name--;
        if (*p != '-' && !wordIn(name,end-name,"env"))
            return wordIn(name,end-name,"sh bash dash ksh zsh ash");
        p = end;
    }
    return 0;
}

// 터미널 설정과 키 입력

static struct termios orig_termios; /* 종료할 때 복원할 원래 설정 */

// 직접 입력 모드를 켰을 때만 원래 설정을 복원한다.
void disableRawMode(int fd) {
    // 종료 과정이므로 복원에 실패해도 추가 오류 처리를 하지 않는다.
    if (E.rawmode) {
        tcsetattr(fd,TCSAFLUSH,&orig_termios);
        E.rawmode = 0;
    }
}

// 정상 종료 경로에서 atexit이 호출한다.
// 셸로 돌아간 뒤에도 입력과 에코가 동작해야 한다.
void editorAtExit(void) {
    disableRawMode(STDIN_FILENO);
}

// 터미널의 줄 편집과 단축키 처리를 끄고 편집기가 키를 한 바이트씩 직접 받는다.
int enableRawMode(int fd) {
    struct termios raw;

    if (E.rawmode) return 0; /* 이미 바꿨다면 원래 설정을 덮어쓰지 않는다. */
    if (!isatty(STDIN_FILENO)) goto fatal;
    atexit(editorAtExit);
    if (tcgetattr(fd,&orig_termios) == -1) goto fatal;

    raw = orig_termios;  /* 복원용 원본을 남기고 복사본만 바꾼다. */
    // CR 변환, 패리티 검사, 상위 비트 제거, 소프트웨어 흐름 제어 등을 끈다.
    // 특히 IXON을 꺼야 Ctrl-S가 출력 일시 정지 대신
    // 편집기의 저장 명령으로 전달된다.
    raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    // 출력 후처리를 끈다. 이제 줄바꿈과 커서 이동도 편집기가 직접 지정한다.
    raw.c_oflag &= ~(OPOST);
    // 문자 폭을 8비트로 설정한다.
    raw.c_cflag |= (CS8);
    // 입력 에코와 줄 단위 처리를 끈다.
    // Ctrl-C나 Ctrl-Z도 신호를 발생시키지 않고 입력으로 받는다.
    raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    // 첫 바이트를 무한히 기다리지 않아야 단독 Esc와 특수
    // 키의 접두어를 구분할 수 있다.
    raw.c_cc[VMIN] = 0; /* 최소 수신량을 0바이트로 둔다. */
    raw.c_cc[VTIME] = 1; /* 0.1초 단위이므로 100ms 뒤에 시간 초과 */

    // 대기 중인 출력이 끝나면 읽지 않은 입력을 비우고 새 설정을 적용한다.
    if (tcsetattr(fd,TCSAFLUSH,&raw) < 0) goto fatal;
    E.rawmode = 1;
    return 0;

fatal:
    errno = ENOTTY;
    return -1;
}

// 일반 키는 입력값을 그대로 돌려준다. Esc로 시작하면 뒤따르는 바이트를 읽어
// 방향키나 페이지 이동 키를 나타내는 내부 번호로 바꾼다.
int editorReadKey(int fd) {
    int nread;
    char c, seq[3];
    // 평소에는 시간이 초과돼도 첫 바이트가 들어올 때까지 다시 읽는다.
    while ((nread = read(fd,&c,1)) == 0);
    if (nread == -1) exit(1);

    while(1) {
        switch(c) {
        case ESC:    /* 특수 키의 시작일 수 있다. */
            // 뒤따르는 문자가 시간 안에 오지 않으면 Esc만 누른 것이다.
            if (read(fd,seq,1) == 0) return ESC;
            if (read(fd,seq+1,1) == 0) return ESC;

            // ESC [ 뒤의 문자로 방향키 등을 구별한다.
            if (seq[0] == '[') {
                if (seq[1] >= '0' && seq[1] <= '9') {
                    // 숫자가 오면 끝의 물결표까지 읽어 Delete와 페이지
                    // 이동 키를 판별한다.
                    if (read(fd,seq+2,1) == 0) return ESC;
                    if (seq[2] == '~') {
                        switch(seq[1]) {
                        case '3': return DEL_KEY;
                        case '5': return PAGE_UP;
                        case '6': return PAGE_DOWN;
                        }
                    }
                } else {
                    switch(seq[1]) {
                    case 'A': return ARROW_UP;
                    case 'B': return ARROW_DOWN;
                    case 'C': return ARROW_RIGHT;
                    case 'D': return ARROW_LEFT;
                    case 'H': return HOME_KEY;
                    case 'F': return END_KEY;
                    }
                }
            }

            // 일부 터미널은 Home과 End를 ESC O로 시작하는 형태로 보낸다.
            else if (seq[0] == 'O') {
                switch(seq[1]) {
                case 'H': return HOME_KEY;
                case 'F': return END_KEY;
                }
            }
            break;
        default:
            return c;
        }
    }
}

// 터미널에 현재 커서의 행과 열을 묻는다.
// 응답을 해석하면 두 출력 인자에 좌표를 넣고
// 0을 반환한다. 요청이나 해석에 실패하면 -1을 반환한다.
int getCursorPosition(int ifd, int ofd, int *rows, int *cols) {
    char buf[32];
    unsigned int i = 0;

    // ESC [ 6 n은 커서 위치를 보고하라는 요청이다.
    if (write(ofd, "\x1b[6n", 4) != 4) return -1;

    // ESC [ 행 번호, 세미콜론, 열 번호, R 순서로 오는 응답을 읽는다.
    while (i < sizeof(buf)-1) {
        if (read(ifd,buf+i,1) != 1) break;
        if (buf[i] == 'R') break;
        i++;
    }
    buf[i] = '\0';

    // 고정된 두 글자를 확인한 다음 행과 열을 십진수로 변환한다.
    if (buf[0] != ESC || buf[1] != '[') return -1;
    if (sscanf(buf+2,"%d;%d",rows,cols) != 2) return -1;
    return 0;
}

// ioctl로 터미널 크기를 얻는다.
// 사용할 수 없으면 커서를 오른쪽 아래까지 이동시킨 뒤
// 실제 도달한 좌표로 크기를 구한다. 성공하면 0, 실패하면 -1을 반환한다.
int getWindowSize(int ifd, int ofd, int *rows, int *cols) {
    struct winsize ws;

    if (ioctl(1, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) {
        // 창 크기 정보가 없으므로 터미널에 직접 질의한다.
        int orig_row, orig_col, retval;

        // 측정 후 커서를 되돌리기 위해 현재 위치를 기억한다.
        retval = getCursorPosition(ifd,ofd,&orig_row,&orig_col);
        if (retval == -1) goto failed;

        // 충분히 큰 이동량을 보내 터미널 경계에서 멈추게 한다.
        if (write(ofd,"\x1b[999C\x1b[999B",12) != 12) goto failed;
        retval = getCursorPosition(ifd,ofd,rows,cols);
        if (retval == -1) goto failed;

        // 처음 기록한 행과 열로 되돌린다.
        char seq[32];
        snprintf(seq,32,"\x1b[%d;%dH",orig_row,orig_col);
        if (write(ofd,seq,strlen(seq)) == -1) {
            // 측정은 끝났으므로 복원에 실패해도 크기는 반환한다.
        }
        return 0;
    } else {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
        return 0;
    }

failed:
    return -1;
}

// 구문 분석과 색상 선택

// 크기와 위치는 모두 탭을 펼친 render의 바이트 단위다.
// [start, end) 구간만 칠하고 다음에 검사할 위치를 돌려준다.
static int paint(erow *row, int start, int end, int color) {
    if (end > start) memset(row->hl+start,color,end-start);
    return end;
}

static int isName(int c) {
    return isalnum((unsigned char)c) || c == '_';
}

// 십진수와 16진수의 지수 표기는 각각 e와 p 뒤에 부호가 올 수 있다.
// 0b 접두어와 정수·실수 접미사도 하나의 수로 묶는다.
static int numberEnd(const char *s, int i) {
    int hex = s[i]=='0' && (s[i+1]=='x' || s[i+1]=='X');
    int binary = s[i]=='0' && (s[i+1]=='b' || s[i+1]=='B');
    if (hex || binary) i += 2;
    int dot = 0;
    while (s[i]) {
        if (hex ? isxdigit((unsigned char)s[i]) : isdigit((unsigned char)s[i])) {
            i++;
        } else if (!binary && s[i]=='.' && !dot) {
            dot = 1;
            i++;
        } else break;
    }
    if (s[i] && !binary && strchr(hex ? "pP" : "eE",s[i])) {
        i++;
        if (s[i]=='+' || s[i]=='-') i++;
        while (isdigit((unsigned char)s[i])) i++;
    }
    return i+strspn(s+i,"uUlLfFiIjJ");
}

// C99 키워드와 자주 쓰는 표준 헤더의 이름을 구분한다.
// GNU C에서는 같은 키워드를 밑줄이 붙은 별칭으로도 쓸 수 있다.
static int cWord(const char *s, int len) {
    if (wordIn(s,len,"char short int long signed unsigned float double void "
                     "_Bool _Complex _Imaginary bool complex imaginary "
                     "size_t ptrdiff_t wchar_t intptr_t uintptr_t intmax_t uintmax_t "
                     "int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t "
                     "va_list FILE __auto_type __int128 __int128_t __uint128_t "
                     "__complex__ __float128 __builtin_va_list"))
        return HL_KEYWORD2;
    if (wordIn(s,len,"auto break case const continue default do else enum extern "
                     "for goto if inline register restrict return sizeof static "
                     "struct switch typedef union volatile while _Pragma NULL true false "
                     "asm __asm __asm__ typeof __typeof __typeof__ __extension__ "
                     "__attribute __attribute__ __alignof __alignof__ __thread "
                     "__inline __inline__ __restrict __restrict__ __volatile __volatile__ "
                     "__const __const__ __signed __signed__ __real__ __imag__ "
                     "__label__ __func__ __FILE__ __LINE__ __DATE__ __TIME__ "
                     "__FUNCTION__ __PRETTY_FUNCTION__ __COUNTER__ "
                     "__GNUC__ __GNUC_MINOR__ __STDC__ __STDC_VERSION__") ||
        (len >= 10 && !memcmp(s,"__builtin_",10)) ||
        (len >= 9 && (!memcmp(s,"__atomic_",9) || !memcmp(s,"__ATOMIC_",9))) ||
        (len >= 7 && !memcmp(s,"__sync_",7)))
        return HL_KEYWORD1;
    return HL_NORMAL;
}

// RISC-V의 정수·부동소수점·벡터 레지스터와 자주 쓰는 제어 레지스터다.
// 별칭과 번호를 모두 지원하고 x32처럼 범위를 벗어난 이름은 제외한다.
static int riscvRegister(const char *s, int len) {
    if (len >= 2 && len <= 3 && strchr("xfv",s[0]) && isdigit((unsigned char)s[1])) {
        if (len == 2) return 1;
        if (s[1]!='0' && isdigit((unsigned char)s[2]) &&
            (s[1]-'0')*10+s[2]-'0' < 32) return 1;
    }
    return wordIn(s,len,"zero ra sp gp tp fp t0 t1 t2 t3 t4 t5 t6 "
                  "a0 a1 a2 a3 a4 a5 a6 a7 s0 s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 "
                  "fa0 fa1 fa2 fa3 fa4 fa5 fa6 fa7 fs0 fs1 fs2 fs3 fs4 fs5 fs6 fs7 "
                  "fs8 fs9 fs10 fs11 ft0 ft1 ft2 ft3 ft4 ft5 ft6 ft7 ft8 ft9 ft10 ft11 "
                  "mhartid mstatus mepc mie mip mtvec medeleg mideleg mcounteren menvcfg "
                  "pmpaddr0 pmpcfg0 mscratch mcause mtval satp sepc stvec scause stval "
                  "sscratch sstatus sie sip stimecmp time cycle instret fcsr");
}

// C와 전처리를 거치는 어셈블리에서 같은 지시문을 쓴다.
// 어셈블리의 일반 # 주석과 구별하도록 지시문 이름까지 확인한다.
static int preprocessor(erow *row, int i) {
    const char *s = row->render;
    int start = i+1+strspn(s+i+1," \t");
    int j = start;
    while (isName(s[j])) j++;
    if (!wordIn(s+start,j-start,"include define undef if ifdef ifndef elif else endif "
                "error warning pragma line include_next import")) return i;
    paint(row,i,j,HL_KEYWORD1);
    if (wordIn(s+start,j-start,"include include_next import")) {
        j += strspn(s+j," \t");
        if (s[j]=='<') {
            const char *end = strchr(s+j,'>');
            if (end) return paint(row,j,end-s+1,HL_STRING);
        }
    }
    return j;
}

// C와 어셈블리의 문자열, 주석, 숫자는 공통 규칙으로 읽는다.
// 반환값은 다음 줄에서 이어 읽을 블록 주석 또는 따옴표의 상태다.
static int highlightCode(erow *row, int state) {
    const char *s = row->render;
    int n = row->rsize, i = 0;
    int assembly = E.syntax == SYNTAX_RISCV;
    int opcode = assembly, first = 1;
    while (i < n) {
        if (state == '/' || (!state && s[i]=='/' && s[i+1]=='*')) {
            int j = state ? i : i+2;
            while (j < n && !(s[j]=='*' && s[j+1]=='/')) j++;
            if (j == n) {
                paint(row,i,n,HL_MLCOMMENT);
                return '/';
            }
            i = paint(row,i,j+2,HL_MLCOMMENT);
            state = 0;
            continue;
        }
        if (!state && isspace((unsigned char)s[i])) { i++; continue; }
        if (!state && first && s[i]=='#') {
            int j = preprocessor(row,i);
            if (j > i) {
                i = j;
                first = opcode = 0;
                continue;
            }
        }
        first = 0;
        if (!state && ((s[i]=='/' && s[i+1]=='/') || (assembly && s[i]=='#'))) {
            paint(row,i,n,HL_COMMENT);
            break;
        }
        if (state || s[i]=='"' || s[i]=='\'') {
            int j = i;
            int quote = state ? state : s[j++];
            state = 0;
            while (j < n) {
                if (s[j]=='\\') {
                    if (++j == n) { state = quote; break; }
                    j++;
                } else if (s[j++] == quote) break;
            }
            i = paint(row,i,j,HL_STRING);
            continue;
        }
        if (isdigit((unsigned char)s[i]) || (s[i]=='.' && isdigit((unsigned char)s[i+1]))) {
            int j = numberEnd(s,i);
            if (assembly && s[j]==':') i = paint(row,i,j+1,HL_KEYWORD2);
            else i = paint(row,i,j,HL_NUMBER);
            continue;
        }
        if (isName(s[i]) || (assembly && (s[i]=='.' || s[i]=='%'))) {
            int j = i+1;
            while (isName(s[j]) || (assembly && s[j]=='.')) j++;
            int color = HL_NORMAL;
            if (!assembly) {
                color = cWord(s+i,j-i);
            } else if (s[j]==':') {
                // 레이블 뒤에 같은 줄의 명령이 올 수 있다.
                j++;
                color = HL_KEYWORD2;
                opcode = 1;
            } else {
                // 첫 단어가 명령 또는 의사 명령이므로 확장 명령도 같은 색을 쓴다.
                if (opcode || s[i]=='.' || s[i]=='%') color = HL_KEYWORD1;
                else if (riscvRegister(s+i,j-i)) color = HL_KEYWORD2;
                opcode = 0;
            }
            i = paint(row,i,j,color);
            continue;
        }
        if (assembly && s[i]==';') opcode = 1;
        i++;
    }
    return state;
}

// 달러 기호부터 변수 참조의 끝까지 찾는다. 괄호 안에서는 같은 종류의
// 괄호가 중첩될 수 있다. 닫는 기호를 입력 중이면 현재 줄 끝에서 멈춘다.
static int variableEnd(const char *s, int i, int make) {
    int j = i+1;
    if (!s[j]) return j;
    if (s[j]=='(' || s[j]=='{') {
        char open = s[j], close = open=='(' ? ')' : '}';
        int depth = 1;
        while (s[++j]) {
            if (s[j] == open) depth++;
            if (s[j] == close && --depth == 0) return j+1;
        }
        return j;
    }
    if (make || isdigit((unsigned char)s[j]) || strchr("@*#?$!-",s[j])) return j+1;
    // 셸에서 단독으로 쓴 달러 기호는 그 뒤의 닫는 따옴표까지 삼키지 않는다.
    if (!isName(s[j])) return j;
    while (isName(s[j])) j++;
    return j;
}

// Makefile의 규칙과 변수 대입은 왼쪽 이름을 보고 구별한다.
// :=, ::=, +=, ?=, != 등은 모두 대입이며 레시피 줄은 셸에서 해석한다.
static void makePrefix(erow *row) {
    const char *s = row->render;
    int start = strspn(s," \t");
    int i = start;
    while (s[i] && s[i]!='#' && s[i]!=':' && s[i]!='=') {
        if (s[i]=='$') i = variableEnd(s,i,1);
        else i++;
    }
    if (s[i]!=':' && s[i]!='=') return;
    int end = i;
    while (s[i]==':') i++;
    int assign = s[i]=='=';
    if (assign && end > start && strchr("+?!",s[end-1])) end--;
    while (end > start && isspace((unsigned char)s[end-1])) end--;
    paint(row,start,end,assign ? HL_KEYWORD2 : HL_KEYWORD1);
}

static int scriptWord(const char *s, int len, int make) {
    if (make && wordIn(s,len,"include -include sinclude ifdef ifndef ifeq ifneq "
                       "else endif define endef override export unexport private undefine vpath"))
        return HL_KEYWORD1;
    if (wordIn(s,len,"if then elif else fi for in do done while until case esac "
                     "function select time coproc break continue return exit"))
        return HL_KEYWORD1;
    if (wordIn(s,len,"alias cd echo eval exec export false getopts local printf read "
                     "readonly set shift source test trap true type umask unset wait "
                     "declare typeset pwd pushd popd command unalias"))
        return HL_KEYWORD2;
    return HL_NORMAL;
}

// 셸에서 작은따옴표 안의 달러 기호는 문자 그대로다.
// Make는 셸에 명령을 넘기기 전에 레시피 안의 변수도 먼저 치환한다.
static int highlightScript(erow *row, int quote) {
    const char *s = row->render;
    int make = E.syntax == SYNTAX_MAKE;
    int recipe = make && row->chars[0]=='\t';
    if (make && !recipe) makePrefix(row);
    int i = 0;
    while (i < row->rsize) {
        if (s[i]=='$' && (make || quote!='\'')) {
            int end = variableEnd(s,i,make);
            if (end > i+1) i = paint(row,i,end,HL_KEYWORD2);
            else row->hl[i++] = quote ? HL_STRING : HL_NORMAL;
        } else if (s[i]=='\\' && quote!='\'') {
            int end = i+(i+1 < row->rsize ? 2 : 1);
            if (quote) paint(row,i,end,HL_STRING);
            i = end;
        } else if (quote) {
            if (s[i]==quote) quote = 0;
            row->hl[i++] = HL_STRING;
        } else if (s[i]=='\'' || s[i]=='"' || s[i]=='`') {
            quote = s[i];
            row->hl[i++] = HL_STRING;
        } else if (s[i]=='#' && ((make && !recipe) || !i ||
                   isspace((unsigned char)s[i-1]) || strchr(";|&()",s[i-1]))) {
            paint(row,i,row->rsize,HL_COMMENT);
            break;
        } else if (isName(s[i]) || s[i]=='-') {
            int j = i+1;
            while (isName(s[j]) || s[j]=='-') j++;
            if (row->hl[i]==HL_NORMAL) {
                int color = scriptWord(s+i,j-i,make);
                if (!make && s[j]=='=') color = HL_KEYWORD2;
                if (isdigit((unsigned char)s[i])) color = HL_NUMBER;
                paint(row,i,j,color);
            }
            i = j;
        } else i++;
    }
    return make ? 0 : quote;
}

// 연달아 나온 같은 문자를 센다. Markdown은 여는 구분자의 종류와
// 길이를 알아야 코드 블록의 끝을 정확히 판별할 수 있다.
static int runLength(const char *p) {
    int n = 1;
    while (p[n] == *p) n++;
    return n;
}

// 양수는 백틱, 음수는 물결표로 시작한 코드 블록이다.
// 블록 안에서는 제목, 목록, 인라인 강조를 다시 해석하지 않는다.
static int highlightMarkdown(erow *row, int fence) {
    const char *s = row->render;
    int n = row->rsize;
    int i = strspn(s," \t");
    if (i <= 3 && (s[i]=='`' || s[i]=='~')) {
        int len = runLength(s+i);
        int mark = s[i]=='`' ? len : -len;
        const char *rest = s+i+len;
        int closes = (fence > 0) == (mark > 0) && len >= abs(fence) &&
                     rest[strspn(rest," \t\r")]=='\0';
        if (len >= 3 && (!fence || closes)) {
            paint(row,i,n,HL_KEYWORD2);
            return fence ? 0 : mark;
        }
    }
    if (fence) {
        paint(row,0,n,HL_STRING);
        return fence;
    }
    if (i == n) return 0;
    if (s[i]=='#') {
        int len = runLength(s+i);
        if (len <= 6 && (!s[i+len] || isspace((unsigned char)s[i+len])))
            paint(row,i,n,HL_KEYWORD1);
    } else if (s[i]=='>') {
        paint(row,i,n,HL_COMMENT);
    } else if (strchr("-+*",s[i]) && s[i+1]==' ') {
        row->hl[i++] = HL_KEYWORD1;
    } else if (isdigit((unsigned char)s[i])) {
        int j = i+strspn(s+i,"0123456789");
        if ((s[j]=='.' || s[j]==')') && s[j+1]==' ')
            i = paint(row,i,j+1,HL_KEYWORD1);
    }

    // 인라인 코드와 강조는 닫는 기호가 있을 때만 색을 바꾼다.
    while (i < n) {
        if (s[i]=='\\') {
            i += 2;
        } else if (s[i]=='[') {
            const char *label = strchr(s+i+1,']');
            const char *end = label && label[1]=='(' ? strchr(label+2,')') : NULL;
            if (!end) { i++; continue; }
            paint(row,i,label-s+1,HL_KEYWORD2);
            i = paint(row,label-s+1,end-s+1,HL_STRING);
        } else if (s[i]=='`' || s[i]=='*' || s[i]=='_') {
            int len = runLength(s+i);
            int j = i+len;
            if (s[i]=='_' && i && isName(s[i-1])) { i = j; continue; }
            while (j < n) {
                if (s[j]!=s[i]) { j++; continue; }
                int count = runLength(s+j);
                if (count == len) break;
                j += count;
            }
            if (j==n) i += len;
            else i = paint(row,i,j+len,s[i]=='`' ? HL_STRING :
                           (len==1 ? HL_KEYWORD2 : HL_KEYWORD1));
        } else i++;
    }
    return 0;
}

// 줄 끝 상태는 검색 강조와 독립적으로 보관한다. 빈 줄도 앞줄에서
// 열린 주석, 따옴표, 코드 블록을 이어받는다.
static int highlightLine(erow *row, int state) {
    row->hl = realloc(row->hl,row->rsize+1);
    memset(row->hl,HL_NORMAL,row->rsize+1);
    switch (E.syntax) {
    case SYNTAX_C:
    case SYNTAX_RISCV: return highlightCode(row,state);
    case SYNTAX_SHELL:
    case SYNTAX_MAKE: return highlightScript(row,state);
    case SYNTAX_MARKDOWN: return highlightMarkdown(row,state);
    default: return 0;
    }
}

// 다음 줄에 전달할 상태가 바뀐 동안만 다시 칠한다.
// 반복문을 쓰므로 긴 파일 전체가 하나의 주석이어도 호출 스택이 늘지 않는다.
void editorUpdateSyntax(erow *row) {
    int state = row->idx ? E.row[row->idx-1].hl_state : 0;
    for (;;) {
        int previous = row->hl_state;
        state = highlightLine(row,state);
        // 제어 문자는 주석이나 문자열 안에서도 터미널 명령으로 보내지 않는다.
        for (int i = 0; i < row->rsize; i++) {
            if (iscntrl((unsigned char)row->render[i])) row->hl[i] = HL_NONPRINT;
        }
        row->hl_state = state;
        if (previous == state || row->idx+1 >= E.numrows) break;
        row++;
    }
}

// 강조 종류를 터미널의 전경색 번호로 바꾼다.
int editorSyntaxToColor(int hl) {
    switch(hl) {
    case HL_COMMENT:
    case HL_MLCOMMENT: return 36;     /* 청록색 */
    case HL_KEYWORD1: return 33;    /* 노란색 */
    case HL_KEYWORD2: return 32;    /* 녹색 */
    case HL_STRING: return 35;      /* 자홍색 */
    case HL_NUMBER: return 31;      /* 빨간색 */
    case HL_MATCH: return 34;      /* 파란색 */
    default: return 37;             /* 흰색 */
    }
}

// 줄 단위 편집과 파일 입출력

// 원문을 편집한 뒤 표시용 문자열을 다시 만들고 그
// 길이에 맞춰 강조 정보도 갱신한다.
void editorUpdateRow(erow *row) {
    unsigned int tabs = 0, nonprint = 0;
    int j, idx;

   // 탭은 화면에서 여러 칸을 차지한다.
   // 원문은 그대로 두고 render에만 공백을 채운다.
    free(row->render);
    for (j = 0; j < row->size; j++)
        if (row->chars[j] == TAB) tabs++;

    // 크기 계산 중 작은 정수형의 범위를 넘지 않도록 넓은 형으로 먼저 계산한다.
    unsigned long long allocsize =
        (unsigned long long) row->size + tabs*8 + nonprint*9 + 1;
    if (allocsize > UINT32_MAX) {
        printf("Some line of the edited file is too long for kilo\n");
        exit(1);
    }

    row->render = malloc(row->size + tabs*8 + nonprint*9 + 1);
    idx = 0;
    for (j = 0; j < row->size; j++) {
        if (row->chars[j] == TAB) {
            row->render[idx++] = ' ';
            while((idx+1) % 8 != 0) row->render[idx++] = ' ';
        } else {
            row->render[idx++] = row->chars[j];
        }
    }
    row->rsize = idx;
    row->render[idx] = '\0';

    // 공백으로 펼친 뒤의 위치에 맞춰 색을 다시 배정한다.
    editorUpdateSyntax(row);
}

// at 위치에 줄을 삽입한다. 뒤쪽 구조체와 줄 번호를 한
// 칸씩 밀고 새 문자열을 복사한다.
void editorInsertRow(int at, char *s, size_t len) {
    if (at > E.numrows) return;
    E.row = realloc(E.row,sizeof(erow)*(E.numrows+1));
    if (at != E.numrows) {
        memmove(E.row+at+1,E.row+at,sizeof(E.row[0])*(E.numrows-at));
        for (int j = at+1; j <= E.numrows; j++) E.row[j].idx++;
    }
    E.row[at].size = len;
    E.row[at].chars = malloc(len+1);
    memcpy(E.row[at].chars,s,len+1);
    E.row[at].hl = NULL;
    // 삽입 전 뒷줄이 받던 상태와 비교해 재검사가 필요한지 결정한다.
    E.row[at].hl_state = at ? E.row[at-1].hl_state : 0;
    E.row[at].render = NULL;
    E.row[at].rsize = 0;
    E.row[at].idx = at;
    E.numrows++;
    editorUpdateRow(E.row+at);
    E.dirty++;
}

// 한 줄이 따로 할당한 원문, 표시 문자열, 강조 배열을 해제한다.
void editorFreeRow(erow *row) {
    free(row->render);
    free(row->chars);
    free(row->hl);
}

// 지정한 줄의 메모리를 반환하고 뒤에 남은 줄들을 한 칸씩 앞으로 당긴다.
void editorDelRow(int at) {
    erow *row;

    if (at >= E.numrows) return;
    row = E.row+at;
    editorFreeRow(row);
    memmove(E.row+at,E.row+at+1,sizeof(E.row[0])*(E.numrows-at-1));
    E.numrows--;
    for (int j = at; j < E.numrows; j++) E.row[j].idx = j;
    // 바로 앞줄이 달라졌으므로 삭제한 자리에 온 줄부터 다시 검사한다.
    if (at < E.numrows) editorUpdateSyntax(E.row+at);
    E.dirty++;
}

// 모든 원문 줄을 하나의 버퍼로 이어 붙인다. 각 줄 끝에는 줄바꿈을 붙인다.
// *buflen은 디스크에 기록할 바이트 수이며 버퍼 맨
// 끝의 널 문자는 포함하지 않는다.
char *editorRowsToString(int *buflen) {
    char *buf = NULL, *p;
    int totlen = 0;
    int j;

    // 한 번에 할당할 수 있도록 전체 길이를 먼저 합산한다.
    for (j = 0; j < E.numrows; j++)
        totlen += E.row[j].size+1; /* 줄바꿈 한 바이트 포함 */
    *buflen = totlen;
    totlen++; /* 메모리에서만 쓸 널 문자 자리 */

    p = buf = malloc(totlen);
    for (j = 0; j < E.numrows; j++) {
        memcpy(p,E.row[j].chars,E.row[j].size);
        p += E.row[j].size;
        *p = '\n';
        p++;
    }
    *p = '\0';
    return buf;
}

// 원문의 at 위치에 바이트 하나를 끼워 넣고 표시용 문자열을 다시 만든다.
void editorRowInsertChar(erow *row, int at, int c) {
    if (at > row->size) {
        // 줄 끝보다 멀리 있는 위치에 삽입하면 그 사이를 공백으로 채운다.
        int padlen = at-row->size;
        // 새 문자와 맨 끝의 널 문자까지 두 칸을 더 확보한다.
        row->chars = realloc(row->chars,row->size+padlen+2);
        memset(row->chars+row->size,' ',padlen);
        row->chars[row->size+padlen+1] = '\0';
        row->size += padlen+1;
    } else {
        // 줄 중간에서는 널 문자를 포함한 뒷부분을 한 칸 오른쪽으로 옮긴다.
        row->chars = realloc(row->chars,row->size+2);
        memmove(row->chars+at+1,row->chars+at,row->size-at+1);
        row->size++;
    }
    row->chars[at] = c;
    editorUpdateRow(row);
    E.dirty++;
}

// 줄 끝에 len바이트를 덧붙인다. 두 줄을 합칠 때도 이 함수를 쓴다.
void editorRowAppendString(erow *row, char *s, size_t len) {
    row->chars = realloc(row->chars,row->size+len+1);
    memcpy(row->chars+row->size,s,len);
    row->size += len;
    row->chars[row->size] = '\0';
    editorUpdateRow(row);
    E.dirty++;
}

// 지정한 바이트 뒤의 내용을 널 문자까지 한 칸씩 앞으로 당긴다.
void editorRowDelChar(erow *row, int at) {
    if (row->size <= at) return;
    memmove(row->chars+at,row->chars+at+1,row->size-at);
    row->size--;
    editorUpdateRow(row);
    E.dirty++;
}

// 화면 좌표에 스크롤 오프셋을 더해 실제로 편집할 파일 위치를 찾는다.
void editorInsertChar(int c) {
    int filerow = E.rowoff+E.cy;
    int filecol = E.coloff+E.cx;
    erow *row = (filerow >= E.numrows) ? NULL : &E.row[filerow];

    // 파일 끝 아래에 커서가 있다면 해당 위치까지 빈 줄부터 만든다.
    if (!row) {
        while(E.numrows <= filerow)
            editorInsertRow(E.numrows,"",0);
    }
    row = &E.row[filerow];
    editorRowInsertChar(row,filecol,c);
    // 화면 오른쪽 끝에서는 커서를 그대로 두고 보이는 범위를 옮긴다.
    if (E.cx == E.screencols-1)
        E.coloff++;
    else
        E.cx++;
    E.dirty++;
}

// Enter를 누르면 줄 맨 앞에서는 빈 줄을 만들고,
// 그 밖에서는 커서 기준으로 줄을 나눈다.
void editorInsertNewline(void) {
    int filerow = E.rowoff+E.cy;
    int filecol = E.coloff+E.cx;
    erow *row = (filerow >= E.numrows) ? NULL : &E.row[filerow];

    if (!row) {
        if (filerow == E.numrows) {
            editorInsertRow(filerow,"",0);
            goto fixcursor;
        }
        return;
    }
    // 줄 끝을 지난 위치는 마지막 바이트 바로 다음으로 맞춘다.
    if (filecol >= row->size) filecol = row->size;
    if (filecol == 0) {
        editorInsertRow(filerow,"",0);
    } else {
        // 커서 오른쪽 내용을 다음 줄로 복사하고 현재 줄은 커서 앞에서 끊는다.
        editorInsertRow(filerow+1,row->chars+filecol,row->size-filecol);
        // 줄을 추가할 때 realloc이 배열을 옮겼을 수 있어 주소를 다시 구한다.
        row = &E.row[filerow];
        row->chars[filecol] = '\0';
        row->size = filecol;
        editorUpdateRow(row);
    }
fixcursor:
    // 다음 줄을 화면에 표시하고 수평 위치를 줄 시작으로 되돌린다.
    if (E.cy == E.screenrows-1) {
        E.rowoff++;
    } else {
        E.cy++;
    }
    E.cx = 0;
    E.coloff = 0;
}

// 백스페이스처럼 커서 바로 앞의 바이트를 지운다. 파일 맨 앞에서는 할 일이 없다.
void editorDelChar(void) {
    int filerow = E.rowoff+E.cy;
    int filecol = E.coloff+E.cx;
    erow *row = (filerow >= E.numrows) ? NULL : &E.row[filerow];

    if (!row || (filecol == 0 && filerow == 0)) return;
    if (filecol == 0) {
        // 줄 시작에서 지우는 것은 앞 줄의 줄바꿈을 지우는 것과 같다.
        // 현재 줄을 앞 줄에 붙이고 커서를 두 부분의 경계에 놓는다.
        filecol = E.row[filerow-1].size;
        editorRowAppendString(&E.row[filerow-1],row->chars,row->size);
        editorDelRow(filerow);
        if (E.cy == 0)
            E.rowoff--;
        else
            E.cy--;
        E.cx = filecol;
        if (E.cx >= E.screencols) {
            int shift = (E.screencols-E.cx)+1;
            E.cx -= shift;
            E.coloff += shift;
        }
    } else {
        editorRowDelChar(row,filecol-1);
        if (E.cx == 0 && E.coloff)
            E.coloff--;
        else
            E.cx--;
    }
    E.dirty++;
}

// 파일을 줄 단위로 읽는다. 파일이 아직 없으면 이름만 남겨 두고 1을 반환한다.
// 기존 파일을 다 읽으면 0을 반환하며 그 밖의 열기 오류는 프로그램을 종료시킨다.
int editorOpen(char *filename) {
    FILE *fp;

    E.dirty = 0;
    free(E.filename);
    size_t fnlen = strlen(filename)+1;
    E.filename = malloc(fnlen);
    memcpy(E.filename,filename,fnlen);

    fp = fopen(filename,"r");
    if (!fp) {
        if (errno != ENOENT) {
            perror("Opening file");
            exit(1);
        }
        return 1;
    }

    char *line = NULL;
    size_t linecap = 0;
    ssize_t linelen;
    while((linelen = getline(&line,&linecap,fp)) != -1) {
        if (linelen && (line[linelen-1] == '\n' || line[linelen-1] == '\r'))
            line[--linelen] = '\0';
        if (!E.numrows && E.syntax==SYNTAX_NONE && shellShebang(line))
            E.syntax = SYNTAX_SHELL;
        editorInsertRow(E.numrows,line,linelen);
    }
    free(line);
    fclose(fp);
    // 읽어 들이면서 줄 삽입 함수가 올린 변경 표시를 초기화한다.
    E.dirty = 0;
    return 0;
}

// 편집한 내용을 파일에 저장한다.
// 모든 바이트가 기록돼야 변경 표시를 지우고 0을 반환한다.
int editorSave(void) {
    int len;
    char *buf = editorRowsToString(&len);
    int fd = open(E.filename,O_RDWR|O_CREAT,0644);
    if (fd == -1) goto writeerr;

    // 파일을 새 길이에 맞춘 뒤 한 번에 쓴다.
    // 쓰기가 실패해도 이미 길이가 바뀌었을 수 있다.
    if (ftruncate(fd,len) == -1) goto writeerr;
    if (write(fd,buf,len) != len) goto writeerr;

    close(fd);
    free(buf);
    E.dirty = 0;
    editorSetStatusMessage("%d bytes written on disk", len);
    return 0;

writeerr:
    free(buf);
    if (fd != -1) close(fd);
    editorSetStatusMessage("Can't save! I/O error: %s",strerror(errno));
    return 1;
}

// 화면 갱신과 상태 표시

// 텍스트와 VT100 제어 문자를 가변 길이 버퍼에 차례로 모은다.
// 한 화면을 완성한 뒤 한 번에 출력하면 중간 과정이
// 보이면서 생기는 깜박임을 줄일 수 있다.
struct abuf {
    char *b;
    int len;
};

#define ABUF_INIT {NULL,0}

// 버퍼 끝에 len바이트를 붙인다. 널 문자 대신 길이를 따로 관리하므로
// 임의의 바이트를 보낼 수 있다.
void abAppend(struct abuf *ab, const char *s, int len) {
    char *new = realloc(ab->b,ab->len+len);

    if (new == NULL) return;
    memcpy(new+ab->len,s,len);
    ab->b = new;
    ab->len += len;
}

// 한 화면을 출력하고 나면 다음 화면에서 새 버퍼를 만들므로
// 기존 저장 공간을 반환한다.
void abFree(struct abuf *ab) {
    free(ab->b);
}

// 현재 편집 상태 E를 읽어 본문, 상태 표시줄,
// 메시지와 커서 위치를 순서대로 구성한다.
void editorRefreshScreen(void) {
    int y;
    erow *r;
    char buf[32];
    struct abuf ab = ABUF_INIT;

    abAppend(&ab,"\x1b[?25l",6); /* 다시 그리는 동안 커서를 숨긴다. */
    abAppend(&ab,"\x1b[H",3); /* 왼쪽 위에서 시작한다. */
    for (y = 0; y < E.screenrows; y++) {
        int filerow = E.rowoff+y;

        // 파일의 마지막 줄 아래에는 물결표를 그린다.
        // 빈 파일에는 시작 안내도 표시한다.
        if (filerow >= E.numrows) {
            if (E.numrows == 0 && y == E.screenrows/3) {
                char welcome[80];
                int welcomelen = snprintf(welcome,sizeof(welcome),
                    "Kilo editor -- verison %s\x1b[0K\r\n", KILO_VERSION);
                int padding = (E.screencols-welcomelen)/2;
                if (padding) {
                    abAppend(&ab,"~",1);
                    padding--;
                }
                while(padding--) abAppend(&ab," ",1);
                abAppend(&ab,welcome,welcomelen);
            } else {
                abAppend(&ab,"~\x1b[0K\r\n",7);
            }
            continue;
        }

        r = &E.row[filerow];

        // 가로로 스크롤한 만큼 건너뛰고 화면 너비만큼만 표시한다.
        int len = r->rsize - E.coloff;
        int current_color = -1;
        if (len > 0) {
            if (len > E.screencols) len = E.screencols;
            char *c = r->render+E.coloff;
            unsigned char *hl = r->hl+E.coloff;
            int j;
            for (j = 0; j < len; j++) {
                // 제어 문자를 터미널 명령으로 보내지 않고
                // 반전한 기호로 보여 준다.
                if (hl[j] == HL_NONPRINT) {
                    char sym;
                    abAppend(&ab,"\x1b[7m",4);
                    if (c[j] <= 26)
                        sym = '@'+c[j];
                    else
                        sym = '?';
                    abAppend(&ab,&sym,1);
                    abAppend(&ab,"\x1b[0m",4);
                    current_color = -1;
                } else if (hl[j] == HL_NORMAL) {
                    if (current_color != -1) {
                        abAppend(&ab,"\x1b[39m",5);
                        current_color = -1;
                    }
                    abAppend(&ab,c+j,1);
                } else {
                    int color = editorSyntaxToColor(hl[j]);
                    // 이전 바이트와 색이 다를 때만 색상 변경 명령을 추가한다.
                    if (color != current_color) {
                        char buf[16];
                        int clen = snprintf(buf,sizeof(buf),"\x1b[%dm",color);
                        current_color = color;
                        abAppend(&ab,buf,clen);
                    }
                    abAppend(&ab,c+j,1);
                }
            }
        }
        abAppend(&ab,"\x1b[39m",5);
        abAppend(&ab,"\x1b[0K",4);
        abAppend(&ab,"\r\n",2);
    }

    // 아래 두 줄 중 첫 줄에는 왼쪽에 파일 정보, 오른쪽에 현재
    // 줄 번호와 전체 줄 수를 표시한다.
    abAppend(&ab,"\x1b[0K",4);
    abAppend(&ab,"\x1b[7m",4);
    char status[80], rstatus[80];
    int len = snprintf(status, sizeof(status), "%.20s - %d lines %s",
        E.filename, E.numrows, E.dirty ? "(modified)" : "");
    int rlen = snprintf(rstatus, sizeof(rstatus),
        "%d/%d",E.rowoff+E.cy+1,E.numrows);
    if (len > E.screencols) len = E.screencols;
    abAppend(&ab,status,len);
    while(len < E.screencols) {
        if (E.screencols - len == rlen) {
            abAppend(&ab,rstatus,rlen);
            break;
        } else {
            abAppend(&ab," ",1);
            len++;
        }
    }
    abAppend(&ab,"\x1b[0m\r\n",6);

    // 두 번째 줄은 메시지 영역이다. 설정한 뒤 5초가 지나면 다시 그릴 때 숨긴다.
    abAppend(&ab,"\x1b[0K",4);
    int msglen = strlen(E.statusmsg);
    if (msglen && time(NULL)-E.statusmsg_time < 5)
        abAppend(&ab,E.statusmsg,msglen <= E.screencols ? msglen : E.screencols);

    // 터미널 좌표는 1부터 시작한다. 커서 앞의 탭을 공백으로 펼치면 원문 위치와
    // 화면 열이 달라지므로 실제로 차지하는 칸 수를 다시 센다.
    int j;
    int cx = 1;
    int filerow = E.rowoff+E.cy;
    erow *row = (filerow >= E.numrows) ? NULL : &E.row[filerow];
    if (row) {
        for (j = E.coloff; j < (E.cx+E.coloff); j++) {
            if (j < row->size && row->chars[j] == TAB) cx += 7-((cx)%8);
            cx++;
        }
    }
    snprintf(buf,sizeof(buf),"\x1b[%d;%dH",E.cy+1,cx);
    abAppend(&ab,buf,strlen(buf));
    abAppend(&ab,"\x1b[?25h",6); /* 새 위치에서 커서를 다시 표시한다. */
    write(STDOUT_FILENO,ab.b,ab.len);
    abFree(&ab);
}

// 상태 메시지를 지정한 형식으로 만들고 화면에서 지울 시점을
// 계산할 수 있도록 시각도 기록한다.
void editorSetStatusMessage(const char *fmt, ...) {
    va_list ap;
    va_start(ap,fmt);
    vsnprintf(E.statusmsg,sizeof(E.statusmsg),fmt,ap);
    va_end(ap);
    E.statusmsg_time = time(NULL);
}

// 입력할 때마다 결과를 갱신하는 검색 모드

#define KILO_QUERY_LEN 256

// 검색어가 바뀌면 처음부터 찾는다. 방향키는 다음 또는 이전 줄을 찾고,
// Enter는 현재 위치를 확정하며 Esc는 검색을 시작한 위치로 돌아간다.
void editorFind(int fd) {
    char query[KILO_QUERY_LEN+1] = {0};
    int qlen = 0;
    int last_match = -1; /* 직전에 찾은 줄. -1이면 처음부터 찾는다. */
    int find_next = 0; /* 1은 아래쪽, -1은 위쪽으로 검색 */
    int saved_hl_line = -1;  /* 원래 강조 정보를 보관한 줄이 없으면 -1 */
    char *saved_hl = NULL;

// 일치한 부분의 색만 잠시 바꾼다.
// 결과가 바뀌거나 검색이 끝나면 원래 강조 정보를 복구한다.
#define FIND_RESTORE_HL do { \
    if (saved_hl) { \
        memcpy(E.row[saved_hl_line].hl,saved_hl, E.row[saved_hl_line].rsize); \
        free(saved_hl); \
        saved_hl = NULL; \
    } \
} while (0)

    // 취소했을 때 같은 화면으로 돌아가려면
    // 커서와 스크롤 위치를 모두 기억해야 한다.
    int saved_cx = E.cx, saved_cy = E.cy;
    int saved_coloff = E.coloff, saved_rowoff = E.rowoff;

    while(1) {
        editorSetStatusMessage(
            "Search: %s (Use ESC/Arrows/Enter)", query);
        editorRefreshScreen();

        int c = editorReadKey(fd);
        if (c == DEL_KEY || c == CTRL_H || c == BACKSPACE) {
            if (qlen != 0) query[--qlen] = '\0';
            last_match = -1;
        } else if (c == ESC || c == ENTER) {
            if (c == ESC) {
                E.cx = saved_cx; E.cy = saved_cy;
                E.coloff = saved_coloff; E.rowoff = saved_rowoff;
            }
            FIND_RESTORE_HL;
            editorSetStatusMessage("");
            return;
        } else if (c == ARROW_RIGHT || c == ARROW_DOWN) {
            find_next = 1;
        } else if (c == ARROW_LEFT || c == ARROW_UP) {
            find_next = -1;
        } else if (isprint(c)) {
            if (qlen < KILO_QUERY_LEN) {
                query[qlen++] = c;
                query[qlen] = '\0';
                last_match = -1;
            }
        }

        // 검색어가 바뀌어 이전 결과가 무효가 됐다면 정방향 검색을 시작한다.
        if (last_match == -1) find_next = 1;
        if (find_next) {
            char *match = NULL;
            int match_offset = 0;
            int i, current = last_match;

            // 파일 끝에서는 처음으로 돌아간다. 한 바퀴만 돌도록
            // 줄 수를 상한으로 둔다.
            for (i = 0; i < E.numrows; i++) {
                current += find_next;
                if (current == -1) current = E.numrows-1;
                else if (current == E.numrows) current = 0;
                // 각 줄의 표시용 문자열에서 첫 번째 일치 위치를 찾는다.
                match = strstr(E.row[current].render,query);
                if (match) {
                    match_offset = match-E.row[current].render;
                    break;
                }
            }
            find_next = 0;

            // 이전 결과의 임시 강조를 지운 뒤 새 결과에만 검색 색을 입힌다.
            FIND_RESTORE_HL;

            if (match) {
                erow *row = &E.row[current];
                last_match = current;
                if (row->hl) {
                    saved_hl_line = current;
                    saved_hl = malloc(row->rsize);
                    memcpy(saved_hl,row->hl,row->rsize);
                    memset(row->hl+match_offset,HL_MATCH,qlen);
                }
                E.cy = 0;
                E.cx = match_offset;
                E.rowoff = current;
                E.coloff = 0;
                // 일치한 부분이 오른쪽 화면 밖에 있으면 가로로 스크롤한다.
                if (E.cx > E.screencols) {
                    int diff = E.cx - E.screencols;
                    E.cx -= diff;
                    E.coloff += diff;
                }
            }
        }
    }
}

// 커서 이동과 편집 명령 처리

// 커서가 화면 가장자리에 닿으면 스크롤 위치를 바꾼다.
// 줄 경계에서는 이웃 줄로 넘어간다.
void editorMoveCursor(int key) {
    int filerow = E.rowoff+E.cy;
    int filecol = E.coloff+E.cx;
    int rowlen;
    erow *row = (filerow >= E.numrows) ? NULL : &E.row[filerow];

    switch(key) {
    case ARROW_LEFT:
        if (E.cx == 0) {
            if (E.coloff) {
                E.coloff--;
            } else {
                // 가로로 더 돌아갈 곳이 없다면 앞 줄의 끝으로 이동한다.
                if (filerow > 0) {
                    E.cy--;
                    E.cx = E.row[filerow-1].size;
                    if (E.cx > E.screencols-1) {
                        E.coloff = E.cx-E.screencols+1;
                        E.cx = E.screencols-1;
                    }
                }
            }
        } else {
            E.cx -= 1;
        }
        break;
    case ARROW_RIGHT:
        if (row && filecol < row->size) {
            if (E.cx == E.screencols-1) {
                E.coloff++;
            } else {
                E.cx += 1;
            }
        } else if (row && filecol == row->size) {
            // 줄 끝에서 오른쪽을 누르면 다음 줄의 첫 열로 이동한다.
            E.cx = 0;
            E.coloff = 0;
            if (E.cy == E.screenrows-1) {
                E.rowoff++;
            } else {
                E.cy += 1;
            }
        }
        break;
    case ARROW_UP:
        if (E.cy == 0) {
            if (E.rowoff) E.rowoff--;
        } else {
            E.cy -= 1;
        }
        break;
    case ARROW_DOWN:
        if (filerow < E.numrows) {
            if (E.cy == E.screenrows-1) {
                E.rowoff++;
            } else {
                E.cy += 1;
            }
        }
        break;
    }
    // 세로 이동으로 더 짧은 줄에 도착했다면 가로 위치를 새 줄의 끝에 맞춘다.
    filerow = E.rowoff+E.cy;
    filecol = E.coloff+E.cx;
    row = (filerow >= E.numrows) ? NULL : &E.row[filerow];
    rowlen = row ? row->size : 0;
    if (filecol > rowlen) {
        E.cx -= filecol-rowlen;
        if (E.cx < 0) {
            E.coloff += E.cx;
            E.cx = 0;
        }
    }
}

// 일반 편집 모드에서 키 입력 하나를 받으면 해당 명령을 실행한다.
// 따로 처리하지 않는 키는 입력 문자로 간주한다.
#define KILO_QUIT_TIMES 3
void editorProcessKeypress(int fd) {
    // 저장하지 않은 변경이 있으면 Ctrl-Q를 누를 때마다 남은 경고 횟수를 줄인다.
    // 카운터가 0이 된 다음 Ctrl-Q를 한 번 더 눌러야 종료한다.
    static int quit_times = KILO_QUIT_TIMES;

    int c = editorReadKey(fd);
    switch(c) {
    case ENTER:         /* Enter */
        editorInsertNewline();
        break;
    case CTRL_C:        /* Ctrl-c */
        // 실수로 변경 내용을 잃지 않도록 Ctrl-C는 무시한다.
        break;
    case CTRL_Q:        /* Ctrl-q */
        // 저장한 상태라면 확인 없이 종료한다.
        if (E.dirty && quit_times) {
            editorSetStatusMessage("WARNING!!! File has unsaved changes. "
                "Press Ctrl-Q %d more times to quit.", quit_times);
            quit_times--;
            return;
        }
        exit(0);
        break;
    case CTRL_S:        /* Ctrl-s */
        editorSave();
        break;
    case CTRL_F:
        editorFind(fd);
        break;
    case BACKSPACE:     /* Backspace */
    case CTRL_H:        /* Ctrl-h */
    case DEL_KEY:
        editorDelChar();
        break;
    case PAGE_UP:
    case PAGE_DOWN:
        // 먼저 위나 아래 가장자리로 이동한 뒤 한 화면의 줄
        // 수만큼 방향키 동작을 반복한다.
        if (c == PAGE_UP && E.cy != 0)
            E.cy = 0;
        else if (c == PAGE_DOWN && E.cy != E.screenrows-1)
            E.cy = E.screenrows-1;
        {
        int times = E.screenrows;
        while(times--)
            editorMoveCursor(c == PAGE_UP ? ARROW_UP:
                                            ARROW_DOWN);
        }
        break;

    case ARROW_UP:
    case ARROW_DOWN:
    case ARROW_LEFT:
    case ARROW_RIGHT:
        editorMoveCursor(c);
        break;
    case CTRL_L: /* 화면 다시 그리기 */
        // 다음 반복에서 화면을 다시 그리므로 여기서는 상태를 바꾸지 않는다.
        break;
    case ESC:
        // 일반 편집 모드에서는 Esc만 눌러도 아무 동작을 하지 않는다.
        break;
    default:
        editorInsertChar(c);
        break;
    }

    quit_times = KILO_QUIT_TIMES; /* 다른 키를 처리했으므로 종료 경고 횟수를 복원한다. */
}

// 저장 이후 변경이 한 번이라도 있었는지 검사할 수 있도록
// 변경 카운터를 반환한다.
int editorFileWasModified(void) {
    return E.dirty;
}

// 현재 터미널 크기에서 본문을 표시할 수 있는 영역을 계산한다.
void updateWindowSize(void) {
    if (getWindowSize(STDIN_FILENO,STDOUT_FILENO,
                      &E.screenrows,&E.screencols) == -1) {
        perror("Unable to query the screen for size (columns / rows)");
        exit(1);
    }
    E.screenrows -= 2; /* 상태와 안내 메시지에 두 줄을 남긴다. */
}

// 창 크기 변경 신호를 받으면 표시 영역과 커서 위치를 조정하고 즉시 다시 그린다.
void handleSigWinCh(int unused __attribute__((unused))) {
    updateWindowSize();
    if (E.cy > E.screenrows) E.cy = E.screenrows - 1;
    if (E.cx > E.screencols) E.cx = E.screencols - 1;
    editorRefreshScreen();
}

// 빈 문서의 초기 위치와 상태를 설정하고
// 창 크기 변경 신호에 처리 함수를 연결한다.
void initEditor(void) {
    E.cx = 0;
    E.cy = 0;
    E.rowoff = 0;
    E.coloff = 0;
    E.numrows = 0;
    E.row = NULL;
    E.dirty = 0;
    E.filename = NULL;
    E.syntax = SYNTAX_NONE;
    updateWindowSize();
    signal(SIGWINCH, handleSigWinCh);
}

// 파일을 읽을 때부터 각 줄에 색을 입힐 수 있도록 언어 규칙을 먼저 선택한다.
int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr,"Usage: kilo <filename>\n");
        exit(1);
    }

    initEditor();
    editorSelectSyntaxHighlight(argv[1]);
    editorOpen(argv[1]);
    enableRawMode(STDIN_FILENO);
    editorSetStatusMessage(
        "HELP: Ctrl-S = save | Ctrl-Q = quit | Ctrl-F = find");
    // 화면은 현재 상태를 보여 주고, 이어서 처리하는 키
    // 하나가 다음 화면의 상태를 결정한다.
    while(1) {
        editorRefreshScreen();
        editorProcessKeypress(STDIN_FILENO);
    }
    return 0;
}
