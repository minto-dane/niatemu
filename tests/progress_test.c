#include "core/term.h"
#include <stdio.h>
#include <string.h>
int main(void) {
    TermError err;
    TermConfig cfg = {.columns=80,.rows=24,.max_columns=200,.max_rows=60,.scrollback_lines=100,.ambiguous_width_wide=false};
    TermTerminal *t = term_new(&cfg,&err);
    if(!t){puts("term_new fail");return 1;}
    const char *seq="\x1b]9;4;1;42\x1b\\";
    term_write(t,(const uint8_t*)seq,strlen(seq));
    if(term_progress_state(t)!=1||term_progress_value(t)!=42){printf("FAIL state=%u value=%u\n",term_progress_state(t),term_progress_value(t));return 1;}
    const char *errseq="\x1b]9;4;2;75\x1b\\";
    term_write(t,(const uint8_t*)errseq,strlen(errseq));
    if(term_progress_state(t)!=2||term_progress_value(t)!=75){puts("FAIL error state");return 1;}
    const char *clearseq="\x1b]9;4;0\x1b\\";
    term_write(t,(const uint8_t*)clearseq,strlen(clearseq));
    if(term_progress_state(t)!=0){puts("FAIL clear");return 1;}
    const char *indseq="\x1b]9;4;3\x1b\\";
    term_write(t,(const uint8_t*)indseq,strlen(indseq));
    if(term_progress_state(t)!=3){puts("FAIL indeterminate");return 1;}
    // plain osc 9 notification must still work
    const char *notseq="\x1b]9;hello note\x1b\\";
    term_write(t,(const uint8_t*)notseq,strlen(notseq));
    char buf[256];
    if(term_notification_copy_text(t,buf,sizeof(buf))==0||strcmp(buf,"hello note")!=0){printf("FAIL notification '%s'\n",buf);return 1;}
    // clamp >100
    const char *clampseq="\x1b]9;4;1;250\x1b\\";
    term_write(t,(const uint8_t*)clampseq,strlen(clampseq));
    if(term_progress_value(t)!=100){puts("FAIL clamp");return 1;}
    puts("progress tests passed");
    term_free(t);
    return 0;
}
