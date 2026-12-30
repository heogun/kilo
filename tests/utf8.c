// 터미널 없이 원문의 바이트 경계, 화면 열, 편집 결과를 검증한다.
#define main kilo_main
#include "../kilo.c"
#undef main
#include <assert.h>

static void reset(void) {
    for (int i = 0; i < E.numrows; i++) editorFreeRow(E.row+i);
    free(E.row);
    E = (struct editorConfig){.goalcol=-1,.screenrows=5,.screencols=12};
}

static void append(char *line) {
    editorInsertRow(E.numrows,line,strlen(line));
}

// 터미널 가장자리에서 두 칸 글자가 잘리면 다음 글자의 위치만 유지한다.
static void checkClip(int left, int cols, int cells, const char *expected) {
    struct abuf ab = ABUF_INIT;
    const char *text = "a한글b";
    assert(drawText(&ab,text,strlen(text),NULL,left,cols) == cells);
    assert(ab.len == (int)strlen(expected));
    assert(!ab.len || !memcmp(ab.b,expected,ab.len));
    abFree(&ab);
}

static void testColumns(void) {
    reset();
    append("A한\t글B");
    erow *row = currentRow();
    assert(!strcmp(row->render,"A한     글B"));
    assert(columnAt(row,4,NULL)==3);
    assert(columnAt(row,5,NULL)==8);
    assert(columnAt(row,8,NULL)==10);
    assert(byteAtColumn(row,2)==1);
    assert(byteAtColumn(row,7)==4);
    assert(byteAtColumn(row,8)==5);
    assert(byteAtColumn(row,9)==5);
    assert(byteAtColumn(row,10)==8);
    checkClip(0,2,1,"a");
    checkClip(1,3,2,"한");
    checkClip(2,4,4," 글b");
    checkClip(4,2,2," b");

    // 탭과 한글을 지나 짧은 줄을 경유해도 원하는 화면 열을 기억한다.
    append("x");
    append("12345678한글");
    E.cx = 5;
    editorMoveCursor(ARROW_DOWN);
    assert(E.cy==1 && E.cx==1);
    editorMoveCursor(ARROW_DOWN);
    assert(E.cy==2 && E.cx==8);
    E.screencols = 4;
    assert(editorScroll()==2 && E.coloff==6);
    editorMoveCursor(END_KEY);
    assert(editorScroll()==3 && E.coloff==9);
    editorMoveCursor(HOME_KEY);
    assert(editorScroll()==0 && E.coloff==0);
}

static void testEdit(void) {
    reset();
    editorInsertChar(0xd55c); // 한
    editorInsertChar(0xae00); // 글
    assert(E.cx==6 && !strcmp(currentRow()->chars,"한글"));
    editorMoveCursor(ARROW_LEFT);
    assert(E.cx==3);
    editorInsertChar('!');
    editorInsertNewline();
    assert(E.cy==1 && E.cx==0 && !strcmp(currentRow()->chars,"글"));
    editorDelChar();
    assert(E.cy==0 && E.cx==4 && !strcmp(currentRow()->chars,"한!글"));
    editorDeleteForward();
    editorDelChar();
    assert(E.cx==3 && !strcmp(currentRow()->chars,"한"));
    editorDelChar();
    assert(!E.cx && !currentRow()->size);

    // 결합 악센트와 분해된 한글 자모도 한 번에 이동하고 지운다.
    append("e\u0301\u1112\u1161\u11ab\U0001f600");
    editorMoveCursor(ARROW_RIGHT);
    editorMoveCursor(ARROW_RIGHT);
    assert(E.cy==1 && E.cx==3);
    editorMoveCursor(ARROW_RIGHT);
    assert(E.cx==12);
    editorDelChar();
    assert(!strcmp(currentRow()->chars,"e\u0301\U0001f600"));
    editorDeleteForward();
    editorDelChar();
    assert(!currentRow()->size);
}

static void testSearch(void) {
    reset();
    append("\t한글 주석과 주석");
    append("또 주석");
    assert(findMatch("주석",1,0));
    assert(E.cy==0 && E.cx==8);
    assert(E.row[0].hl[15]==HL_MATCH);
    assert(findMatch("주석",1,1));
    assert(E.cy==0 && E.cx==18);
    assert(findMatch("주석",1,1));
    assert(E.cy==1 && E.cx==4);
    assert(findMatch("주석",1,1));
    assert(E.cy==0 && E.cx==8);
    assert(findMatch("주석",-1,1));
    assert(E.cy==1 && E.cx==4);
    assert(!findMatch("없음",1,0));
}

static void testInvalid(void) {
    reset();
    append("한\xff\xea\xb0");
    editorMoveCursor(END_KEY);
    assert(E.cx==6 && columnAt(currentRow(),E.cx,NULL)==5);
    struct abuf ab = ABUF_INIT;
    drawText(&ab,currentRow()->render,6,NULL,0,6);
    assert(ab.len==12 && !memcmp(ab.b,"한���",12));
    abFree(&ab);
    int len;
    char *saved = editorRowsToString(&len);
    assert(len==7 && !memcmp(saved,"한\xff\xea\xb0\n",7));
    free(saved);
}

int main(void) {
    assert(useUtf8());
    testColumns();
    testEdit();
    testSearch();
    testInvalid();
    reset();
    puts("UTF-8 editing tests passed.");
    return 0;
}
