// 편집기와 같은 코드를 쓰되 터미널 초기화 없이 줄 단위로 검사한다.
#define main kilo_main
#include "../kilo.c"
#undef main
#include <assert.h>

static void clearRows(void) {
    for (int i = 0; i < E.numrows; i++) editorFreeRow(E.row+i);
    free(E.row);
    E = (struct editorConfig){0};
}

static void openSample(const char *name, enum syntax syntax) {
    clearRows();
    editorSelectSyntaxHighlight(name);
    assert(E.syntax == syntax);
}

static void append(char *line) {
    editorInsertRow(E.numrows,line,strlen(line));
}

// 표시 문자열에서 첫 번째 일치 구간의 모든 바이트가 같은 색인지 확인한다.
static void check(int line, const char *text, int color) {
    erow *row = &E.row[line];
    char *match = strstr(row->render,text);
    assert(match && *text);
    for (size_t i = 0; text[i]; i++) {
        int actual = row->hl[match-row->render+i];
        if (actual != color) {
            fprintf(stderr,"line %d [%s] offset %zu: expected %d, got %d\n",
                    line+1,text,i,color,actual);
            abort();
        }
    }
}

static void testC(void) {
    openSample("a.c.dir/file.c",SYNTAX_C);
    append("inline void run(int *restrict p, _Bool b, _Complex double z);");
    check(0,"inline",HL_KEYWORD1);
    check(0,"restrict",HL_KEYWORD1);
    check(0,"_Bool",HL_KEYWORD2);
    check(0,"_Complex",HL_KEYWORD2);
    append("__attribute__((unused)) typeof(x) __asm__ __volatile__ __auto_type");
    check(1,"__attribute__",HL_KEYWORD1);
    check(1,"typeof",HL_KEYWORD1);
    check(1,"__asm__",HL_KEYWORD1);
    check(1,"__volatile__",HL_KEYWORD1);
    check(1,"__auto_type",HL_KEYWORD2);
    append("__atomic_load_n(&x, __ATOMIC_ACQUIRE) + __builtin_expect(x, 1)");
    check(2,"__atomic_load_n",HL_KEYWORD1);
    check(2,"__ATOMIC_ACQUIRE",HL_KEYWORD1);
    check(2,"__builtin_expect",HL_KEYWORD1);
    append("#include <stdint.h>");
    check(3,"#include",HL_KEYWORD1);
    check(3,"<stdint.h>",HL_STRING);
    append("0xffUL 0b101u 0x1.fp-2 .5e+1f");
    check(4,"0xffUL",HL_NUMBER);
    check(4,"0b101u",HL_NUMBER);
    check(4,"0x1.fp-2",HL_NUMBER);
    check(4,".5e+1f",HL_NUMBER);
    append("\t\"/* // */\";// hi");
    check(5,"\"/* // */\"",HL_STRING);
    check(5,"// hi",HL_COMMENT);
    append("class template namespace constexpr int_value return42");
    check(6,E.row[6].render,HL_NORMAL);
    append("\"unfinished\\");
    append("continued\" + 1");
    check(8,"continued\"",HL_STRING);
    check(8,"1",HL_NUMBER);
    openSample("file.h",SYNTAX_C);
    append("/*");
    append("");
    append("int x;");
    append("*/ int y;");
    check(2,"int",HL_MLCOMMENT);
    check(3,"int",HL_KEYWORD2);
    editorDelRow(0);
    check(1,"int",HL_KEYWORD2);
    editorInsertRow(0,"/*",2);
    check(2,"int",HL_MLCOMMENT);
    editorRowDelChar(&E.row[0],1);
    check(2,"int",HL_KEYWORD2);
    editorRowInsertChar(&E.row[0],1,'*');
    check(2,"int",HL_MLCOMMENT);
}

