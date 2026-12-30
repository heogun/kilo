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

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include <limits.h>
#include <locale.h>
#include <langinfo.h>
#include <strings.h>
#include <wchar.h>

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

// 기존 줄의 줄바꿈 방식은 그대로 저장하고 새 줄에는 파일의 첫 방식을 쓴다.
enum lineEnding { LF, CRLF, NO_EOL };

// 편집과 검색, 저장은 원문을 사용하고 화면에 그릴 때는 탭을 펼친다.
typedef struct erow {
    int idx;            /* 파일 안의 줄 번호(0부터 시작) */
    enum lineEnding ending;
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

#define KILO_QUERY_LEN 256

// 파일 위치와 보이는 영역을 따로 관리한다. 스크롤해도 원문 위치는 그대로다.
struct editorConfig {
    int cx,cy;      /* 현재 줄의 원문 바이트 위치와 파일의 줄 번호 */
    int goalcol;    /* 세로 이동을 시작한 화면 열. -1이면 새로 계산한다. */
    int rowoff;     /* 화면 맨 위의 파일 줄 번호 */
    int coloff;     /* 왼쪽으로 숨긴 터미널 칸 수 */
    int screenrows; /* 상태 표시 영역을 제외한 줄 수 */
    int screencols; /* 한 줄에 표시할 수 있는 열 수 */
    int numrows;    /* 파일 전체의 줄 수 */
    int rawmode;    /* 터미널을 직접 제어하는 모드인지 표시 */
    erow *row;      /* 파일의 모든 줄을 담은 동적 배열 */
    int dirty;      /* 0이 아니면 저장하지 않은 변경이 있음 */
    char *filename; /* 편집 중인 파일의 경로 */
    enum lineEnding ending;
    int bom;        /* 파일 맨 앞의 UTF-8 서명은 편집 영역에서 제외한다. */
    char statusmsg[KILO_QUERY_LEN+80];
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
        ARROW_LEFT = 0x110000,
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

// UTF-8 처리

// 현재 환경에서 UTF-8을 쓸 수 없으면 설치된 UTF-8 로캘을 찾는다.
// 범주를 LC_CTYPE으로 한정해 숫자나 날짜의 표시 형식은 바꾸지 않는다.
static int useUtf8(void) {
    const char *locales[] = {"", "C.UTF-8", "en_US.UTF-8", "UTF-8", NULL};
    for (int i = 0; locales[i]; i++) {
        if (!setlocale(LC_CTYPE,locales[i])) continue;
        const char *codeset = nl_langinfo(CODESET);
        if (!strcasecmp(codeset,"UTF-8") || !strcasecmp(codeset,"UTF8")) return 1;
    }
    return 0;
}

// 바이트 수와 터미널 열 수를 구별한다. '한'은 3바이트이지만 두 칸이다.
typedef struct {
    int bytes, cells;
    int invalid;
} Glyph;

// 잘못된 UTF-8은 원문에 남겨 두고 화면에서만 한 바이트씩 대체한다.
// mbrtowc의 입력 길이를 제한해 잘린 문자열 끝도 안전하게 읽는다.
static Glyph runeAt(const char *s, int len) {
    unsigned char c = s[0];
    if (c < 128) return (Glyph){1,1,c < 32 || c == 127};
    mbstate_t state = {0};
    wchar_t wc;
    size_t n = mbrtowc(&wc,s,len,&state);
    if (n > 4 || wc > 0x10ffff) return (Glyph){1,1,1};
    int w = wcwidth(wc);
    return (Glyph){(int)n,w < 0 ? 1 : w,w < 0};
}

// 뒤따르는 폭 0인 결합 문자도 앞 글자와 함께 이동하고 삭제한다.
// 탭의 폭은 현재 화면 열에서 다음 8칸 경계까지다.
static Glyph glyphAt(const char *s, int len, int col) {
    if (*s == TAB) return (Glyph){1,8-col%8,0};
    Glyph g = runeAt(s,len);
    if (g.invalid) return g;
    while (g.bytes < len && (unsigned char)s[g.bytes] >= 128) {
        Glyph next = runeAt(s+g.bytes,len-g.bytes);
        if (next.cells != 0) break;
        g.bytes += next.bytes;
    }
    return g;
}

// 줄 시작부터 같은 규칙으로 세어 잘못된 바이트가 섞여도 경계를 맞춘다.
static int previousGlyph(const char *s, int pos) {
    int prev = 0;
    for (int i = 0; i < pos;) {
        prev = i;
        i += glyphAt(s+i,pos-i,0).bytes;
    }
    return prev;
}

// 원문 위치를 화면 열과 표시용 문자열의 바이트 위치로 바꾼다.
// 탭을 펼치면 render에서 검색 색을 칠할 위치도 그만큼 뒤로 밀린다.
static int columnAt(const erow *row, int pos, int *renderPos) {
    int col = 0, rendered = 0;
    for (int i = 0; row && i < pos;) {
        Glyph g = glyphAt(row->chars+i,pos-i,col);
        rendered += row->chars[i]==TAB ? g.cells : g.bytes;
        col += g.cells;
        i += g.bytes;
    }
    if (renderPos) *renderPos = rendered;
    return col;
}

// 목표 열이 한글이나 탭의 중간이면 그 글자의 시작 위치를 택한다.
static int byteAtColumn(const erow *row, int goal) {
    int pos = 0, col = 0;
    while (row && pos < row->size) {
        Glyph g = glyphAt(row->chars+pos,row->size-pos,col);
        if (col+g.cells > goal) break;
        pos += g.bytes;
        col += g.cells;
    }
    return pos;
}

static erow *currentRow(void) {
    return E.cy < E.numrows ? &E.row[E.cy] : NULL;
}

// 일반 키는 유니코드 값으로 전달한다. 편집과 검색 모두 한 글자를
// 완성한 뒤 UTF-8 바이트 전체를 한 번에 버퍼에 넣는다.
static int keyBytes(int key, char *buf) {
    if (key <= 0 || key > 0x10ffff || (key != TAB && wcwidth(key) < 0)) return 0;
    mbstate_t state = {0};
    size_t n = wcrtomb(buf,(wchar_t)key,&state);
    return n <= 4 ? (int)n : 0;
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

// 창 크기 변경 신호가 입력 도중 도착해도 UTF-8 조립 상태를 유지한다.
// 화면 갱신은 신호 처리기가 아닌 입력 루프에서 수행한다.
static volatile sig_atomic_t resized;
void updateWindowSize(void);
void editorRefreshScreen(void);

static int readByte(int fd, int wait) {
    for (;;) {
        if (resized) {
            resized = 0;
            updateWindowSize();
            editorRefreshScreen();
        }
        unsigned char c;
        ssize_t n = read(fd,&c,1);
        if (n == 1) return c;
        if (n < 0 && errno != EINTR) exit(1);
        if (!n && !wait) return -1;
    }
}

// Esc 뒤에 오는 터미널 제어 시퀀스는 유니코드 범위 밖의 키 번호로 바꾼다.
static int escapeKey(int fd, int *pending) {
    int prefix = readByte(fd,0);
    if (prefix!='[' && prefix!='O') {
        // Esc 직후에 입력한 한글의 첫 바이트를 다음 키에 돌려준다.
        *pending = prefix;
        return ESC;
    }
    int key = readByte(fd,0);
    if (key >= '0' && key <= '9') {
        if (readByte(fd,0) != '~') return ESC;
        switch (key) {
        case '1': case '7': return HOME_KEY;
        case '3': return DEL_KEY;
        case '4': case '8': return END_KEY;
        case '5': return PAGE_UP;
        case '6': return PAGE_DOWN;
        }
    }
    switch (key) {
    case 'A': return ARROW_UP;
    case 'B': return ARROW_DOWN;
    case 'C': return ARROW_RIGHT;
    case 'D': return ARROW_LEFT;
    case 'H': return HOME_KEY;
    case 'F': return END_KEY;
    default: return ESC;
    }
}

// 입력기가 확정한 한 글자를 끝까지 기다린다. 전송이 여러 번으로 나뉘어도
// 중간 바이트만으로 화면을 갱신하거나 검색을 시작하지 않는다.
int editorReadKey(int fd) {
    static int pending = -1;
    int c = pending < 0 ? readByte(fd,1) : pending;
    pending = -1;
    for (;;) {
        if (c == ESC) return escapeKey(fd,&pending);
        if (c < 128) return c;
        if (c < 0xc2 || c > 0xf4) { c = readByte(fd,1); continue; }
        int need = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        char bytes[4] = {(char)c};
        int n = 1;
        while (n < need) {
            c = readByte(fd,1);
            if ((c & 0xc0) != 0x80) break;
            bytes[n++] = (char)c;
        }
        // 다음 키의 첫 바이트가 먼저 왔다면 버리지 않고 다시 해석한다.
        if (n != need) continue;
        mbstate_t state = {0};
        wchar_t wc;
        if (mbrtowc(&wc,bytes,n,&state) == (size_t)n && wc <= 0x10ffff)
            return wc;
        c = readByte(fd,1);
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

// 탭을 제외한 원문은 바이트 그대로 복사한다. 표시 열을 별도로 세어
// 한글이 탭 앞에 있어도 다음 탭 위치가 일정하게 맞는다.
void editorUpdateRow(erow *row) {
    size_t capacity = (size_t)row->size+1;
    for (int i = 0; i < row->size; i++)
        if (row->chars[i]==TAB) capacity += 7;
    if (capacity > INT_MAX) {
        fprintf(stderr,"Line too long\n");
        exit(1);
    }
    free(row->render);
    row->render = malloc(capacity);
    int col = 0, out = 0;
    for (int i = 0; i < row->size;) {
        Glyph g = glyphAt(row->chars+i,row->size-i,col);
        if (row->chars[i] == TAB) {
            memset(row->render+out,' ',g.cells);
            out += g.cells;
        } else {
            memcpy(row->render+out,row->chars+i,g.bytes);
            out += g.bytes;
        }
        col += g.cells;
        i += g.bytes;
    }
    row->rsize = out;
    row->render[out] = '\0';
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
    E.row[at].ending = E.ending;
    E.row[at].size = len;
    E.row[at].chars = malloc(len+1);
    memcpy(E.row[at].chars,s,len);
    E.row[at].chars[len] = '\0';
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

// 화면에 보이지 않는 UTF-8 서명과 줄바꿈도 복구한다. 마지막 줄에
// 줄바꿈이 없던 파일은 저장만 해도 한 바이트가 추가되는 일을 피한다.
char *editorRowsToString(int *buflen) {
    size_t capacity = 4;
    for (int i = 0; i < E.numrows; i++) capacity += (size_t)E.row[i].size+2;
    char *buf = malloc(capacity), *p = buf;
    if (E.bom) {
        memcpy(p,"\xef\xbb\xbf",3);
        p += 3;
    }
    for (int i = 0; i < E.numrows; i++) {
        erow *row = &E.row[i];
        memcpy(p,row->chars,row->size);
        p += row->size;
        enum lineEnding ending = row->ending;
        if (ending == NO_EOL && i+1 < E.numrows) ending = E.ending;
        if (ending == CRLF) *p++ = '\r';
        if (ending != NO_EOL) *p++ = '\n';
    }
    *p = '\0';
    *buflen = p-buf;
    return buf;
}

// 한 글자에 필요한 바이트만큼 자리를 만든다. 널 문자도 함께 옮긴다.
int editorRowInsertChar(erow *row, int at, int c) {
    char bytes[MB_LEN_MAX];
    int n = keyBytes(c,bytes);
    if (!n || at < 0 || at > row->size || row->size > INT_MAX-n-1) return 0;
    row->chars = realloc(row->chars,row->size+n+1);
    memmove(row->chars+at+n,row->chars+at,row->size-at+1);
    memcpy(row->chars+at,bytes,n);
    row->size += n;
    editorUpdateRow(row);
    E.dirty++;
    return n;
}

// 줄 끝에 다음 줄을 이어 붙인 뒤 표시 문자열과 구문 강조를 갱신한다.
void editorRowAppendString(erow *row, char *s, size_t len) {
    row->chars = realloc(row->chars,row->size+len+1);
    memcpy(row->chars+row->size,s,len);
    row->size += len;
    row->chars[row->size] = '\0';
    editorUpdateRow(row);
    E.dirty++;
}

// at은 원문에서 지울 글자의 첫 바이트다. 뒤따르는 결합 문자도 함께 지운다.
void editorRowDelChar(erow *row, int at) {
    if (at < 0 || at >= row->size) return;
    int n = glyphAt(row->chars+at,row->size-at,0).bytes;
    memmove(row->chars+at,row->chars+at+n,row->size-at-n+1);
    row->size -= n;
    editorUpdateRow(row);
    E.dirty++;
}

// 커서는 항상 원문을 기준으로 이동한다. 가로 스크롤은 그릴 때 조정한다.
void editorInsertChar(int c) {
    if (!currentRow()) editorInsertRow(E.cy,"",0);
    E.cx += editorRowInsertChar(currentRow(),E.cx,c);
    E.goalcol = -1;
}

// Enter는 커서 앞뒤를 두 줄로 나눈다. 원래 줄의 끝에서도 빈 줄이 생긴다.
void editorInsertNewline(void) {
    erow *row = currentRow();
    if (!row || E.cx == 0) {
        editorInsertRow(E.cy,"",0);
    } else {
        editorInsertRow(E.cy+1,row->chars+E.cx,row->size-E.cx);
        // 삽입 중에 줄 배열의 주소가 바뀌었을 수 있다.
        row = currentRow();
        E.row[E.cy+1].ending = row->ending;
        row->ending = E.ending;
        row->chars[E.cx] = '\0';
        row->size = E.cx;
        editorUpdateRow(row);
    }
    E.cy++;
    E.cx = 0;
    E.goalcol = -1;
}

// Delete는 커서에 있는 글자를 지운다. 줄 끝에서는 다음 줄과 합친다.
static void editorDeleteForward(void) {
    erow *row = currentRow();
    if (!row) return;
    if (E.cx < row->size) {
        editorRowDelChar(row,E.cx);
    } else if (E.cy+1 < E.numrows) {
        erow *next = &E.row[E.cy+1];
        editorRowAppendString(row,next->chars,next->size);
        row->ending = next->ending;
        editorDelRow(E.cy+1);
    }
    E.goalcol = -1;
}

// Backspace는 커서를 앞 글자 경계로 옮긴 뒤 Delete와 같은 경로를 쓴다.
void editorDelChar(void) {
    if (E.cx > 0) {
        E.cx = previousGlyph(currentRow()->chars,E.cx);
    } else if (E.cy > 0) {
        E.cy--;
        E.cx = currentRow()->size;
    } else return;
    editorDeleteForward();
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
        enum lineEnding ending = NO_EOL;
        if (linelen && line[linelen-1] == '\n') {
            ending = LF;
            line[--linelen] = '\0';
            if (linelen && line[linelen-1] == '\r') {
                ending = CRLF;
                line[--linelen] = '\0';
            }
        }
        if (!E.numrows && ending!=NO_EOL) E.ending = ending;
        char *text = line;
        if (!E.numrows && linelen >= 3 && !memcmp(line,"\xef\xbb\xbf",3)) {
            E.bom = 1;
            text += 3;
            linelen -= 3;
        }
        if (!E.numrows && E.syntax==SYNTAX_NONE && shellShebang(text))
            E.syntax = SYNTAX_SHELL;
        editorInsertRow(E.numrows,text,linelen);
        E.row[E.numrows-1].ending = ending;
    }
    if (ferror(fp)) {
        perror("Reading file");
        exit(1);
    }
    free(line);
    fclose(fp);
    // 읽어 들이면서 줄 삽입 함수가 올린 변경 표시를 초기화한다.
    E.dirty = 0;
    return 0;
}

// 쓰기가 중단되거나 글자의 일부만 전달돼도 나머지 바이트를 이어 쓴다.
static int writeAll(int fd, const char *buf, size_t len) {
    while (len) {
        ssize_t n = write(fd,buf,len);
        if (n < 0 && errno == EINTR) continue;
        if (!n) errno = EIO;
        if (n <= 0) return -1;
        buf += n;
        len -= n;
    }
    return 0;
}

// 편집한 내용을 파일에 저장한다.
// 모든 바이트가 기록돼야 변경 표시를 지우고 0을 반환한다.
int editorSave(void) {
    int len;
    char *buf = editorRowsToString(&len);
    int fd = open(E.filename,O_RDWR|O_CREAT,0644);
    if (fd == -1) goto writeerr;

    // 새 내용을 다 쓴 다음 이전 파일에서 남은 뒷부분을 잘라낸다.
    if (writeAll(fd,buf,len) < 0 || ftruncate(fd,len) < 0) goto writeerr;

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

// 화면에서 [left, left+limit) 칸에 들어오는 글자만 보낸다.
// 두 칸짜리 글자가 왼쪽 경계에 걸리면 남은 칸만큼 공백을 둔다.
// 오른쪽에 한 칸만 남았다면 두 칸짜리 글자 전체를 생략한다.
static int drawText(struct abuf *ab, const char *s, int len,
                    const unsigned char *hl, int left, int limit) {
    int col = 0, used = 0, color = -1;
    for (int i = 0; i < len && used < limit;) {
        Glyph g = glyphAt(s+i,len-i,col);
        int start = col;
        col += g.cells;
        int pos = i;
        i += g.bytes;
        if (col <= left) continue;
        if (start < left || s[pos] == TAB) {
            for (int j = start < left ? left : start; j < col && used < limit; j++) {
                abAppend(ab," ",1);
                used++;
            }
            continue;
        }
        if (used+g.cells > limit) break;
        used += g.cells;
        if (g.invalid) {
            // 파일의 제어 문자는 터미널 명령으로 실행하지 않는다.
            unsigned char c = s[pos];
            if (c < 32 || c == 127) {
                char sym = c < 32 ? '@'+c : '?';
                abAppend(ab,"\x1b[7m",4);
                abAppend(ab,&sym,1);
                abAppend(ab,"\x1b[0m",4);
                color = -1;
            } else abAppend(ab,"\xef\xbf\xbd",3);
            continue;
        }

        // 글자 중간에는 색 전환 명령을 넣지 않는다.
        int next = hl && hl[pos]!=HL_NORMAL ? editorSyntaxToColor(hl[pos]) : -1;
        if (color != next) {
            char esc[16];
            int n = snprintf(esc,sizeof(esc),"\x1b[%dm",next == -1 ? 39 : next);
            abAppend(ab,esc,n);
            color = next;
        }
        abAppend(ab,s+pos,g.bytes);
    }
    if (color != -1) abAppend(ab,"\x1b[39m",5);
    return used;
}

// 파일 좌표는 유지한 채 화면의 시작 행과 열만 옮긴다.
// 커서가 가리키는 한글은 가능하면 두 칸 모두 보이도록 한다.
static int editorScroll(void) {
    if (E.cy < E.rowoff) E.rowoff = E.cy;
    if (E.cy >= E.rowoff+E.screenrows) E.rowoff = E.cy-E.screenrows+1;
    erow *row = currentRow();
    int col = columnAt(row,E.cx,NULL);
    int width = 1;
    if (row && E.cx < row->size && row->chars[E.cx]!=TAB &&
        glyphAt(row->chars+E.cx,row->size-E.cx,col).cells == 2 && E.screencols > 1)
        width = 2;
    if (col < E.coloff) E.coloff = col;
    if (col+width > E.coloff+E.screencols) E.coloff = col+width-E.screencols;
    return col-E.coloff;
}

// 한글 파일 이름과 검색 메시지도 본문과 같은 규칙으로 자른다.
// 오른쪽의 줄 번호를 먼저 예약해 파일 이름이 길어도 전체 너비를 지킨다.
static void drawStatus(struct abuf *ab) {
    char info[64], position[48];
    int n = snprintf(info,sizeof(info)," - %d lines%s",E.numrows,
                     E.dirty ? " (modified)" : "");
    int right = snprintf(position,sizeof(position),"%d/%d",E.cy+1,E.numrows);
    int space = E.screencols;
    abAppend(ab,"\x1b[0K\x1b[7m",8);
    if (right+1 < space) space -= right;
    else right = 0;
    int used = drawText(ab,E.filename,strlen(E.filename),NULL,0,space);
    used += drawText(ab,info,n,NULL,0,space-used);
    while (used++ < space) abAppend(ab," ",1);
    if (right) abAppend(ab,position,right);
    abAppend(ab,"\x1b[0m\r\n\x1b[0K",10);
    if (time(NULL)-E.statusmsg_time < 5)
        drawText(ab,E.statusmsg,strlen(E.statusmsg),NULL,0,E.screencols);
}

// 본문, 상태 표시줄, 커서 이동 명령을 한 버퍼에 모아 출력한다.
void editorRefreshScreen(void) {
    struct abuf ab = ABUF_INIT;
    int cx = editorScroll();
    abAppend(&ab,"\x1b[?25l\x1b[H",9);
    for (int y = 0; y < E.screenrows; y++) {
        int line = E.rowoff+y;
        // 오른쪽 끝 칸에 걸친 글자를 지우지 않도록 빈 줄을 먼저 만든다.
        abAppend(&ab,"\x1b[0K",4);
        if (line < E.numrows) {
            erow *r = &E.row[line];
            drawText(&ab,r->render,r->rsize,r->hl,E.coloff,E.screencols);
        } else if (!E.numrows && y == E.screenrows/3) {
            const char welcome[] = "Kilo editor -- version " KILO_VERSION;
            int len = sizeof(welcome)-1;
            int pad = (E.screencols-len)/2;
            for (int i = 0; i < pad; i++) abAppend(&ab,i ? " " : "~",1);
            drawText(&ab,welcome,len,NULL,0,E.screencols);
        } else {
            abAppend(&ab,"~",1);
        }
        abAppend(&ab,"\r\n",2);
    }
    drawStatus(&ab);
    char buf[48];
    int len = snprintf(buf,sizeof(buf),"\x1b[%d;%dH\x1b[?25h",E.cy-E.rowoff+1,cx+1);
    abAppend(&ab,buf,len);
    if (writeAll(STDOUT_FILENO,ab.b,ab.len) < 0) exit(1);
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

// 표시용 문자열의 탭은 여러 공백이므로 검색은 항상 원문에서 한다.
// 같은 줄에 여러 결과가 있으면 커서 다음(또는 이전) 결과를 먼저 고른다.
static int findMatch(const char *query, int direction, int again) {
    if (!*query || !E.numrows) return 0;
    int line = again ? E.cy : 0;
    for (int count = 0; count < E.numrows+again; count++) {
        erow *row = &E.row[line];
        const char *start = row->chars;
        const char *match = NULL;
        if (direction > 0) {
            int from = again && !count ? E.cx+1 : 0;
            if (from <= row->size) match = strstr(start+from,query);
        } else {
            int stop = again && !count ? E.cx : row->size;
            const char *p = start;
            while ((p = strstr(p,query)) && p-start < stop) {
                match = p;
                p++;
            }
        }
        if (match) {
            E.cy = line;
            E.cx = match-start;
            E.goalcol = -1;
            E.coloff = 0;
            // 검색 위치는 원문 바이트, 강조 배열의 위치는 render 바이트다.
            int first, last;
            int col = columnAt(row,E.cx,&first);
            int end = columnAt(row,E.cx+(int)strlen(query),&last);
            paint(row,first,last,HL_MATCH);
            if (end > E.screencols)
                E.coloff = end-col > E.screencols ? col : end-E.screencols;
            return 1;
        }
        line += direction;
        if (line == E.numrows) line = 0;
        if (line < 0) line = E.numrows-1;
    }
    return 0;
}

// 검색어가 길면 마지막으로 입력한 글자가 보이는 위치부터 표시한다.
static void searchPrompt(char *query, int len) {
    erow view = {.chars=query,.size=len};
    int width = columnAt(&view,len,NULL);
    int available = E.screencols-8;
    if (available < 2) available = E.screencols;
    int pos = 0;
    if (width > available) {
        pos = byteAtColumn(&view,width-available);
        if (columnAt(&view,pos,NULL) < width-available)
            pos += glyphAt(query+pos,len-pos,0).bytes;
    }
    editorSetStatusMessage("%s%s (Use ESC/Arrows/Enter)",
                           E.screencols >= 10 ? "Search: " : "",query+pos);
}

// Enter는 현재 결과를 확정하고 Esc는 원래 커서와 스크롤 위치를 복구한다.
void editorFind(int fd) {
    char query[KILO_QUERY_LEN+1] = {0};
    int len = 0, found = 0;
    int cx = E.cx, cy = E.cy, goal = E.goalcol;
    int left = E.coloff, top = E.rowoff;
    for (;;) {
        searchPrompt(query,len);
        editorRefreshScreen();
        int c = editorReadKey(fd);
        // 원문은 그대로이므로 그 줄의 구문 강조를 다시 계산하면 검색 색이 지워진다.
        if (found) editorUpdateSyntax(currentRow());
        if (c == ESC || c == ENTER) {
            if (c == ESC) {
                E.cx = cx;
                E.cy = cy;
                E.goalcol = goal;
                E.coloff = left;
                E.rowoff = top;
            }
            editorSetStatusMessage("");
            return;
        }
        int direction = 1, again = 0;
        if (c == DEL_KEY || c == CTRL_H || c == BACKSPACE) {
            len = previousGlyph(query,len);
        } else if (c == ARROW_RIGHT || c == ARROW_DOWN ||
                   c == ARROW_LEFT || c == ARROW_UP) {
            again = found;
            if (again && (c == ARROW_LEFT || c == ARROW_UP)) direction = -1;
        } else {
            char bytes[MB_LEN_MAX];
            int n = keyBytes(c,bytes);
            if (n && len+n <= KILO_QUERY_LEN) {
                memcpy(query+len,bytes,n);
                len += n;
            }
        }
        query[len] = '\0';
        found = findMatch(query,direction,again);
    }
}

// 커서 이동과 편집 명령 처리

// 위아래로 이동하는 동안 원하는 화면 열을 기억한다. 짧은 줄을 지나
// 다시 긴 줄에 도착하면 원래 열로 돌아간다.
void editorMoveCursor(int key) {
    erow *row = currentRow();
    if (key == ARROW_UP || key == ARROW_DOWN || key == PAGE_UP || key == PAGE_DOWN) {
        if (E.goalcol < 0) E.goalcol = columnAt(row,E.cx,NULL);
        int delta = key==PAGE_UP || key==PAGE_DOWN ? E.screenrows : 1;
        E.cy += key==ARROW_UP || key==PAGE_UP ? -delta : delta;
        if (E.cy < 0) E.cy = 0;
        if (E.cy > E.numrows) E.cy = E.numrows;
        E.cx = byteAtColumn(currentRow(),E.goalcol);
        return;
    }
    E.goalcol = -1;
    switch (key) {
    case HOME_KEY:
        E.cx = 0;
        break;
    case END_KEY:
        E.cx = row ? row->size : 0;
        break;
    case ARROW_LEFT:
        if (E.cx) E.cx = previousGlyph(row->chars,E.cx);
        else if (E.cy) {
            E.cy--;
            E.cx = currentRow()->size;
        }
        break;
    case ARROW_RIGHT:
        if (row && E.cx < row->size) {
            E.cx += glyphAt(row->chars+E.cx,row->size-E.cx,0).bytes;
        } else if (row) {
            E.cy++;
            E.cx = 0;
        }
        break;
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
    case '\n':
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
    case CTRL_H:
        editorDelChar();
        break;
    case DEL_KEY:
        editorDeleteForward();
        break;
    case HOME_KEY:
    case END_KEY:
    case PAGE_UP:
    case PAGE_DOWN:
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
        if (c==TAB || (c>=32 && c<=0x10ffff && wcwidth(c)>=0)) editorInsertChar(c);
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
    if (E.screenrows < 1) E.screenrows = 1;
    if (E.screencols < 1) E.screencols = 1;
    E.coloff = 0; /* 새 너비에 필요한 만큼만 다시 스크롤한다. */
}

// 신호 처리 중에는 메모리를 할당하거나 화면을 다시 그리지 않는다.
void handleSigWinCh(int sig) {
    (void)sig;
    resized = 1;
}

// 빈 문서의 초기 위치와 상태를 설정하고
// 창 크기 변경 신호에 처리 함수를 연결한다.
void initEditor(void) {
    if (!useUtf8()) {
        fprintf(stderr,"Kilo requires a UTF-8 locale. Try LANG=C.UTF-8.\n");
        exit(1);
    }
    E.goalcol = -1;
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
    struct sigaction action = {0};
    action.sa_handler = handleSigWinCh;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGWINCH,&action,NULL);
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