static void testAssembly(void) {
    openSample("kernel/entry.S",SYNTAX_RISCV);
    append("  #include \"riscv.h\"");
    check(0,"#include",HL_KEYWORD1);
    append(".Lloop: addi sp, x31, -16 # room");
    check(1,".Lloop:",HL_KEYWORD2);
    check(1,"addi",HL_KEYWORD1);
    check(1,"sp",HL_KEYWORD2);
    check(1,"x31",HL_KEYWORD2);
    check(1,"16",HL_NUMBER);
    check(1,"# room",HL_COMMENT);
    append("csrr a0, mhartid");
    check(2,"csrr",HL_KEYWORD1);
    check(2,"a0",HL_KEYWORD2);
    check(2,"mhartid",HL_KEYWORD2);
    append(".section .text");
    check(3,".section",HL_KEYWORD1);
    openSample("boot.s",SYNTAX_RISCV);
    append("1: sfence.vma zero, x32");
    check(0,"1:",HL_KEYWORD2);
    check(0,"sfence.vma",HL_KEYWORD1);
    check(0,"zero",HL_KEYWORD2);
    check(0,"x32",HL_NORMAL);
}

static void testScripts(void) {
    openSample("src/Makefile",SYNTAX_MAKE);
    append("OBJ := $(patsubst %.c,%.o,$(SRC)) # list");
    check(0,"OBJ",HL_KEYWORD2);
    check(0,"$(patsubst %.c,%.o,$(SRC))",HL_KEYWORD2);
    check(0,"# list",HL_COMMENT);
    append("all: $(OBJ)");
    check(1,"all",HL_KEYWORD1);
    append("\t$(CC) -o $@ $<");
    check(2,"$(CC)",HL_KEYWORD2);
    check(2,"$@",HL_KEYWORD2);
    check(2,"$<",HL_KEYWORD2);
    openSample("flags.mk",SYNTAX_MAKE);
    append("ifeq ($(OS),Linux)");
    check(0,"ifeq",HL_KEYWORD1);
    openSample("build.sh",SYNTAX_SHELL);
    assert(shellShebang("#!/usr/bin/env bash\n"));
    assert(shellShebang("#!/bin/sh -e"));
    assert(!shellShebang("#!/usr/bin/python3"));
    append("if test \"$HOME\"; then echo '$HOME' $# # note");
    check(0,"if",HL_KEYWORD1);
    check(0,"$HOME",HL_KEYWORD2);
    check(0,"'$HOME'",HL_STRING);
    check(0,"$#",HL_KEYWORD2);
    check(0,"# note",HL_COMMENT);
    append("text='line one");
    append("line two' # done");
    check(2,"line two'",HL_STRING);
    check(2,"# done",HL_COMMENT);
    append("echo \"$\" # literal");
    check(3,"\"$\"",HL_STRING);
    check(3,"# literal",HL_COMMENT);
}

static void testMarkdown(void) {
    openSample("README.md",SYNTAX_MARKDOWN);
    append("## 한글 제목");
    check(0,"## 한글 제목",HL_KEYWORD1);
    append("- **bold** [link](file) `code`");
    check(1,"**bold**",HL_KEYWORD1);
    check(1,"[link]",HL_KEYWORD2);
    check(1,"(file)",HL_STRING);
    check(1,"`code`",HL_STRING);
    append("````c");
    append("");
    append("```");
    append("~~~");
    append("# code");
    append("````");
    append("# heading");
    check(6,"# code",HL_STRING);
    check(8,"# heading",HL_KEYWORD1);
    editorDelRow(2);
    editorDelRow(3);
    editorDelRow(3);
    check(3,"# code",HL_KEYWORD1);
}

int main(void) {
    testC();
    testAssembly();
    testScripts();
    testMarkdown();
    openSample("main.cpp",SYNTAX_NONE);
    openSample("main.hpp",SYNTAX_NONE);
    openSample("main.cc",SYNTAX_NONE);
    openSample("plain.c.txt",SYNTAX_NONE);
    append("return 0;");
    check(0,"return 0;",HL_NORMAL);
    clearRows();
    puts("All syntax highlighting tests passed.");
    return 0;
}
